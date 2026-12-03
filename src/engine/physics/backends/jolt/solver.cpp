// The solver behind the scene (backend.hpp), implemented with the solver
// library, with the rig's joint beside it (conditioned_joint.hpp); the
// backend's files alone name the library, whose headers come first, as it
// requires.
#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLockInterface.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Body/MotionQuality.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollector.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/EmptyShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include "backend.hpp"
#include "conditioned_joint.hpp"

#include "bw/math/frame/basis.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/secondary_asset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bw::physics::solver {
namespace {

// The registration's allocator: the library's five hooks are plain
// function pointers with no context, so they reach the allocator through
// this, set by start and cleared by stop. Null while nothing is registered.
memory::Allocator* g_allocator = nullptr;

// Normal blocks are at least 16-byte aligned on a 64-bit platform; a null
// block to reallocate is an allocation; a null block to free is nothing. The
// allocator's default alignment keeps an 8-byte class for the smallest
// requests, so a normal block is asked for at 16 bytes and 16-byte aligned
// at the least.
constexpr std::size_t kNormalAlignment = 16;

std::size_t normal_size(std::size_t bytes) noexcept {
  return bytes < kNormalAlignment ? kNormalAlignment : bytes;
}

void* allocate_hook(std::size_t bytes) {
  return g_allocator->allocate(normal_size(bytes), kNormalAlignment);
}

void* reallocate_hook(void* block, std::size_t /*old_bytes*/, std::size_t new_bytes) {
  if (block == nullptr) {
    return allocate_hook(new_bytes);
  }
  return g_allocator->reallocate(block, normal_size(new_bytes), kNormalAlignment);
}

void free_hook(void* block) {
  if (block != nullptr) {
    g_allocator->release(block);
  }
}

void* aligned_allocate_hook(std::size_t bytes, std::size_t alignment) {
  return g_allocator->allocate(bytes, static_cast<std::uint32_t>(alignment));
}

void aligned_free_hook(void* block) {
  if (block != nullptr) {
    g_allocator->release(block);
  }
}

// The library's default trace asserts; the library traces a definition
// mismatch before it aborts.
void trace_hook(const char* format, ...) {
  std::va_list arguments;
  va_start(arguments, format);
  std::fputs("bw::physics: the solver library: ", stderr);
  std::vfprintf(stderr, format, arguments);
  std::fputc('\n', stderr);
  va_end(arguments);
}

#ifdef JPH_ENABLE_ASSERTS
// A failed check inside the library is a broken precondition of ours: the
// line names it and the process stops.
bool assert_failed_hook(const char* expression, const char* message, const char* file,
                        JPH::uint line) {
  std::fprintf(stderr, "bw::physics: the solver library's check failed: %s:%u: (%s) %s\n", file,
               line, expression, message != nullptr ? message : "");
  std::abort();
}
#endif

// Two object layers and one broad phase layer: the scene's static bodies
// in one, every secondary rig's bodies in the other. Every query filters
// bodies by their key (backend.hpp, contract 5). A rig simulates against its
// own colliders and floor only, never the scene's geometry (backend.hpp,
// contract 7): the pair filter keeps the two layers apart.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Public/BoneControllers/AnimNode_RigidBody.h:289-290
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:202,1591
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Collision/ObjectLayer.h:47-58
constexpr JPH::ObjectLayer kStaticLayer = 0;
constexpr JPH::ObjectLayer kRigLayer = 1;

// No pair of a static body and a rig body collides; every other pair is
// left to the rig's own group filter (contract 7).
class StaticRigPairs final : public JPH::ObjectLayerPairFilter {
public:
  [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer first, JPH::ObjectLayer second) const override {
    return first == second;
  }
};
// The relative difference between a given principal inertia and the one
// the library installed after its decomposition, at most.
constexpr float kInstalledInertiaTolerance = 1.0e-3F;
// How far a dynamic body's installed centre of mass may sit from its mass
// capsule's centre, metres: float rounding of the offset, a micrometre.
constexpr float kCentreOfMassTolerance = 1.0e-6F;
// The velocity and position iterations of every rig constraint, through the
// library's per-constraint overrides; the world keeps its own.
// Source: Jolt Physics, cf16769bb0ed, Samples/Tests/Constraints/FixedConstraintTest.cpp:126-143
constexpr JPH::uint kRigConstraintIterations = 64;

class OneLayer final : public JPH::BroadPhaseLayerInterface {
public:
  [[nodiscard]] JPH::uint GetNumBroadPhaseLayers() const override { return 1; }
  [[nodiscard]] JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer /*layer*/) const override {
    return JPH::BroadPhaseLayer(0);
  }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
  [[nodiscard]] const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer /*layer*/) const override {
    return "static";
  }
#endif
};

// The solver's axes. The library computes in a right-handed frame
// (third_party/jolt/Docs/Architecture.md:748); the engine's frame is
// left-handed (bw/math/frame/basis.hpp). Every value crosses this boundary
// through the one reflection J(e) = (x, -y, z), which keeps the engine's
// +z the solver's up: positions, directions, normals, contact points and
// mesh vertices by J, a rotation by J R J^-1 (vector part (-x, y, -z)).
// J is its own inverse, so the way back is the same change. Nothing above
// this file sees the solver's frame. A mesh's triangles keep their index
// order; which side of a face a query meets is the scene's to decide from
// the engine's coordinates (backend.hpp), and the solver is asked to meet
// both.
// Source: Jolt Physics, cf16769bb0ed, Docs/Architecture.md:748
constexpr math::AxisBasis kSolverBasis{{0, 1, 2}, {1, -1, 1}};
// Standard gravity, metres a second squared.
constexpr float kGravity = 9.81F;

JPH::Vec3 to_solver(const math::Vector3f& vector) {
  const math::Vector3f solver = math::to_engine_point(kSolverBasis, vector);
  return JPH::Vec3(solver.x, solver.y, solver.z);
}

JPH::Quat to_solver(const math::Quaternion4f& rotation) {
  const math::Quaternion4f solver = math::to_engine_rotation(kSolverBasis, rotation);
  return JPH::Quat(solver.x, solver.y, solver.z, solver.w);
}

// A secondary rig body's user value carries this bit (contract 7): no
// query meets it.
constexpr std::uint64_t kRigBodyTag = std::uint64_t{1} << 63U;

// The scene's body filter: the visitor decides by the key a body carries;
// a rig body is refused before it is asked.
class KeyFilter final : public JPH::BodyFilter {
public:
  explicit KeyFilter(const Visitor& visitor) : visitor_(&visitor) {}
  [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& body) const override {
    return (body.GetUserData() & kRigBodyTag) == 0U && visitor_->accept(body.GetUserData());
  }

private:
  const Visitor* visitor_;
};

// The solver's components as they are, for an axial vector the caller
// changes itself.
math::Vector3f from_solver_raw(JPH::Vec3Arg vector) {
  return math::Vector3f{vector.GetX(), vector.GetY(), vector.GetZ()};
}

math::Vector3f from_solver(JPH::Vec3Arg vector) {
  return math::to_engine_point(kSolverBasis,
                               math::Vector3f{vector.GetX(), vector.GetY(), vector.GetZ()});
}

