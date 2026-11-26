#ifndef BW_PHYSICS_SCENE_HPP
#define BW_PHYSICS_SCENE_HPP

#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

// Responsibility: the one scene of bodies a world has and the queries asked
// of it (docs/architecture/physics.md, invariants 1, 2, 4 to 12, 35 and
// 36). The scene holds profiles, descriptions and static bodies, and
// answers line traces, sweeps and overlaps. A solver library sits behind
// it; none of its types is named here. The scene holds no rule about what
// a hit means.
//
// Contract.
//   1. The backend. Backend::start(allocator) registers the solver
//      library once for the process, with `allocator` as the only source
//      of the memory the library allocates, and gives the object that keeps it
//      registered; destroying it ends the registration. The allocator is
//      observed and outlives the backend. BackendAlreadyStarted, and
//      nothing registered, when a backend is alive. Every scene is
//      created from a backend and is destroyed before it.
//   2. Profiles. add_profile(profile) copies it and gives its id;
//      DuplicateProfile for a name already added, ProfilesFull at
//      capacity. find_profile(name) is its id, or kNoProfile when no
//      profile has that name. Precondition: the profile's channel is
//      below kMaxChannels.
//   3. Descriptions. add_description(source) checks the source
//      (bw/physics/description.hpp, contract 4), copies the meshes its use
//      reads and builds them in the solver, and gives the description's
//      id. A triangle the solver cannot hold (one whose area is under the
//      solver's threshold, or one two of whose corners fall together in
//      the solver's own precision) is
//      left out: DescriptionResult::faces_removed counts them, and a
//      hit's face still names a triangle by its place in the source's
//      list. A mesh left with no triangle is MeshBuildFailed.
//      DescriptionInvalid carries the check's failure; MeshBuildFailed
//      carries the mesh and the solver's text when the solver refuses a
//      mesh that passed the check; DescriptionsFull at capacity. On a
//      failure nothing is added. The source's storage is not kept.
//   4. Bodies. add_body(description) makes a static body at a location
//      and a rotation and gives its id. Ids are given in order of
//      creation, from 0. A body that names a profile takes the profile's
//      enabled mode, channel and responses; otherwise its own.
//      UnknownDescription for a description id the scene did not give;
//      UnknownProfile for a profile id that is neither kNoProfile nor one
//      the scene gave; BodiesFull at capacity. On a failure nothing is
//      added. A body whose enabled mode is None answers no query. A body
//      is met by queries from the call that added it. Precondition: the
//      rotation is a unit quaternion and the channel is below
//      kMaxChannels.
//   5. Queries. trace(from, to, ...) asks a line; sweep(shape, from, to,
//      rotation, ...) moves a shape from `from` to `to` at a fixed
//      rotation; overlap(shape, at, rotation, ...) rests a shape. Each
//      meets a body's shape when all of these hold: the body's enabled
//      mode is Queries; the shape is the mesh the query's complexity
//      reads under the description's use (description.hpp, contract 2);
//      the body is not one the options ignore; the two masks share no
//      bit; and the answer of the two sides is not Ignore
//      (bw/physics/channels.hpp). A hit is filled as bw/physics/hit.hpp
//      states. By mode:
//        Test    writes no hit; `blocking` says whether a blocking hit
//                exists; count is 0.
//        Single  writes the blocking hit of least fraction, a blocking
//                start in penetration included whatever the options say,
//                into out[0]; count is 1 and `blocking` true when there
//                is one, else 0 and false.
//                Precondition: `out` holds at least one hit.
//        Multi   writes the hits in the order of hit.hpp contract 10, as
//                many as `out` holds; count is how many were written;
//                `blocking` says whether a blocking hit is among all the
//                hits; `truncated` says there were more than `out` holds,
//                the ones written being the first in order.
//      An overlap's hits come in no promised order, with none dropped.
//      Precondition: an overlap is asked as Test or Multi.
//   6. A trace whose ends are equal meets nothing. A sweep whose ends are
//      equal reports only what its shape overlaps there, as starts in
//      penetration (hit.hpp, contract 5).
//   7. A trace or a moving sweep meets a triangle when it moves against
//      the triangle's front (description.hpp, contract 1), and from
//      behind only when its description is double-sided; that holds for
//      a triangle the sweep starts overlapping too. A shape at rest, an
//      overlap or a sweep of no length, meets a triangle from either
//      side.
//   8. Queries change nothing a later query reads: the same query of the
//      same scene gives the same result. They are asked from one thread
//      at a time. Hits are written into the caller's span; the solver's
//      walk of the scene allocates, through the backend's allocator, only
//      when it outgrows its fixed local buffer.
//   9. Failures are PhysicsError by name; no call falls back. A backend
//      and a scene are created into unique_ptrs and are neither copied
//      nor moved.
//
// Core guidelines read: I.27 and C.122 (the solver sits behind an
// implementation pointer and names none of its types here), I.11 and R.20
// (owners are unique_ptrs), R.3 (the allocator is observed), E.27, F.21.
// Performance guidelines read: MEM.6 (the library allocates through the
// allocator it is handed, never the global heap), MEM.9 (every table is
// sized at creation; a query writes into the caller's span).
namespace bw::physics {

enum class PhysicsError : std::uint8_t {
  None,
  BackendAlreadyStarted,
  ProfilesFull,
  DuplicateProfile,
  UnknownProfile,
  DescriptionsFull,
  DescriptionInvalid,
  MeshBuildFailed,
  UnknownDescription,
  BodiesFull,
};

struct PhysicsFailure {
  PhysicsError error{PhysicsError::None};
  // DescriptionInvalid: the check's failure. MeshBuildFailed: its `mesh`
  // names the mesh.
  DescriptionFailure description{};
  // DuplicateProfile: the name. MeshBuildFailed: the solver's text, whose
  // wording is not part of the contract.
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == PhysicsError::None; }
};

