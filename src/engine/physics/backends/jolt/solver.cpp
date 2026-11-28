// The solver behind the scene (backend.hpp), implemented with the solver
// library. The only file that names the library; the library's headers come
// first, as it requires.
#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollector.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include "backend.hpp"

#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/query.hpp"

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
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

// One object layer and one broad phase layer: every body is static and
// every query filters bodies by their key (backend.hpp, contract 5).
constexpr JPH::ObjectLayer kLayer = 0;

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

JPH::Vec3 to_solver(const math::Vector3f& vector) {
  return JPH::Vec3(vector.x, vector.y, vector.z);
}

// The scene's body filter: the visitor decides by the key a body carries.
class KeyFilter final : public JPH::BodyFilter {
public:
  explicit KeyFilter(const Visitor& visitor) : visitor_(&visitor) {}
  [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& body) const override {
    return visitor_->accept(body.GetUserData());
  }

private:
  const Visitor* visitor_;
};

math::Vector3f from_solver(JPH::Vec3Arg vector) {
  return math::Vector3f{vector.GetX(), vector.GetY(), vector.GetZ()};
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
    JPH::BoxShape box(to_solver(shape.half_extents), 0.0F);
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

JPH::RMat44 placed(const math::Vector3f& at, const math::Quaternion4f& rotation) {
  return JPH::RMat44::sRotationTranslation(
      JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w), to_solver(at));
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

struct World::State {
  OneLayer layers{};
  JPH::ObjectVsBroadPhaseLayerFilter object_vs_broad_phase{};
  JPH::ObjectLayerPairFilter object_pairs{};
  JPH::PhysicsSystem system{};
  // The meshes built, by handle.
  std::vector<JPH::RefConst<JPH::Shape>> meshes{};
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
std::unique_ptr<World> World::create(std::uint32_t max_bodies) {
  std::unique_ptr<World> world(new World());
  State& state = *world->state_;
  state.system.Init(max_bodies, 1, 0, 0, state.layers, state.object_vs_broad_phase,
                    state.object_pairs);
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
    vertices.push_back(JPH::Float3(positions[v], positions[v + 1U], positions[v + 2U]));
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
                                     JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w),
                                     JPH::EMotionType::Static, kLayer);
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
    const JPH::RShapeCast cast(&query, JPH::Vec3::sReplicate(1.0F), placed(from, rotation),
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
        &query, JPH::Vec3::sReplicate(1.0F), placed(at, rotation), settings, to_solver(at),
        collector, {}, {}, filter);
  });
}

} // namespace bw::physics::solver