// A result of the library as the visitor takes it (backend.hpp, contract
// 6), with its key. Contact points are relative to the query's base offset.
// A ray gives its fraction; a cast or collide gives the contact points, the
// axis from the query's shape to the triangle, whose reverse is the contact
// normal, the depth and the fraction, a cast's key being its fraction or
// minus its depth at fraction 0.
SolverHit solver_hit(const JPH::RayCastResult& result, std::uint32_t face,
                     const math::Vector3f& /*base*/) {
  SolverHit hit{};
  hit.face = face;
  hit.fraction = result.mFraction;
  return hit;
}

SolverHit contact_hit(const JPH::CollideShapeResult& result, std::uint32_t face,
                      const math::Vector3f& base, float fraction) {
  SolverHit hit{};
  hit.face = face;
  hit.fraction = fraction;
  hit.overlapping = fraction == 0.0F;
  hit.depth = hit.overlapping ? result.mPenetrationDepth : 0.0F;
  hit.normal = (-from_solver(result.mPenetrationAxis)).safe_normal();
  hit.point = base + from_solver(result.mContactPointOn2);
  return hit;
}

SolverHit solver_hit(const JPH::ShapeCastResult& result, std::uint32_t face,
                     const math::Vector3f& base) {
  return contact_hit(result, face, base, result.mFraction);
}

SolverHit solver_hit(const JPH::CollideShapeResult& result, std::uint32_t face,
                     const math::Vector3f& base) {
  return contact_hit(result, face, base, 0.0F);
}

// OnBody comes before a body's hits and OnBodyEnd after them; the
// early-out fraction is the one under which hits are still reported, and
// OnBodyEnd comes before the fraction is handed back to the broad phase. The
// face is the triangle's user value.
// The check flags the library's collector base for leaving an unused
// virtual member uninstantiated, which only a change to the library could
// fix.
template <class Base>
// NOLINTNEXTLINE(portability-template-virtual-member-function)
class VisitorCollector final : public Base {
public:
  VisitorCollector(Visitor& visitor, const math::Vector3f& base)
      : visitor_(&visitor), base_(base) {}

  void OnBody(const JPH::Body& body) override {
    // Every body holds one mesh shape (add_body).
    mesh_ = static_cast<const JPH::MeshShape*>(body.GetShape());
    visitor_->begin_body(body.GetUserData(), this->GetEarlyOutFraction());
  }

  void AddHit(const typename Base::ResultType& result) override {
    const std::uint32_t face = mesh_->GetTriangleUserData(result.mSubShapeID2);
    const float limit = visitor_->hit(solver_hit(result, face, base_), this->GetEarlyOutFraction());
    if (limit < this->GetEarlyOutFraction()) {
      this->UpdateEarlyOutFraction(limit);
    }
  }

  void OnBodyEnd() override {
    this->ResetEarlyOutFraction(visitor_->end_body(this->GetEarlyOutFraction()));
  }

private:
  Visitor* visitor_;
  math::Vector3f base_;
  const JPH::MeshShape* mesh_{};
};

// The query's shape, made on the stack and never counted, so a query
// allocates nothing; `run` is called with it. A box's half extents include
// the convex radius, so a radius of 0 is the box itself. A capsule is a
// cylinder's half height and a radius; with no cylinder the settings make a
// sphere. An embedded object is never deleted.
template <class Run> void with_shape(const QueryShape& shape, Run run) {
  switch (shape.kind) {
  case ShapeKind::Sphere: {
    JPH::SphereShape sphere(shape.radius);
    sphere.SetEmbedded();
    run(static_cast<const JPH::Shape&>(sphere));
    return;
  }
  case ShapeKind::Box: {
    // Half extents are sizes along the shape's own axes, not a direction:
    // J moves no axis, so they cross unchanged.
    JPH::BoxShape box(JPH::Vec3(shape.half_extents.x, shape.half_extents.y, shape.half_extents.z),
                      0.0F);
    box.SetEmbedded();
    run(static_cast<const JPH::Shape&>(box));
    return;
  }
  case ShapeKind::Capsule: {
    const float cylinder = shape.half_height - shape.radius;
    if (cylinder <= 0.0F) {
      JPH::SphereShape sphere(shape.radius);
      sphere.SetEmbedded();
      run(static_cast<const JPH::Shape&>(sphere));
      return;
    }
    JPH::CapsuleShape capsule(cylinder, shape.radius);
    capsule.SetEmbedded();
    run(static_cast<const JPH::Shape&>(capsule));
    return;
  }
  }
}

// A query shape's place in the solver. The library's capsule stands along
// its own y and the engine's along its own z (query.hpp, contract 1), so a
// capsule is turned a quarter about its x first, which carries its y to z.
JPH::RMat44 placed(const QueryShape& shape, const math::Vector3f& at,
                   const math::Quaternion4f& rotation) {
  const JPH::Quat stand = shape.kind == ShapeKind::Capsule
                              ? JPH::Quat::sRotation(JPH::Vec3::sAxisX(), 0.5F * JPH::JPH_PI)
                              : JPH::Quat::sIdentity();
  return JPH::RMat44::sRotationTranslation(to_solver(rotation) * stand, to_solver(at));
}

} // namespace

// The five hooks are set before any other call; then the factory and the
// types are registered once, and torn down in the reverse order.
bool start(memory::Allocator& allocator) {
  if (g_allocator != nullptr) {
    return false;
  }
  g_allocator = &allocator;
  JPH::Allocate = &allocate_hook;
  JPH::Reallocate = &reallocate_hook;
  JPH::Free = &free_hook;
  JPH::AlignedAllocate = &aligned_allocate_hook;
  JPH::AlignedFree = &aligned_free_hook;
  JPH::Trace = &trace_hook;
#ifdef JPH_ENABLE_ASSERTS
  JPH::AssertFailed = &assert_failed_hook;
#endif
  JPH::Factory::sInstance = new JPH::Factory();
  JPH::RegisterTypes();
  return true;
}

void stop() noexcept {
  if (g_allocator == nullptr) {
    return;
  }
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
  JPH::Allocate = nullptr;
  JPH::Reallocate = nullptr;
  JPH::Free = nullptr;
  JPH::AlignedAllocate = nullptr;
  JPH::AlignedFree = nullptr;
  g_allocator = nullptr;
}