class Backend;
struct BackendResult {
  std::unique_ptr<Backend> backend{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};

// Contract 1: the library's allocation functions set before any other
// call; its factory and types registered once, and torn down. No engine
// tasks are handed to the library (physics.md 35): it takes a job system
// only to step, and nothing steps until the simulation slice.
class Backend {
public:
  [[nodiscard]] static BackendResult start(memory::Allocator& allocator);
  Backend(const Backend&) = delete;
  Backend& operator=(const Backend&) = delete;
  ~Backend();

private:
  Backend();
};

struct DescriptionId {
  std::uint32_t value{0xFFFFFFFFU};
  [[nodiscard]] friend constexpr bool operator==(DescriptionId, DescriptionId) noexcept = default;
};

// A body as it is made (physics.md 1): a description, a place, a channel,
// a response to every channel, a mask and an enabled mode; and the
// surface type of the faces whose mesh holds none. A profile's enabled
// mode, channel and responses are copied into the body.
//
// A body has no kind and nothing a simulated or kinematic body holds
// (physics.md 13 to 15: mass, damping, gravity, locked axes, continuous
// detection, the start state): every body here is static, and nothing
// simulates until the step exists. There are no per-shape enabled modes or
// responses (physics.md 3): a stage piece's meshes have no switches of
// their own. A body is not removed or moved: no caller does either before
// simulation.
struct BodyDescription {
  DescriptionId description{};
  math::Vector3f location{math::zero_init};
  math::Quaternion4f rotation{math::identity_init};
  // kNoProfile, or the profile the next three fields are taken from.
  ProfileId profile{};
  Enabled enabled{Enabled::Queries};
  Channel channel{kChannelWorldStatic};
  Responses responses{};
  Mask mask{};
  SurfaceType surface{};
};

struct ProfileResult {
  ProfileId id{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};
struct DescriptionResult {
  DescriptionId id{};
  // Contract 3: triangles the solver left out of the description's meshes.
  std::uint32_t faces_removed{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};
struct BodyResult {
  BodyId id{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};

struct SceneDescription {
  std::uint32_t max_profiles{16};
  std::uint32_t max_descriptions{64};
  std::uint32_t max_bodies{256};
};

// What a query gives back beside the hits it wrote (contract 5).
struct QueryResult {
  std::uint32_t count{};
  bool blocking{};
  bool truncated{};
};

class Scene {
public:
  // Contract 1: `backend` is observed and outlives the scene.
  [[nodiscard]] static std::unique_ptr<Scene> create(Backend& backend,
                                                     const SceneDescription& description);
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;
  ~Scene();

  [[nodiscard]] ProfileResult add_profile(const Profile& profile);
  [[nodiscard]] ProfileId find_profile(std::string_view name) const noexcept;
  // Contract 3: only the geometry the use reads is made; triangles
  // discarded at the build are counted.
  [[nodiscard]] DescriptionResult add_description(const DescriptionSource& source);
  [[nodiscard]] BodyResult add_body(const BodyDescription& description);

  // Contract 5. Precondition, each query: the ends are finite; an ask by
  // profile names a profile of this scene; a shape meets query.hpp
  // contract 1; a rotation is a unit quaternion.
  QueryResult trace(const math::Vector3f& from, const math::Vector3f& to, const Ask& ask,
                    const QueryOptions& options, QueryMode mode, std::span<Hit> out) const;
  // No side test for a sweep of no length, and none for an overlap.
  QueryResult sweep(const QueryShape& shape, const math::Vector3f& from, const math::Vector3f& to,
                    const math::Quaternion4f& rotation, const Ask& ask, const QueryOptions& options,
                    QueryMode mode, std::span<Hit> out) const;
  // One result a body, a blocking one replacing an overlap. There is no
  // test that answers yes to an overlap that does not block: no caller asks
  // it.
  QueryResult overlap(const QueryShape& shape, const math::Vector3f& at,
                      const math::Quaternion4f& rotation, const Ask& ask,
                      const QueryOptions& options, QueryMode mode, std::span<Hit> out) const;

private:
  Scene();
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bw::physics
#endif