namespace {

// One secondary rig's library objects (contract 7), by the asset's order.
struct Rig {
  bool live{};
  std::vector<JPH::BodyID> bodies{};
  std::vector<JPH::BodyID> colliders{};
  JPH::BodyID floor{};
  // The root the floor stands under (the first in node order).
  std::uint32_t floor_root{};
  std::vector<std::int32_t> parents{};
  std::vector<float> masses{};
  // Per body: its applied acceleration in its own frame, in the solver's
  // axes (zero for a root).
  std::vector<JPH::Vec3> applied{};
  // Per body: its joint, null for a root.
  std::vector<JPH::Ref<ConditionedJoint>> joints{};
  std::vector<JPH::Ref<JPH::Constraint>> attachments{};
  JPH::Ref<JPH::GroupFilterTable> filter{};
  float decay_rate{};
  // The dynamic bodies in the endpoint projection's order: by joint depth
  // from their kinematic root, then by index (contract 7).
  std::vector<std::uint32_t> projection_order{};
  // The last step's projection of each body (zero for a root), and the
  // poses it works on.
  std::vector<SecondaryProjection> projections{};
  std::vector<JointPose> poses{};
  std::vector<ProjectionDelta> deltas{};
  // Contract 8: whether the step simulates the rig, the gravity factor each
  // dynamic body was made with and the scale it is multiplied by; every
  // body, collider and the floor, and their velocities held while a step
  // leaves the rig out.
  bool simulating{true};
  float gravity_factor{1.0F};
  float gravity_scale{1.0F};
  std::vector<JPH::BodyID> every{};
  std::vector<JPH::Vec3> held_linear{};
  std::vector<JPH::Vec3> held_angular{};
#if BW_CAPTURE_TRACE
  // The last carry (bw/physics/scene.hpp, contract 11).
  SecondaryCarryTrace carry{};
#endif
};

#if BW_CAPTURE_TRACE
// A rig body's place and velocities in engine terms, for the carry trace.
struct TracedState {
  Place place{};
  math::Vector3f linear{math::zero_init};
  math::Vector3f angular{math::zero_init};
};
TracedState traced_state(const JPH::BodyInterface& interface, JPH::BodyID id) {
  JPH::RVec3 position = JPH::RVec3::sZero();
  JPH::Quat rotation = JPH::Quat::sIdentity();
  interface.GetPositionAndRotation(id, position, rotation);
  return {Place{from_solver(JPH::Vec3(position)),
                math::to_engine_rotation(kSolverBasis,
                                         math::Quaternion4f{rotation.GetX(), rotation.GetY(),
                                                            rotation.GetZ(), rotation.GetW()})},
          from_solver(interface.GetLinearVelocity(id)),
          math::to_engine_axial(kSolverBasis, from_solver_raw(interface.GetAngularVelocity(id)))};
}
// Before (`after` false) or after the carry, every body and collider.
void trace_carry(const JPH::BodyInterface& interface, Rig& r, bool after) {
  r.carry.bodies.resize(r.bodies.size());
  r.carry.colliders.resize(r.colliders.size());
  const auto write = [&](SecondaryCarryState& out, JPH::BodyID id) {
    const TracedState now = traced_state(interface, id);
    (after ? out.after : out.before) = now.place;
    (after ? out.linear_after : out.linear_before) = now.linear;
    (after ? out.angular_after : out.angular_before) = now.angular;
  };
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    write(r.carry.bodies[k], r.bodies[k]);
  }
  for (std::size_t c = 0; c < r.colliders.size(); ++c) {
    write(r.carry.colliders[c], r.colliders[c]);
  }
}
#endif

// The floor box's half extents: wide and flat, its top the floor.
constexpr float kFloorHalfWidth = 50.0F;
constexpr float kFloorHalfThickness = 0.5F;
// Velocity caps stated rather than defaulted: the library's documented
// defaults, 500 m/s and a quarter turn a 1/60 s step.
constexpr float kMaxLinearVelocity = 500.0F;
constexpr float kMaxAngularVelocity = 0.25F * JPH::JPH_PI * 60.0F;
// The body pairs and contact constraints a step may hold, per body of the
// scene.
constexpr std::uint32_t kPairsPerBody = 8;

JPH::Vec3 point_in(const JPH::Body& body, const std::array<float, 3>& local) {
  // The library places a constraint relative to the body's centre of mass.
  return to_solver(math::Vector3f{local[0], local[1], local[2]}) -
         body.GetShape()->GetCenterOfMass();
}

JPH::Quat rotation_of(const std::array<float, 4>& q) {
  return to_solver(math::Quaternion4f{q[0], q[1], q[2], q[3]});
}

JPH::RVec3 position_of(const Place& place) { return to_solver(place.position); }

// The floor box's centre, its top at `floor`: the point of a grid of half
// the box's half width nearest a root of the rig, so the root is always at
// least three quarters of the half width inside the box's edge. A function
// of the root's place alone: the box stays where it is while the rig moves
// within one cell of the grid, and steps by a whole cell, without velocity,
// when it leaves it; the box is level, so its step changes no contact
// within its width.
constexpr float kFloorCell = 0.5F * kFloorHalfWidth;
JPH::RVec3 floor_centre(const Place& under, float floor) {
  return to_solver(math::Vector3f{std::round(under.position.x / kFloorCell) * kFloorCell,
                                  std::round(under.position.y / kFloorCell) * kFloorCell,
                                  floor - kFloorHalfThickness});
}

// The rotation from a joint frame (x the twist axis, y the plane axis) to
// its body, as the library's swing-twist joint builds it from those axes.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:105-113
JPH::Quat constraint_to_body(JPH::QuatArg frame) {
  const JPH::Vec3 twist = frame * JPH::Vec3::sAxisX();
  const JPH::Vec3 plane = frame * JPH::Vec3::sAxisY();
  const JPH::Vec3 normal = plane.Cross(twist);
  return JPH::Mat44(JPH::Vec4(twist, 0), JPH::Vec4(normal, 0), JPH::Vec4(plane, 0),
                    JPH::Vec4(0, 0, 0, 1))
      .GetQuaternion();
}

// A body's installed inverse mass and principal inverse inertias, in the
// order the library installed them; zeros for a body that is not dynamic.
SecondaryJointMass installed_mass(const JPH::Body& body) {
  if (!body.IsDynamic()) {
    return {};
  }
  const JPH::MotionProperties& motion = *body.GetMotionProperties();
  const JPH::Vec3 inverse = motion.GetInverseInertiaDiagonal();
  return {motion.GetInverseMass(), {inverse.GetX(), inverse.GetY(), inverse.GetZ()}};
}

// A joint end from its conditioned values and the body's installed
// principal frame.
JointEnd joint_end(const JPH::Body& body, const SecondaryJointMass& local) {
  if (!body.IsDynamic()) {
    return {};
  }
  return {local.inverse_mass,
          JPH::Vec3(local.inverse_inertia[0], local.inverse_inertia[1], local.inverse_inertia[2]),
          body.GetMotionProperties()->GetInertiaRotation()};
}

} // namespace

struct World::State {
  OneLayer layers{};
  JPH::ObjectVsBroadPhaseLayerFilter object_vs_broad_phase{};
  StaticRigPairs object_pairs{};
  JPH::PhysicsSystem system{};
  // The meshes built, by handle.
  std::vector<JPH::RefConst<JPH::Shape>> meshes{};
  // The secondary rigs, by handle.
  std::vector<Rig> rigs{};
  // A step's scratch through the registration's allocator, and its one
  // thread.
  JPH::TempAllocatorMalloc temporary{};
  JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
};

World::World() : state_(std::make_unique<State>()) {}

// The bodies go with the system; the meshes after them.
World::~World() = default;

// Init takes neither a job system nor a temporary allocator; Update alone
// needs them. A body mutex count of 0 would read the hardware's concurrency.
//
// Nothing steps, so the body pairs and contact constraints a solve keeps are
// asked as 0 and the library keeps its own minimum.
// One body mutex: queries come from one thread at a time
// (bw/physics/scene.hpp, contract 8) and nothing else touches a body.
std::unique_ptr<World> World::create(std::uint32_t max_bodies, std::uint32_t max_rig_bodies) {
  std::unique_ptr<World> world(new World());
  State& state = *world->state_;
  const std::uint32_t total = max_bodies + max_rig_bodies;
  const std::uint32_t pairs = max_rig_bodies == 0U ? 0U : total * kPairsPerBody;
  state.system.Init(total, 1, pairs, pairs, state.layers, state.object_vs_broad_phase,
                    state.object_pairs);
  // Gravity is the engine's -z at standard strength, crossed into the
  // solver's frame like every other direction.
  state.system.SetGravity(to_solver(math::Vector3f{0.0F, 0.0F, -kGravity}));
  return world;
}

// Vertices, indexed triangles, per-triangle user data. The indexed
// constructor sanitizes: degenerate triangles are removed, and a duplicate
// is one equal in its user value too, so a triangle stored twice keeps both
// faces.
MeshResult World::build_mesh(std::span<const float> positions,
                             std::span<const std::uint32_t> indices) {
  MeshResult result{};
  JPH::VertexList vertices;
  vertices.reserve(positions.size() / 3U);
  for (std::size_t v = 0; v + 2U < positions.size(); v += 3U) {
    const JPH::Vec3 solver =
        to_solver(math::Vector3f{positions[v], positions[v + 1U], positions[v + 2U]});
    vertices.push_back(JPH::Float3(solver.GetX(), solver.GetY(), solver.GetZ()));
  }
  JPH::IndexedTriangleList triangles;
  triangles.reserve(indices.size() / 3U);
  for (std::size_t t = 0; t + 2U < indices.size(); t += 3U) {
    triangles.push_back(JPH::IndexedTriangle(indices[t], indices[t + 1U], indices[t + 2U], 0,
                                             static_cast<JPH::uint32>(t / 3U)));
  }
  const std::size_t given = triangles.size();
  JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles));
  settings.mPerTriangleUserData = true;
  result.faces_removed = static_cast<std::uint32_t>(given - settings.mIndexedTriangles.size());
  if (settings.mIndexedTriangles.empty()) {
    result.error = "every triangle was left out: none has an area the solver can hold";
    return result;
  }
  const JPH::ShapeSettings::ShapeResult made = settings.Create();
  if (made.HasError()) {
    result.error = std::string(made.GetError().c_str());
    if (result.error.empty()) {
      result.error = "the solver refused the mesh and gave no text";
    }
    return result;
  }
  result.mesh = static_cast<std::uint32_t>(state_->meshes.size());
  state_->meshes.push_back(made.Get());
  return result;
}

void World::release_mesh(std::uint32_t mesh) noexcept { state_->meshes[mesh] = nullptr; }

// A static body of a shape, with its user value; an invalid id when the
// system has no room.
//
// Bodies are not added in batches, and the broad phase is not rebuilt after
// many single adds: a body is met by queries from the call that adds it
// (bw/physics/scene.hpp, contract 4), so each is added alone, and a stage
// piece is a few bodies (one a category and mesh).
std::optional<std::uint32_t> World::add_body(std::uint32_t mesh, const math::Vector3f& location,
                                             const math::Quaternion4f& rotation,
                                             std::uint64_t key) {
  JPH::BodyCreationSettings settings(state_->meshes[mesh].GetPtr(), to_solver(location),
                                     to_solver(rotation), JPH::EMotionType::Static, kStaticLayer);
  settings.mUserData = key;
  const JPH::BodyID id = state_->system.GetBodyInterfaceNoLock().CreateAndAddBody(
      settings, JPH::EActivation::DontActivate);
  if (id.IsInvalid()) {
    return std::nullopt;
  }
  return id.GetIndexAndSequenceNumber();
}

// A body removed from the broad phase, then destroyed.
void World::remove_body(std::uint32_t body) noexcept {
  JPH::BodyInterface& bodies = state_->system.GetBodyInterfaceNoLock();
  const JPH::BodyID id(body);
  bodies.RemoveBody(id);
  bodies.DestroyBody(id);
}

// The ray cast with a collector and a body filter: the origin and the
// direction with its length, and the back-face mode. One hit a triangle
// under the early-out fraction.
void World::cast_ray(const math::Vector3f& from, const math::Vector3f& to, Visitor& visitor) const {
  const JPH::RRayCast ray(to_solver(from), to_solver(to - from));
  JPH::RayCastSettings settings;
  // Which side a face is met from is the scene's to decide, per
  // description.
  settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
  VisitorCollector<JPH::CastRayCollector> collector(visitor, from);
  const KeyFilter filter(visitor);
  state_->system.GetNarrowPhaseQueryNoLock().CastRay(ray, settings, collector, {}, {}, filter);
}

// The cast, its results relative to a base offset near the shape: from the
// shape's centre at its rotation along a direction, with the back-face mode
// and the deepest point of a start in penetration; every edge active, the
// mode for a query that wants all its contacts.
void World::cast_shape(const QueryShape& shape, const math::Vector3f& from,
                       const math::Vector3f& to, const math::Quaternion4f& rotation,
                       Visitor& visitor) const {
  JPH::ShapeCastSettings settings;
  settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
  settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
  settings.mReturnDeepestPoint = true;
  VisitorCollector<JPH::CastShapeCollector> collector(visitor, from);
  const KeyFilter filter(visitor);
  with_shape(shape, [&](const JPH::Shape& query) {
    const JPH::RShapeCast cast(&query, JPH::Vec3::sReplicate(1.0F), placed(shape, from, rotation),
                               to_solver(to - from));
    state_->system.GetNarrowPhaseQueryNoLock().CastShape(cast, settings, to_solver(from), collector,
                                                         {}, {}, filter);
  });
}

// The collide of a shape at rest; its settings: no separation distance,
// the back-face mode.
void World::collide_shape(const QueryShape& shape, const math::Vector3f& at,
                          const math::Quaternion4f& rotation, Visitor& visitor) const {
  JPH::CollideShapeSettings settings;
  settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
  settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
  VisitorCollector<JPH::CollideShapeCollector> collector(visitor, at);
  const KeyFilter filter(visitor);
  with_shape(shape, [&](const JPH::Shape& query) {
    state_->system.GetNarrowPhaseQueryNoLock().CollideShape(
        &query, JPH::Vec3::sReplicate(1.0F), placed(shape, at, rotation), settings, to_solver(at),
        collector, {}, {}, filter);
  });
}

// Contract 7: the rig's bodies in node order, then its colliders and its
// floor, then its joints and attachments.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SpringSettings.h:19-69 (the
// mass-normalised stiffness, s^-2, for the motor and the distance spring)
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.h:32-60
// Source: pipeline review codex/p4-review.md, 2026, decisions 4, 5 and 7 (kappa = 6/R as an
// inertia-normalised coefficient, root-to-root edges dropped, damping per actual step)
// Omitted: the library's sleeping; the rig is driven every tick and never sleeps.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
std::optional<std::uint32_t> World::add_rig(const SecondaryAssetView& asset,
                                            std::span<const Place> bodies,
                                            std::span<const Place> colliders, float floor) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  State& state = *state_;
  const SecondaryPayloadHeader& h = asset.header();
  // The world keeps its own iterations; a rig's must be those, its
  // constraints taking their own budget (kRigConstraintIterations).
  const JPH::PhysicsSettings& world = state.system.GetPhysicsSettings();
  const bool iterations = h.velocity_iterations == world.mNumVelocitySteps &&
                          h.position_iterations == world.mNumPositionSteps;
  const bool along = h.gravity[0] == 0.0F && h.gravity[1] == 0.0F && h.gravity[2] < 0.0F;
  // Each dynamic body is given its conditioned solver inertia
  // (secondary_asset.hpp, contract 9). The library replaces a principal
  // inertia whose squared length is at or under its near-zero bound with a
  // sphere of radius 1; a body whose solver inertia is still there, or not
  // finite and positive, is refused rather than simulated with an inertia
  // it does not have.
  // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/MotionProperties.cpp:46-56
  std::vector<std::array<float, 3>> solver_inertia(asset.body_count());
  // Each dynamic body's centre of mass, its mass capsule's centre.
  std::vector<JPH::Vec3> mass_centre(asset.body_count(), JPH::Vec3::sZero());
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    if (asset.body(k).kind != static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
      continue;
    }
    solver_inertia[k] = secondary_solver_inertia(asset, k).inertia;
    const std::array<float, 3>& centre = asset.body(k).capsule_centre;
    mass_centre[k] = to_solver(math::Vector3f{centre[0], centre[1], centre[2]});
    const std::array<float, 3>& i = solver_inertia[k];
    const bool usable =
        std::all_of(i.begin(), i.end(), [](float v) { return std::isfinite(v) && v > 0.0F; });
    // A joint's swing limits are ones the rig's joint solves
    // (conditioned_joint.hpp, contract 1).
    const SecondaryBodyRecord b = asset.body(k);
    if (!usable || JPH::Vec3(i[0], i[1], i[2]).IsNearZero() ||
        !limits_reached(b.swing_limits[1], b.swing_limits[0])) {
      return std::nullopt;
    }
  }
  if (!along || !iterations ||
      state.system.GetNumBodies() + asset.body_count() + asset.collider_count() + 1U >
          state.system.GetMaxBodies()) {
    return std::nullopt;
  }
  const auto handle = static_cast<std::uint32_t>(state.rigs.size());
  Rig rig;
  rig.live = true;
  rig.decay_rate = h.decay_rate;
  const std::uint32_t places = asset.body_count() + asset.collider_count() + 1U;
  rig.filter = new JPH::GroupFilterTable(places);
  for (std::uint32_t p = 0; p < asset.disabled_pair_count(); ++p) {
    const SecondaryPairRecord pair = asset.disabled_pair(p);
    rig.filter->DisableCollision(pair.a, pair.b);
  }
  JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  const auto create = [&](JPH::BodyCreationSettings& settings, std::uint32_t place) {
    settings.mUserData = kRigBodyTag | (std::uint64_t{handle} << 16U) | place;
    settings.mCollisionGroup = JPH::CollisionGroup(rig.filter, handle, place);
    settings.mAllowSleeping = false;
    settings.mFriction = h.friction;
    settings.mRestitution = h.restitution;
    settings.mMaxLinearVelocity = kMaxLinearVelocity;
    settings.mMaxAngularVelocity = kMaxAngularVelocity;
    return interface.CreateAndAddBody(settings, JPH::EActivation::Activate);
  };
  const float world_gravity = -state.system.GetGravity().GetZ();
  rig.gravity_factor = -h.gravity[2] / world_gravity;
  bool rooted = false;
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    const SecondaryBodyRecord b = asset.body(k);
    if (!rooted && b.kind == static_cast<std::uint32_t>(SecondaryBodyKind::Root)) {
      rig.floor_root = k;
      rooted = true;
    }
    rig.parents.push_back(b.parent);
    rig.masses.push_back(b.mass);
    rig.applied.push_back(to_solver(math::Vector3f{
        b.applied_acceleration[0], b.applied_acceleration[1], b.applied_acceleration[2]}));
    JPH::Ref<JPH::Shape> shape;
    JPH::EMotionType motion = JPH::EMotionType::Kinematic;
    if (b.kind == static_cast<std::uint32_t>(SecondaryBodyKind::Root)) {
      shape = new JPH::EmptyShape();
    } else {
      motion = JPH::EMotionType::Dynamic;
      // The body collides with its contact sphere alone; its centre of mass
      // is moved to the mass capsule's centre, which never collides.
      // Source: Jolt Physics, cf16769bb0ed,
      // Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h:22-49
      const JPH::Vec3 contact =
          to_solver(math::Vector3f{b.contact_centre[0], b.contact_centre[1], b.contact_centre[2]});
      JPH::Ref<JPH::Shape> sphere = new JPH::RotatedTranslatedShape(
          contact, JPH::Quat::sIdentity(), new JPH::SphereShape(b.contact_radius));
      shape = new JPH::OffsetCenterOfMassShape(sphere, mass_centre[k] - contact);
    }
    JPH::BodyCreationSettings settings(shape, position_of(bodies[k]), to_solver(bodies[k].rotation),
                                       motion, kRigLayer);
    if (motion == JPH::EMotionType::Dynamic) {
      // A small shape at speed is cast along its motion each step.
      // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/MotionQuality.h:16-22
      settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
      const JPH::Mat44 turn = JPH::Mat44::sRotation(rotation_of(b.inertia_rotation));
      settings.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
      settings.mMassPropertiesOverride.mMass = b.mass;
      const std::array<float, 3>& inertia = solver_inertia[k];
      settings.mMassPropertiesOverride.mInertia =
          turn * JPH::Mat44::sScale(JPH::Vec3(inertia[0], inertia[1], inertia[2])) *
          turn.Transposed3x3();
      settings.mGravityFactor = rig.gravity_factor;
      settings.mLinearDamping = 0.0F;
      settings.mAngularDamping = 0.0F;
    }
    rig.bodies.push_back(create(settings, k));
  }
  for (std::uint32_t c = 0; c < asset.collider_count(); ++c) {
    const SecondaryColliderRecord r = asset.collider(c);
    JPH::Ref<JPH::Shape> capsule = new JPH::CapsuleShape(r.half_length, r.radius);
    const JPH::Vec3 axis = to_solver(math::Vector3f{r.axis[0], r.axis[1], r.axis[2]});
    JPH::Ref<JPH::Shape> shape = new JPH::RotatedTranslatedShape(
        to_solver(math::Vector3f{r.centre[0], r.centre[1], r.centre[2]}),
        JPH::Quat::sFromTo(JPH::Vec3::sAxisY(), axis.Normalized()), capsule);
    JPH::BodyCreationSettings settings(shape, position_of(colliders[c]),
                                       to_solver(colliders[c].rotation),
                                       JPH::EMotionType::Kinematic, kRigLayer);
    rig.colliders.push_back(create(settings, asset.body_count() + c));
  }
  {
    JPH::Ref<JPH::Shape> box =
        new JPH::BoxShape(JPH::Vec3(kFloorHalfWidth, kFloorHalfWidth, kFloorHalfThickness), 0.0F);
    JPH::BodyCreationSettings settings(box, floor_centre(bodies[rig.floor_root], floor),
                                       JPH::Quat::sIdentity(), JPH::EMotionType::Kinematic,
                                       kRigLayer);
    rig.floor = create(settings, places - 1U);
  }
  if (std::any_of(rig.bodies.begin(), rig.bodies.end(),
                  [](JPH::BodyID id) { return id.IsInvalid(); }) ||
      std::any_of(rig.colliders.begin(), rig.colliders.end(),
                  [](JPH::BodyID id) { return id.IsInvalid(); }) ||
      rig.floor.IsInvalid()) {
    state.rigs.push_back(std::move(rig));
    remove_rig(handle);
    return std::nullopt;
  }
  const JPH::BodyLockInterfaceNoLock& locks = state.system.GetBodyLockInterfaceNoLock();
  // The principal inertias the library installed are the solver inertias
  // given, in its own order: a decomposition that fell back is refused; and
  // the shape's centre of mass is the mass capsule's, which the joints'
  // and attachments' points are measured from.
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    if (asset.body(k).kind != static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
      continue;
    }
    const JPH::Vec3 com = locks.TryGetBody(rig.bodies[k])->GetShape()->GetCenterOfMass();
    if (!com.IsClose(mass_centre[k], kCentreOfMassTolerance * kCentreOfMassTolerance)) {
      state.rigs.push_back(std::move(rig));
      remove_rig(handle);
      return std::nullopt;
    }
    const JPH::Vec3 installed =
        locks.TryGetBody(rig.bodies[k])->GetMotionProperties()->GetInverseInertiaDiagonal();
    std::array<float, 3> got{installed.GetX(), installed.GetY(), installed.GetZ()};
    std::array<float, 3> want{1.0F / solver_inertia[k][0], 1.0F / solver_inertia[k][1],
                              1.0F / solver_inertia[k][2]};
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    for (std::size_t i = 0; i < 3; ++i) {
      if (!(std::abs(got.at(i) - want.at(i)) <= kInstalledInertiaTolerance * want.at(i))) {
        state.rigs.push_back(std::move(rig));
        remove_rig(handle);
        return std::nullopt;
      }
    }
  }
  rig.joints.resize(asset.body_count());
  // The hard-joint forest: each dynamic body has one parent, a body of the
  // rig other than itself, and its parents reach a kinematic root without a
  // cycle; its depth is the joints between it and that root.
  {
    std::vector<std::uint32_t> depth(asset.body_count(), 0U);
    for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
      if (asset.body(k).kind != static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
        continue;
      }
      std::uint32_t at = k;
      std::uint32_t joints = 0;
      while (asset.body(at).kind == static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
        const std::int32_t parent = asset.body(at).parent;
        if (parent < 0 || static_cast<std::uint32_t>(parent) >= asset.body_count() ||
            static_cast<std::uint32_t>(parent) == at || joints >= asset.body_count()) {
          state.rigs.push_back(std::move(rig));
          remove_rig(handle);
          return std::nullopt;
        }
        at = static_cast<std::uint32_t>(parent);
        ++joints;
      }
      depth[k] = joints;
      rig.projection_order.push_back(k);
    }
    std::stable_sort(rig.projection_order.begin(), rig.projection_order.end(),
                     [&depth](std::uint32_t a, std::uint32_t b) { return depth[a] < depth[b]; });
    rig.projections.assign(asset.body_count(), SecondaryProjection{});
    rig.poses.assign(asset.body_count(), JointPose{});
    rig.deltas.assign(asset.body_count(), ProjectionDelta{});
  }
  // A main joint's priority: 1 + the joint edges below its child, so the
  // joints nearer the root solve later; the attachments solve first, at 0.
  // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Ragdoll/Ragdoll.cpp:192-217
  // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/ConstraintManager.cpp:103-115
  std::vector<std::uint32_t> below(asset.body_count(), 0U);
  for (std::uint32_t k = asset.body_count(); k-- > 0U;) {
    const SecondaryBodyRecord b = asset.body(k);
    if (b.kind == static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
      const auto parent = static_cast<std::size_t>(b.parent);
      below[parent] = std::max(below[parent], below[k] + 1U);
    }
  }
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    const SecondaryBodyRecord b = asset.body(k);
    if (b.kind != static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
      continue;
    }
    const auto parent = static_cast<std::uint32_t>(b.parent);
    JPH::Body& one = *locks.TryGetBody(rig.bodies[parent]);
    JPH::Body& two = *locks.TryGetBody(rig.bodies[k]);
    ConditionedJointSettings joint;
    joint.position1 = point_in(one, b.frame_in_parent.position);
    joint.constraint_to_body1 = constraint_to_body(rotation_of(b.frame_in_parent.rotation));
    joint.position2 = point_in(two, b.frame_in_child.position);
    joint.constraint_to_body2 = constraint_to_body(rotation_of(b.frame_in_child.rotation));
    // The asset's swing limits are about its frame's y and z;
    // constraint_to_body puts the frame's y on the joint's z and its z on
    // the joint's -y (conditioned_joint.hpp, contract 5).
    joint.swing_limit_z = b.swing_limits[0];
    joint.swing_limit_y = b.swing_limits[1];
    // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/Constraint.h:80-88, 113-124
    joint.mNumVelocityStepsOverride = kRigConstraintIterations;
    joint.mNumPositionStepsOverride = kRigConstraintIterations;
    joint.mConstraintPriority = 1U + below[k];
    joint.swing_motor.mSpringSettings = JPH::SpringSettings(
        JPH::ESpringMode::MassNormalizedStiffnessAndDamping, b.rest_stiffness[0], 0.0F);
    // The joint's own mass properties (secondary_asset.hpp, contract 10),
    // from each end's installed inverse mass and principal inverse
    // inertias, in the principal frame the library installed with them.
    const SecondaryJointConditioning local =
        secondary_joint_conditioning(installed_mass(one), installed_mass(two));
    joint.end1 = joint_end(one, local.parent);
    joint.end2 = joint_end(two, local.child);
    rig.joints[k] = static_cast<ConditionedJoint*>(joint.Create(one, two));
  }
  for (std::uint32_t a = 0; a < asset.attachment_count(); ++a) {
    const SecondaryAttachmentRecord r = asset.attachment(a);
    JPH::Body& one = *locks.TryGetBody(rig.bodies[r.a]);
    JPH::Body& two = *locks.TryGetBody(rig.bodies[r.b]);
    JPH::DistanceConstraintSettings spring;
    spring.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
    spring.mPoint1 = -one.GetShape()->GetCenterOfMass();
    spring.mPoint2 = -two.GetShape()->GetCenterOfMass();
    spring.mMinDistance = r.rest_length;
    spring.mMaxDistance = r.rest_length;
    spring.mLimitsSpringSettings =
        JPH::SpringSettings(JPH::ESpringMode::MassNormalizedStiffnessAndDamping, r.stiffness, 0.0F);
    spring.mNumVelocityStepsOverride = kRigConstraintIterations;
    spring.mNumPositionStepsOverride = kRigConstraintIterations;
    spring.mConstraintPriority = 0U;
    rig.attachments.emplace_back(spring.Create(one, two));
  }
  for (const JPH::Ref<ConditionedJoint>& joint : rig.joints) {
    if (joint != nullptr) {
      state.system.AddConstraint(joint);
    }
  }
  for (const JPH::Ref<JPH::Constraint>& spring : rig.attachments) {
    state.system.AddConstraint(spring);
  }
  rig.every = rig.bodies;
  rig.every.insert(rig.every.end(), rig.colliders.begin(), rig.colliders.end());
  rig.every.push_back(rig.floor);
  rig.held_linear.assign(rig.every.size(), JPH::Vec3::sZero());
  rig.held_angular.assign(rig.every.size(), JPH::Vec3::sZero());
  state.rigs.push_back(std::move(rig));
  return handle;
}

// Contract 7: the rig carried with its simulation space, so the space's
// motion reaches the bodies only through the pushes the drive gives;
// each body is moved about the space's old origin, which keeps the
// arithmetic near the rig.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Public/BoneControllers/AnimNode_RigidBody.h:24-32 (a
// component-space simulation: moving the whole mesh does not change the bodies' velocities)
// Omitted: keeping the bodies in the space's own coordinates as that file's simulation does; the
// rig stays in the world's scene with every other body, so it is moved with its space instead.
void World::carry_rig(std::uint32_t rig, const Place& from, const Place& to) {
#if BW_CAPTURE_TRACE
  {
    Rig& traced = state_->rigs[rig];
    traced.carry.from = from;
    traced.carry.to = to;
    traced.carry.carried = false;
    trace_carry(state_->system.GetBodyInterfaceNoLock(), traced, false);
    trace_carry(state_->system.GetBodyInterfaceNoLock(), traced, true);
  }
#endif
  if (from.position == to.position && from.rotation.x == to.rotation.x &&
      from.rotation.y == to.rotation.y && from.rotation.z == to.rotation.z &&
      from.rotation.w == to.rotation.w) {
    return;
  }
  State& state = *state_;
  Rig& r = state.rigs[rig];
  JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  const JPH::Quat turn =
      (to_solver(to.rotation) * to_solver(from.rotation).Conjugated()).Normalized();
  const JPH::Vec3 old_origin = to_solver(from.position);
  const JPH::Vec3 new_origin = to_solver(to.position);
  const auto carry = [&](JPH::BodyID id, bool dynamic) {
    JPH::RVec3 position = JPH::RVec3::sZero();
    JPH::Quat rotation = JPH::Quat::sIdentity();
    interface.GetPositionAndRotation(id, position, rotation);
    const JPH::Vec3 moved = new_origin + (turn * (JPH::Vec3(position) - old_origin));
    interface.SetPositionAndRotation(id, JPH::RVec3(moved), (turn * rotation).Normalized(),
                                     JPH::EActivation::DontActivate);
    if (dynamic) {
      interface.SetLinearAndAngularVelocity(id, turn * interface.GetLinearVelocity(id),
                                            turn * interface.GetAngularVelocity(id));
    }
  };
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    carry(r.bodies[k], r.joints[k] != nullptr);
  }
  for (const JPH::BodyID id : r.colliders) {
    carry(id, false);
  }
#if BW_CAPTURE_TRACE
  r.carry.carried = true;
  trace_carry(interface, r, true);
#endif
}

#if BW_CAPTURE_TRACE
void World::read_carry(std::uint32_t rig, SecondaryCarryTrace& out) const {
  out = state_->rigs[rig].carry;
}
#endif

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
void World::drive_rig(std::uint32_t rig, std::span<const Place> bodies,
                      std::span<const math::Quaternion4f> targets, std::span<const Place> colliders,
                      std::span<const math::Vector3f> accelerations, float floor, float seconds) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  State& state = *state_;
  Rig& r = state.rigs[rig];
  JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  // The library scales velocity by 1 - c h each step, so c = (1 - exp(-d h)) / h.
  // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/MotionProperties.inl:143-144
  const float damping = seconds > 0.0F ? -std::expm1(-r.decay_rate * seconds) / seconds : 0.0F;
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    if (r.joints[k] == nullptr) {
      interface.MoveKinematic(r.bodies[k], position_of(bodies[k]), to_solver(bodies[k].rotation),
                              seconds);
      continue;
    }
    const Place& parent = bodies[static_cast<std::size_t>(r.parents[k])];
    const math::Quaternion4f& target = targets.empty() ? bodies[k].rotation : targets[k];
    r.joints[k]->SetTargetOrientationBS(to_solver(parent.rotation).Conjugated() *
                                        to_solver(target));
    JPH::Body& body = *state.system.GetBodyLockInterfaceNoLock().TryGetBody(r.bodies[k]);
    body.GetMotionProperties()->SetLinearDamping(damping);
    body.GetMotionProperties()->SetAngularDamping(damping);
    // One force at the centre of mass, so no torque: the drive's
    // acceleration and the body's applied acceleration, turned from its own
    // frame by its rotation now, times its mass.
    // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/Body.h:179-185
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:1498-1504
    // (a force per body, each its own vector, added to that body)
    // Omitted: that node's field sampling at the body's position and its turn of a world vector
    // into the simulation space; the applied acceleration is fixed in the body's frame by the
    // asset, and the rig's bodies are in the world.
    body.AddForce((to_solver(accelerations[k]) + (body.GetRotation() * r.applied[k])) *
                  r.masses[k]);
  }
#if BW_CAPTURE_TRACE
  r.carry.forces.assign(r.bodies.size(), math::Vector3f{math::zero_init});
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    if (r.joints[k] != nullptr) {
      r.carry.forces[k] = from_solver(
          state.system.GetBodyLockInterfaceNoLock().TryGetBody(r.bodies[k])->GetAccumulatedForce());
    }
  }
#endif
  for (std::size_t c = 0; c < r.colliders.size(); ++c) {
    interface.MoveKinematic(r.colliders[c], position_of(colliders[c]),
                            to_solver(colliders[c].rotation), seconds);
  }
  // The floor is put at its centre for the root where it stands, then
  // moved to its height over the step: it rises or falls with the floor's
  // height and never slides, so a body resting on it is not dragged by the
  // character's run.
  const JPH::RVec3 under = floor_centre(bodies[r.floor_root], floor);
  const JPH::RVec3 standing = interface.GetPosition(r.floor);
  interface.SetPosition(r.floor, JPH::RVec3(under.GetX(), under.GetY(), standing.GetZ()),
                        JPH::EActivation::DontActivate);
  interface.MoveKinematic(r.floor, under, JPH::Quat::sIdentity(), seconds);
}

// Contract 7: after the library's update, every rig's joints read from the
// poses the update left, then projected parent before child
// (conditioned_joint.hpp, contract 4); each child's new place written
// through the body interface, which moves its bounds in the broad phase
// and leaves its velocities; then each joint's remaining gap read from the
// bodies as they stand.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/PhysicsEngine/PhysicsAsset.cpp:33-42 (one projection
// iteration) Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/BodyInterface.cpp:389-410
bool World::step(float seconds) {
  State& state = *state_;
  JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  const JPH::BodyLockInterfaceNoLock& locks = state.system.GetBodyLockInterfaceNoLock();
  // Contract 8: a rig the step leaves out sits out the update deactivated,
  // its velocities held (deactivation clears them) and its drives' forces
  // dropped; a constraint between two inactive bodies is not solved.
  // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/BodyManager.cpp:533-574
  // Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/TwoBodyConstraint.h:38
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:64,524-526
  // Departure: the source's node returns before simulating and keeps its bodies in a simulation
  // of its own; here the rig shares the world's update, so it is taken out of that update for the
  // step instead.
  for (Rig& rig : state.rigs) {
    if (!rig.live || rig.simulating) {
      continue;
    }
    for (std::size_t k = 0; k < rig.every.size(); ++k) {
      rig.held_linear[k] = interface.GetLinearVelocity(rig.every[k]);
      rig.held_angular[k] = interface.GetAngularVelocity(rig.every[k]);
    }
    for (std::size_t k = 0; k < rig.bodies.size(); ++k) {
      if (rig.joints[k] != nullptr) {
        JPH::Body& body = *locks.TryGetBody(rig.bodies[k]);
        body.ResetForce();
        body.ResetTorque();
      }
    }
    interface.DeactivateBodies(rig.every.data(), static_cast<int>(rig.every.size()));
  }
  static_cast<void>(state.system.Update(seconds, 1, &state.temporary, &state.jobs));
  for (Rig& rig : state.rigs) {
    if (!rig.live || rig.simulating) {
      continue;
    }
    interface.ActivateBodies(rig.every.data(), static_cast<int>(rig.every.size()));
    for (std::size_t k = 0; k < rig.every.size(); ++k) {
      interface.SetLinearAndAngularVelocity(rig.every[k], rig.held_linear[k], rig.held_angular[k]);
    }
  }
  for (Rig& rig : state.rigs) {
    if (!rig.live || !rig.simulating) {
      continue;
    }
    for (std::size_t k = 0; k < rig.bodies.size(); ++k) {
      const JPH::Body& body = *locks.TryGetBody(rig.bodies[k]);
      rig.poses[k] = JointPose{JPH::Vec3(body.GetCenterOfMassPosition()), body.GetRotation()};
      rig.deltas[k] = ProjectionDelta{};
    }
    for (const std::uint32_t k : rig.projection_order) {
      const auto parent = static_cast<std::size_t>(rig.parents[k]);
      const JPH::MotionProperties& motion = *locks.TryGetBody(rig.bodies[k])->GetMotionProperties();
      const ProjectionEnd end{motion.GetInverseMass(),
                              motion.GetInverseInertiaDiagonal().ReduceMin()};
      const EndpointProjection made =
          project_endpoint(rig.joints[k]->settings(), end, rig.poses[parent], rig.poses[k],
                           rig.deltas[parent], rig.deltas[k]);
      if (!made.ok) {
        return false;
      }
      rig.projections[k] = SecondaryProjection{
          made.gap_before, 0.0F, from_solver(rig.deltas[k].position),
          math::to_engine_axial(kSolverBasis, from_solver_raw(rig.deltas[k].rotation))};
    }
    for (const std::uint32_t k : rig.projection_order) {
      const JPH::Body& body = *locks.TryGetBody(rig.bodies[k]);
      const JointPose pose = moved(rig.poses[k], rig.deltas[k]);
      const JPH::Vec3 origin = pose.centre - pose.rotation * body.GetShape()->GetCenterOfMass();
      interface.SetPositionAndRotation(rig.bodies[k], JPH::RVec3(origin), pose.rotation,
                                       JPH::EActivation::DontActivate);
    }
    for (const std::uint32_t k : rig.projection_order) {
      const JPH::Body& child = *locks.TryGetBody(rig.bodies[k]);
      const JPH::Body& parent =
          *locks.TryGetBody(rig.bodies[static_cast<std::size_t>(rig.parents[k])]);
      const ConditionedJointSettings& joint = rig.joints[k]->settings();
      const JPH::Vec3 x0 =
          JPH::Vec3(parent.GetCenterOfMassPosition()) + parent.GetRotation() * joint.position1;
      const JPH::Vec3 x1 =
          JPH::Vec3(child.GetCenterOfMassPosition()) + child.GetRotation() * joint.position2;
      rig.projections[k].gap_after = (x1 - x0).Length();
    }
  }
  return true;
}

void World::read_rig(std::uint32_t rig, std::span<BodyState> out) const {
  const State& state = *state_;
  const Rig& r = state.rigs[rig];
  const JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    JPH::RVec3 position = JPH::RVec3::sZero();
    JPH::Quat rotation = JPH::Quat::sIdentity();
    interface.GetPositionAndRotation(r.bodies[k], position, rotation);
    const math::Vector3f p = from_solver(JPH::Vec3(position));
    const math::Quaternion4f q = math::to_engine_rotation(
        kSolverBasis,
        math::Quaternion4f{rotation.GetX(), rotation.GetY(), rotation.GetZ(), rotation.GetW()});
    out[k] =
        BodyState{Place{p, q}, from_solver(interface.GetLinearVelocity(r.bodies[k])),
                  math::to_engine_axial(kSolverBasis,
                                        from_solver_raw(interface.GetAngularVelocity(r.bodies[k]))),
                  r.projections[k]};
  }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void World::reset_rig(std::uint32_t rig, std::span<const Place> bodies,
                      std::span<const Place> colliders, float floor) {
  State& state = *state_;
  Rig& r = state.rigs[rig];
  JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  const auto put = [&](JPH::BodyID id, const Place& place) {
    interface.SetPositionAndRotation(id, position_of(place), to_solver(place.rotation),
                                     JPH::EActivation::Activate);
    interface.SetLinearAndAngularVelocity(id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
    interface.InvalidateContactCache(id);
  };
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    put(r.bodies[k], bodies[k]);
    if (r.joints[k] != nullptr) {
      JPH::Body& body = *state.system.GetBodyLockInterfaceNoLock().TryGetBody(r.bodies[k]);
      body.ResetForce();
      body.ResetTorque();
      r.joints[k]->ResetWarmStart();
    }
  }
  for (std::size_t c = 0; c < r.colliders.size(); ++c) {
    put(r.colliders[c], colliders[c]);
  }
  interface.SetPositionAndRotation(r.floor, floor_centre(bodies[r.floor_root], floor),
                                   JPH::Quat::sIdentity(), JPH::EActivation::Activate);
  interface.SetLinearAndAngularVelocity(r.floor, JPH::Vec3::sZero(), JPH::Vec3::sZero());
  interface.InvalidateContactCache(r.floor);
  for (const JPH::Ref<JPH::Constraint>& spring : r.attachments) {
    spring->ResetWarmStart();
  }
  std::fill(r.projections.begin(), r.projections.end(), SecondaryProjection{});
}

// Contract 8: the gravity factor is set only when the scale changes, so the
// default options leave the factor add_rig gave.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:104-105,807-809
// Departure: the source scales the simulation space's gravity for every body of the node; here it
// scales each dynamic body's factor, which is the same for the rig's bodies, and is set per rig.
void World::set_rig_options(std::uint32_t rig, bool simulating, float gravity_scale) {
  State& state = *state_;
  Rig& r = state.rigs[rig];
  r.simulating = simulating;
  if (gravity_scale == r.gravity_scale) {
    return;
  }
  r.gravity_scale = gravity_scale;
  const JPH::BodyLockInterfaceNoLock& locks = state.system.GetBodyLockInterfaceNoLock();
  for (std::size_t k = 0; k < r.bodies.size(); ++k) {
    if (r.joints[k] != nullptr) {
      locks.TryGetBody(r.bodies[k])
          ->GetMotionProperties()
          ->SetGravityFactor(r.gravity_factor * gravity_scale);
    }
  }
}

void World::remove_rig(std::uint32_t rig) noexcept {
  State& state = *state_;
  Rig& r = state.rigs[rig];
  for (const JPH::Ref<ConditionedJoint>& joint : r.joints) {
    if (joint != nullptr) {
      state.system.RemoveConstraint(joint);
    }
  }
  for (const JPH::Ref<JPH::Constraint>& spring : r.attachments) {
    state.system.RemoveConstraint(spring);
  }
  JPH::BodyInterface& interface = state.system.GetBodyInterfaceNoLock();
  const auto take = [&](JPH::BodyID id) {
    if (!id.IsInvalid()) {
      interface.RemoveBody(id);
      interface.DestroyBody(id);
    }
  };
  for (const JPH::BodyID id : r.bodies) {
    take(id);
  }
  for (const JPH::BodyID id : r.colliders) {
    take(id);
  }
  take(r.floor);
  r = Rig{};
}

} // namespace bw::physics::solver
