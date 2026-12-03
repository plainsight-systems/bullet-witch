// The scene of bodies and the queries asked of it (bw/physics/scene.hpp),
// over the solver behind it (backend.hpp).
#include "bw/physics/scene.hpp"

#include "backend.hpp"

#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/secondary_asset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bw::physics {
namespace {

// A body's two shapes: its simple collision and its complex mesh (hit.hpp,
// contract 8).
constexpr std::uint32_t kSimpleShape = 0;
constexpr std::uint32_t kComplexShape = 1;
constexpr std::uint32_t kShapesPerBody = 2;

struct StoredMesh {
  std::vector<float> positions{};
  std::vector<std::uint32_t> indices{};
  std::vector<SurfaceType> surfaces{};
  std::uint32_t solver_mesh{};
  // The source held the mesh; and it was built, being a mesh the use reads.
  bool held{};
  bool present{};
};

struct StoredDescription {
  std::array<StoredMesh, kShapesPerBody> meshes{};
  CollisionUse use{CollisionUse::SimpleAndComplex};
  bool double_sided{};
};

struct StoredProfile {
  std::string name{};
  Profile profile{};
};

struct StoredBody {
  std::uint32_t description{};
  math::Vector3f location{math::zero_init};
  math::Quaternion4f rotation{math::identity_init};
  Enabled enabled{Enabled::Queries};
  Channel channel{kChannelWorldStatic};
  Responses responses{};
  Mask mask{};
  SurfaceType surface{};
};

PhysicsFailure failed(PhysicsError error) {
  PhysicsFailure failure{};
  failure.error = error;
  return failure;
}

// The mesh a query of `complexity` reads under `use` (description.hpp,
// contract 2). A shape answers a query only when it is the simple or
// complex shape the query reads.
// SimpleAsComplex with no simple mesh, and ComplexAsSimple with no complex
// mesh, read the mesh the description holds for both.
std::uint32_t mesh_read(Complexity complexity, CollisionUse use, bool has_simple,
                        bool has_complex) noexcept {
  switch (use) {
  case CollisionUse::SimpleAndComplex:
    return complexity == Complexity::Simple ? kSimpleShape : kComplexShape;
  case CollisionUse::SimpleAsComplex:
    return has_simple ? kSimpleShape : kComplexShape;
  case CollisionUse::ComplexAsSimple:
    return has_complex ? kComplexShape : kSimpleShape;
  }
  return kSimpleShape;
}

// A query's ask with a profile resolved to its channel and responses
// (query.hpp, contract 2).
struct ResolvedAsk {
  bool by_set{};
  Channel channel{};
  Responses responses{};
  ChannelSet set{};
};

// A stored triangle's corner in the body's axes.
math::Vector3f corner(const StoredMesh& mesh, std::uint32_t face, std::size_t k) noexcept {
  const std::size_t vertex = mesh.indices[static_cast<std::size_t>(face) * 3U + k];
  return math::Vector3f{mesh.positions[vertex * 3U], mesh.positions[vertex * 3U + 1U],
                        mesh.positions[vertex * 3U + 2U]};
}

// The unit normal of a stored triangle in the body's axes, front side
// (description.hpp, contract 1).
math::Vector3f face_normal(const StoredMesh& mesh, std::uint32_t face) noexcept {
  const math::Vector3f a = corner(mesh, face, 0);
  return (corner(mesh, face, 1) - a).cross(corner(mesh, face, 2) - a).safe_normal(0.0F);
}

// What a query is: a line, a moving shape, or a shape at rest.
enum class QueryKind : std::uint8_t { Trace, Sweep, Overlap };

} // namespace

// A secondary rig the scene gave (contract 10): its solver handle, its
// counts and the solver bodies it takes.
struct StoredRig {
  bool live{};
  std::uint32_t solver{};
  std::uint32_t bodies{};
  std::uint32_t colliders{};
};

struct Scene::State {
  SceneDescription limits{};
  std::vector<StoredRig> rigs{};
  std::uint32_t rig_bodies{};
  Backend* backend{};
  std::unique_ptr<solver::World> world{};
  std::vector<StoredProfile> profiles{};
  std::vector<StoredDescription> descriptions{};
  std::vector<StoredBody> bodies{};
  // A query's hits before they are ordered: at most one a body shape
  // (hit.hpp, contract 1), so sized at creation for every body shape.
  std::vector<Hit> gathered{};

  [[nodiscard]] ResolvedAsk resolve(const Ask& ask) const noexcept {
    ResolvedAsk resolved{};
    switch (ask.kind) {
    case AskKind::Channel:
      resolved.channel = ask.channel;
      resolved.responses = ask.responses;
      break;
    case AskKind::Set:
      resolved.by_set = true;
      resolved.set = ask.set;
      break;
    case AskKind::Profile: {
      const Profile& profile = profiles[ask.profile.value].profile;
      resolved.channel = profile.channel;
      resolved.responses = profile.responses;
      break;
    }
    }
    return resolved;
  }
};

namespace {

// One query over the solver (scene.hpp, contracts 5 to 7): a trace, a sweep
// or an overlap; a sweep of no length is asked of the solver as a shape at
// rest and kept as starts in penetration (contract 6). The solver reports
// each triangle met, from either side, on a body the scene admits; this
// keeps one hit a body shape, on the side the description allows, and the
// limit under which more is wanted. The checks a shape passes: its query
// switch, simple or complex, the ignored bodies, the mask, the two sides'
// answer. A hit's fields come from the shape and the face: its face index,
// its surface, the face's normal; an initial overlap at time 0 with its
// depth and direction, the normal up and the depth 0 when it has none. An
// overlap gives one result a body.
class QueryVisitor final : public solver::Visitor {
public:
  struct Tables {
    std::span<const StoredBody> bodies{};
    std::span<const StoredDescription> descriptions{};
  };
  struct Query {
    QueryKind kind{QueryKind::Trace};
    math::Vector3f from{math::zero_init};
    math::Vector3f to{math::zero_init};
    // A sweep asked of the solver at rest (contract 6).
    bool at_rest{};
  };

  QueryVisitor(Tables tables, const Query& query, const ResolvedAsk& ask,
               const QueryOptions& options, QueryMode mode, std::span<Hit> gathered) noexcept
      : tables_(tables), query_(query), direction_(query.to - query.from),
        length_(direction_.length()),
        unit_direction_(length_ > 0.0F ? direction_ / length_ : math::Vector3f{math::zero_init}),
        ask_(ask), options_(&options), mode_(mode), gathered_(gathered) {}

  [[nodiscard]] bool accept(std::uint64_t key) const override {
    const auto body_index = static_cast<std::uint32_t>(key / kShapesPerBody);
    const auto shape = static_cast<std::uint32_t>(key % kShapesPerBody);
    const StoredBody& body = tables_.bodies[body_index];
    if (body.enabled != Enabled::Queries) {
      return false;
    }
    const StoredDescription& description = tables_.descriptions[body.description];
    if (shape != mesh_read(options_->complexity, description.use,
                           description.meshes[kSimpleShape].held,
                           description.meshes[kComplexShape].held)) {
      return false;
    }
    const BodyId id{body_index};
    if (std::find(options_->ignored.begin(), options_->ignored.end(), id) !=
        options_->ignored.end()) {
      return false;
    }
    if (masks_exclude(options_->mask, body.mask)) {
      return false;
    }
    return answer(body) != Response::Ignore;
  }

  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  void begin_body(std::uint64_t key, float limit) override {
    body_index_ = static_cast<std::uint32_t>(key / kShapesPerBody);
    shape_ = static_cast<std::uint32_t>(key % kShapesPerBody);
    const StoredBody& body = tables_.bodies[body_index_];
    const StoredDescription& description = tables_.descriptions[body.description];
    mesh_ = &description.meshes[shape_];
    double_sided_ = description.double_sided;
    blocking_ = answer(body) == Response::Block;
    limit_before_ = limit;
    found_ = false;
    started_overlapping_ = false;
  }

  // scene.hpp, contract 7: a trace or a moving sweep meets a face from
  // behind, when it moves along the face's front normal, only on a
  // double-sided description, its normal then turned toward the query; a
  // shape at rest meets a face from either side.
  // hit.hpp, contract 1: within the body the face of least distance is
  // kept; for a sweep, among faces within kCoLocatedDistance of that
  // distance the one whose normal most opposes the sweep's direction; for a
  // start in penetration the deepest. A start in penetration comes before
  // any later face. The side rule holds for a moving query only, not for an
  // overlap or a sweep of no length.
  //
  // A result is not checked for a position or normal that is not finite:
  // every coordinate of a description is finite (description.hpp,
  // contract 4) and so is every query's (scene.hpp, the queries'
  // preconditions), so the solver has none to give.
  [[nodiscard]] float hit(const solver::SolverHit& met, float limit) override {
    const StoredBody& body = tables_.bodies[body_index_];
    math::Vector3f face = body.rotation.rotate(face_normal(*mesh_, met.face));
    const bool moving = query_.kind != QueryKind::Overlap && !query_.at_rest;
    if (moving && direction_.dot(face) > 0.0F) {
      if (!double_sided_) {
        return limit;
      }
      face = -face;
    }
    const bool penetrating = query_.kind != QueryKind::Trace && met.overlapping;
    if (query_.kind == QueryKind::Sweep && penetrating) {
      started_overlapping_ = true;
      // hit.hpp, contract 5: the whole shape gives no hit (end_body).
      if (dropping_overlaps()) {
        return solver::kStop;
      }
    }
    const float depth = penetrating ? met.depth : 0.0F;
    const float distance = met.fraction * length_;
    const float opposing = face.dot(unit_direction_);
    if (found_) {
      if (best_.start_penetrating || penetrating) {
        if (!penetrating || (best_.start_penetrating && depth <= best_.penetration_depth)) {
          return limit;
        }
      } else if (query_.kind != QueryKind::Sweep) {
        if (distance >= best_.distance) {
          return limit;
        }
      } else if (distance > best_.distance + kCoLocatedDistance ||
                 (distance >= best_.distance - kCoLocatedDistance && opposing >= best_opposing_)) {
        return limit;
      }
    }
    found_ = true;
    best_opposing_ = opposing;
    best_ = Hit{};
    best_.body = BodyId{body_index_};
    best_.shape = shape_;
    best_.blocking = blocking_;
    if (query_.kind == QueryKind::Overlap) {
      // hit.hpp, contract 9: any face of the shape is the body's one hit.
      best_.fraction = 0.0F;
      best_.start_penetrating = true;
      return solver::kStop;
    }
    best_.fraction = met.fraction;
    best_.distance = distance;
    best_.location = query_.from + direction_ * met.fraction;
    best_.face = options_->return_face ? met.face : kNoFace;
    if (options_->return_surface) {
      best_.surface = mesh_->surfaces.empty() ? body.surface : mesh_->surfaces[met.face];
    }
    if (query_.kind == QueryKind::Trace) {
      // Contract 3. Only a nearer face can replace this one.
      best_.point = best_.location;
      best_.normal = face;
      best_.surface_normal = face;
      return met.fraction;
    }
    best_.point = met.point;
    if (penetrating) {
      // Contract 5: where the solver gives no direction, depth 0, and the
      // normal up for a start that blocks; for one that does not, the
      // reverse of the sweep's direction, or up for a sweep of no length.
      best_.start_penetrating = true;
      const bool given = met.normal.length_squared() > 0.0F;
      const math::Vector3f up{0.0F, 0.0F, 1.0F};
      const math::Vector3f fallback = blocking_ || length_ <= 0.0F ? up : -unit_direction_;
      best_.normal = given ? met.normal : fallback;
      best_.penetration_depth = given ? depth : 0.0F;
      best_.surface_normal = best_.normal;
      return -depth;
    }
    // Contract 4.
    best_.normal = met.normal.length_squared() > 0.0F ? met.normal : face;
    best_.surface_normal = face;
    // A face within kCoLocatedDistance beyond this one must still reach the
    // choice. The library reports a face only when its fraction is strictly
    // under the limit, so the limit is the co-located bound, and at least
    // the next float above this fraction, which a bound that rounds back to
    // the fraction itself would shut out.
    const float co_located =
        std::max(met.fraction + kCoLocatedDistance / length_, std::nextafter(met.fraction, 2.0F));
    return std::min(limit, co_located);
  }

  // The body's hit is kept; a blocking one bounds the bodies after it when
  // only the first blocking hit is wanted (Test, Single), and nothing is
  // bounded for every hit (Multi). A shape a sweep starts overlapping gives
  // no hit at all to a Test or a Multi asked without initial overlaps.
  [[nodiscard]] float end_body(float /*limit*/) override {
    if (!found_ || (started_overlapping_ && dropping_overlaps())) {
      return limit_before_;
    }
    gathered_[count_] = best_;
    ++count_;
    if (!blocking_ || mode_ == QueryMode::Multi) {
      return limit_before_;
    }
    if (mode_ == QueryMode::Test) {
      return solver::kStop;
    }
    const float key = best_.start_penetrating ? -best_.penetration_depth : best_.fraction;
    return std::min(limit_before_, key);
  }

  [[nodiscard]] std::size_t count() const noexcept { return count_; }

private:
  // hit.hpp, contract 5: asked without initial overlaps, a Test and a Multi
  // sweep give no hit for a shape they start overlapping; a Single does.
  [[nodiscard]] bool dropping_overlaps() const noexcept {
    return query_.kind == QueryKind::Sweep && !options_->find_initial_overlaps &&
           mode_ != QueryMode::Single;
  }

  [[nodiscard]] Response answer(const StoredBody& body) const noexcept {
    return ask_.by_set
               ? answer_by_set(ask_.set, body.channel)
               : answer_by_channel(ask_.channel, ask_.responses, body.channel, body.responses);
  }

  Tables tables_;
  Query query_;
  math::Vector3f direction_;
  float length_;
  math::Vector3f unit_direction_;
  ResolvedAsk ask_;
  const QueryOptions* options_;
  QueryMode mode_;
  std::span<Hit> gathered_;
  std::size_t count_{};
  // The body being met.
  std::uint32_t body_index_{};
  std::uint32_t shape_{};
  const StoredMesh* mesh_{};
  bool double_sided_{};
  bool blocking_{};
  float limit_before_{};
  bool found_{};
  bool started_overlapping_{};
  float best_opposing_{};
  Hit best_{};
};

// The gathered hits as the mode returns them (scene.hpp, contract 5): a
// single query's blocking hit, a multi query's hits ordered and cut.
QueryResult answer_mode(std::span<Hit> gathered, QueryMode mode, std::span<Hit> out) {
  QueryResult result{};
  switch (mode) {
  case QueryMode::Test:
    result.blocking =
        std::any_of(gathered.begin(), gathered.end(), [](const Hit& hit) { return hit.blocking; });
    return result;
  case QueryMode::Single: {
    const Hit* first = nullptr;
    for (const Hit& hit : gathered) {
      if (hit.blocking &&
          (first == nullptr || hit.fraction < first->fraction ||
           (hit.fraction == first->fraction && hit.penetration_depth > first->penetration_depth))) {
        first = &hit;
      }
    }
    if (first != nullptr) {
      out[0] = *first;
      result.count = 1;
      result.blocking = true;
    }
    return result;
  }
  case QueryMode::Multi: {
    const std::size_t kept = order_hits(gathered);
    const std::size_t written = std::min(kept, out.size());
    std::copy_n(gathered.begin(), written, out.begin());
    result.count = static_cast<std::uint32_t>(written);
    result.truncated = kept > out.size();
    result.blocking =
        std::any_of(gathered.begin(), gathered.begin() + static_cast<std::ptrdiff_t>(kept),
                    [](const Hit& hit) { return hit.blocking; });
    return result;
  }
  }
  return result;
}

// An overlap's hits (contract 5): no order, none dropped.
QueryResult answer_overlap(std::span<Hit> gathered, QueryMode mode, std::span<Hit> out) {
  QueryResult result{};
  result.blocking =
      std::any_of(gathered.begin(), gathered.end(), [](const Hit& hit) { return hit.blocking; });
  if (mode == QueryMode::Multi) {
    const std::size_t written = std::min(gathered.size(), out.size());
    std::copy_n(gathered.begin(), written, out.begin());
    result.count = static_cast<std::uint32_t>(written);
    result.truncated = gathered.size() > out.size();
  }
  return result;
}

} // namespace

BackendResult Backend::start(memory::Allocator& allocator) {
  BackendResult result{};
  if (!solver::start(allocator)) {
    result.failure = failed(PhysicsError::BackendAlreadyStarted);
    return result;
  }
  result.backend.reset(new Backend());
  return result;
}

Backend::Backend() = default;

Backend::~Backend() { solver::stop(); }

Scene::Scene() : state_(std::make_unique<State>()) {}

Scene::~Scene() = default;

std::unique_ptr<Scene> Scene::create(Backend& backend, const SceneDescription& description) {
  std::unique_ptr<Scene> scene(new Scene());
  State& state = *scene->state_;
  state.limits = description;
  state.backend = &backend;
  state.world = solver::World::create(description.max_bodies * kShapesPerBody,
                                      description.max_secondary_bodies);
  state.profiles.reserve(description.max_profiles);
  state.descriptions.reserve(description.max_descriptions);
  state.bodies.reserve(description.max_bodies);
  state.gathered.resize(static_cast<std::size_t>(description.max_bodies) * kShapesPerBody);
  return scene;
}

// A profile by its name.
ProfileResult Scene::add_profile(const Profile& profile) {
  State& state = *state_;
  ProfileResult result{};
  if (find_profile(profile.name) != kNoProfile) {
    result.failure = failed(PhysicsError::DuplicateProfile);
    result.failure.detail = std::string(profile.name);
    return result;
  }
  if (state.profiles.size() >= state.limits.max_profiles) {
    result.failure = failed(PhysicsError::ProfilesFull);
    return result;
  }
  StoredProfile stored{std::string(profile.name), profile};
  state.profiles.push_back(std::move(stored));
  // The kept profile views its own copy of the name.
  state.profiles.back().profile.name = state.profiles.back().name;
  result.id = ProfileId{static_cast<std::uint32_t>(state.profiles.size() - 1U)};
  return result;
}

ProfileId Scene::find_profile(std::string_view name) const noexcept {
  const State& state = *state_;
  for (std::size_t index = 0; index < state.profiles.size(); ++index) {
    if (state.profiles[index].name == name) {
      return ProfileId{static_cast<std::uint32_t>(index)};
    }
  }
  return kNoProfile;
}

// Each mesh of a description made into its shape.
DescriptionResult Scene::add_description(const DescriptionSource& source) {
  State& state = *state_;
  DescriptionResult result{};
  if (state.descriptions.size() >= state.limits.max_descriptions) {
    result.failure = failed(PhysicsError::DescriptionsFull);
    return result;
  }
  const DescriptionFailure checked = check_description(source);
  if (!checked.ok()) {
    result.failure = failed(PhysicsError::DescriptionInvalid);
    result.failure.description = checked;
    return result;
  }
  StoredDescription stored{};
  stored.use = source.use;
  stored.double_sided = source.double_sided;
  const std::array<const TriangleMeshSource*, kShapesPerBody> meshes{&source.simple,
                                                                     &source.complex};
  stored.meshes[kSimpleShape].held = !source.simple.empty();
  stored.meshes[kComplexShape].held = !source.complex.empty();
  // Only the meshes the use reads are copied and built (contract 3).
  const std::array<bool, kShapesPerBody> read{
      mesh_read(Complexity::Simple, source.use, stored.meshes[kSimpleShape].held,
                stored.meshes[kComplexShape].held) == kSimpleShape ||
          mesh_read(Complexity::Complex, source.use, stored.meshes[kSimpleShape].held,
                    stored.meshes[kComplexShape].held) == kSimpleShape,
      mesh_read(Complexity::Simple, source.use, stored.meshes[kSimpleShape].held,
                stored.meshes[kComplexShape].held) == kComplexShape ||
          mesh_read(Complexity::Complex, source.use, stored.meshes[kSimpleShape].held,
                    stored.meshes[kComplexShape].held) == kComplexShape};
  for (std::uint32_t which = 0; which < kShapesPerBody; ++which) {
    const TriangleMeshSource& mesh = *meshes[which];
    if (mesh.empty() || !read[which]) {
      continue;
    }
    const solver::MeshResult built = state.world->build_mesh(mesh.positions, mesh.indices);
    if (!built.ok()) {
      // Nothing is added: a mesh built before this one goes.
      for (std::uint32_t earlier = 0; earlier < which; ++earlier) {
        if (stored.meshes[earlier].present) {
          state.world->release_mesh(stored.meshes[earlier].solver_mesh);
        }
      }
      result.failure = failed(PhysicsError::MeshBuildFailed);
      result.failure.description.mesh = which;
      result.failure.detail = built.error;
      return result;
    }
    StoredMesh& kept = stored.meshes[which];
    kept.positions.assign(mesh.positions.begin(), mesh.positions.end());
    kept.indices.assign(mesh.indices.begin(), mesh.indices.end());
    kept.surfaces.assign(mesh.surfaces.begin(), mesh.surfaces.end());
    kept.solver_mesh = built.mesh;
    kept.present = true;
    result.faces_removed += built.faces_removed;
  }
  state.descriptions.push_back(std::move(stored));
  result.id = DescriptionId{static_cast<std::uint32_t>(state.descriptions.size() - 1U)};
  return result;
}

// A profile's enabled mode, channel and responses copied into the body.
BodyResult Scene::add_body(const BodyDescription& description) {
  State& state = *state_;
  BodyResult result{};
  if (description.description.value >= state.descriptions.size()) {
    result.failure = failed(PhysicsError::UnknownDescription);
    return result;
  }
  if (description.profile != kNoProfile && description.profile.value >= state.profiles.size()) {
    result.failure = failed(PhysicsError::UnknownProfile);
    return result;
  }
  if (state.bodies.size() >= state.limits.max_bodies) {
    result.failure = failed(PhysicsError::BodiesFull);
    return result;
  }
  StoredBody body{};
  body.description = description.description.value;
  body.location = description.location;
  body.rotation = description.rotation;
  body.enabled = description.enabled;
  body.channel = description.channel;
  body.responses = description.responses;
  if (description.profile != kNoProfile) {
    const Profile& profile = state.profiles[description.profile.value].profile;
    body.enabled = profile.enabled;
    body.channel = profile.channel;
    body.responses = profile.responses;
  }
  body.mask = description.mask;
  body.surface = description.surface;
  const auto index = static_cast<std::uint32_t>(state.bodies.size());
  const StoredDescription& stored = state.descriptions[body.description];
  // The solver holds kShapesPerBody bodies for each body of the scene
  // (create); should it refuse one all the same, the one added before it
  // goes, so nothing is added (contract 4).
  std::array<std::optional<std::uint32_t>, kShapesPerBody> added{};
  for (std::uint32_t which = 0; which < kShapesPerBody; ++which) {
    if (!stored.meshes[which].present) {
      continue;
    }
    const std::uint64_t key = std::uint64_t{index} * kShapesPerBody + which;
    added[which] = state.world->add_body(stored.meshes[which].solver_mesh, description.location,
                                         description.rotation, key);
    if (!added[which].has_value()) {
      for (const std::optional<std::uint32_t>& earlier : added) {
        if (earlier.has_value()) {
          state.world->remove_body(*earlier);
        }
      }
      result.failure = failed(PhysicsError::BodiesFull);
      return result;
    }
  }
  state.bodies.push_back(body);
  result.id = BodyId{index};
  return result;
}

QueryResult Scene::trace(const math::Vector3f& from, const math::Vector3f& to, const Ask& ask,
                         const QueryOptions& options, QueryMode mode, std::span<Hit> out) const {
  // Contract 6.
  if (from == to) {
    return QueryResult{};
  }
  State& state = *state_;
  QueryVisitor visitor(QueryVisitor::Tables{state.bodies, state.descriptions},
                       QueryVisitor::Query{QueryKind::Trace, from, to, false}, state.resolve(ask),
                       options, mode, state.gathered);
  state.world->cast_ray(from, to, visitor);
  return answer_mode(std::span(state.gathered).first(visitor.count()), mode, out);
}

// Contract 6: a sweep of no length is the shape at rest, its hits starts in
// penetration, and nothing when the options do not find initial overlaps.
QueryResult Scene::sweep(const QueryShape& shape, const math::Vector3f& from,
                         const math::Vector3f& to, const math::Quaternion4f& rotation,
                         const Ask& ask, const QueryOptions& options, QueryMode mode,
                         std::span<Hit> out) const {
  const bool at_rest = from == to;
  // hit.hpp, contract 5: everything such a sweep meets it starts in; only
  // a Single reports it without initial overlaps.
  if (at_rest && !options.find_initial_overlaps && mode != QueryMode::Single) {
    return QueryResult{};
  }
  State& state = *state_;
  QueryVisitor visitor(QueryVisitor::Tables{state.bodies, state.descriptions},
                       QueryVisitor::Query{QueryKind::Sweep, from, to, at_rest}, state.resolve(ask),
                       options, mode, state.gathered);
  if (at_rest) {
    state.world->collide_shape(shape, from, rotation, visitor);
  } else {
    state.world->cast_shape(shape, from, to, rotation, visitor);
  }
  return answer_mode(std::span(state.gathered).first(visitor.count()), mode, out);
}

QueryResult Scene::overlap(const QueryShape& shape, const math::Vector3f& at,
                           const math::Quaternion4f& rotation, const Ask& ask,
                           const QueryOptions& options, QueryMode mode, std::span<Hit> out) const {
  State& state = *state_;
  QueryVisitor visitor(QueryVisitor::Tables{state.bodies, state.descriptions},
                       QueryVisitor::Query{QueryKind::Overlap, at, at, true}, state.resolve(ask),
                       options, mode, state.gathered);
  state.world->collide_shape(shape, at, rotation, visitor);
  return answer_overlap(std::span(state.gathered).first(visitor.count()), mode, out);
}

namespace {

bool finite_place(const SecondaryPlace& place) noexcept {
  const math::Quaternion4f& q = place.rotation;
  const float length = std::sqrt((q.x * q.x) + (q.y * q.y) + (q.z * q.z) + (q.w * q.w));
  return std::isfinite(place.position.x) && std::isfinite(place.position.y) &&
         std::isfinite(place.position.z) && std::isfinite(length) &&
         std::abs(length - 1.0F) <= kSecondaryUnitTolerance;
}

bool finite_places(std::span<const SecondaryPlace> places) noexcept {
  return std::all_of(places.begin(), places.end(), finite_place);
}

} // namespace

// Contract 10.
SecondaryRigResult Scene::add_secondary_rig(const SecondaryAssetView& asset,
                                            std::span<const SecondaryPlace> bodies,
                                            std::span<const SecondaryPlace> colliders,
                                            float floor) {
  State& state = *state_;
  SecondaryRigResult result{};
  const std::uint32_t takes = asset.body_count() + asset.collider_count() + 1U;
  bool stiffness = true;
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    const SecondaryBodyRecord b = asset.body(k);
    stiffness = stiffness && b.rest_stiffness[0] == b.rest_stiffness[1];
  }
  if (bodies.size() != asset.body_count() || colliders.size() != asset.collider_count() ||
      !finite_places(bodies) || !finite_places(colliders) || !std::isfinite(floor) || !stiffness) {
    result.failure.error = PhysicsError::SecondaryRigInvalid;
    return result;
  }
  if (state.rig_bodies + takes > state.limits.max_secondary_bodies) {
    result.failure.error = PhysicsError::SecondaryRigsFull;
    return result;
  }
  const std::optional<std::uint32_t> made = state.world->add_rig(asset, bodies, colliders, floor);
  if (!made) {
    result.failure.error = PhysicsError::SecondaryRigInvalid;
    return result;
  }
  state.rig_bodies += takes;
  result.id = SecondaryRigId{static_cast<std::uint32_t>(state.rigs.size())};
  state.rigs.push_back({true, *made, asset.body_count(), asset.collider_count()});
  return result;
}

PhysicsError Scene::drive_secondary_rig(SecondaryRigId id, const SecondaryDrive& drive,
                                        float seconds) {
  State& state = *state_;
  if (id.value >= state.rigs.size() || !state.rigs[id.value].live) {
    return PhysicsError::UnknownSecondaryRig;
  }
  const StoredRig& rig = state.rigs[id.value];
  const bool accelerations =
      drive.accelerations.size() == rig.bodies &&
      std::all_of(drive.accelerations.begin(), drive.accelerations.end(),
                  [](const math::Vector3f& a) {
                    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
                  });
  const bool targets =
      (drive.targets.empty() || drive.targets.size() == rig.bodies) &&
      std::all_of(drive.targets.begin(), drive.targets.end(), [](const math::Quaternion4f& q) {
        return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) &&
               std::isfinite(q.w) &&
               std::abs(((q.x * q.x) + (q.y * q.y) + (q.z * q.z) + (q.w * q.w)) - 1.0F) <=
                   kSecondaryUnitTolerance;
      });
  const std::array<SecondaryPlace, 2> space{drive.space_from, drive.space_to};
  if (drive.bodies.size() != rig.bodies || drive.colliders.size() != rig.colliders ||
      !accelerations || !targets || !finite_places(drive.bodies) ||
      !finite_places(drive.colliders) || !finite_places(space) || !std::isfinite(drive.floor) ||
      !std::isfinite(seconds) || seconds <= 0.0F) {
    return PhysicsError::SecondaryRigInvalid;
  }
  state.world->carry_rig(rig.solver, drive.space_from, drive.space_to);
  state.world->drive_rig(rig.solver, drive.bodies, drive.targets, drive.colliders,
                         drive.accelerations, drive.floor, seconds);
  return PhysicsError::None;
}

PhysicsError Scene::step(float seconds) {
  if (!std::isfinite(seconds) || seconds <= 0.0F) {
    return PhysicsError::SecondaryRigInvalid;
  }
  return state_->world->step(seconds) ? PhysicsError::None
                                      : PhysicsError::SecondaryProjectionFailed;
}

PhysicsError Scene::read_secondary_rig(SecondaryRigId id, std::span<SecondaryBodyState> out) const {
  const State& state = *state_;
  if (id.value >= state.rigs.size() || !state.rigs[id.value].live) {
    return PhysicsError::UnknownSecondaryRig;
  }
  if (out.size() != state.rigs[id.value].bodies) {
    return PhysicsError::SecondaryRigInvalid;
  }
  state.world->read_rig(state.rigs[id.value].solver, out);
  return PhysicsError::None;
}

PhysicsError Scene::reset_secondary_rig(SecondaryRigId id, const SecondaryDrive& drive) {
  State& state = *state_;
  if (id.value >= state.rigs.size() || !state.rigs[id.value].live) {
    return PhysicsError::UnknownSecondaryRig;
  }
  const StoredRig& rig = state.rigs[id.value];
  if (drive.bodies.size() != rig.bodies || drive.colliders.size() != rig.colliders ||
      !finite_places(drive.bodies) || !finite_places(drive.colliders) ||
      !std::isfinite(drive.floor)) {
    return PhysicsError::SecondaryRigInvalid;
  }
  state.world->reset_rig(rig.solver, drive.bodies, drive.colliders, drive.floor);
  return PhysicsError::None;
}

// Contract 12: checked before anything changes; the backend takes the
// options at the rig's next step (backend.hpp, contract 8).
PhysicsError Scene::set_secondary_rig_options(SecondaryRigId id,
                                              const SecondaryRigOptions& options) {
  State& state = *state_;
  if (id.value >= state.rigs.size() || !state.rigs[id.value].live) {
    return PhysicsError::UnknownSecondaryRig;
  }
  if (!std::isfinite(options.gravity_scale) || options.gravity_scale < 0.0F) {
    return PhysicsError::SecondaryRigInvalid;
  }
  state.world->set_rig_options(state.rigs[id.value].solver, options.simulation_enabled,
                               options.gravity_scale);
  return PhysicsError::None;
}

#if BW_CAPTURE_TRACE
PhysicsError Scene::read_secondary_carry(SecondaryRigId id, SecondaryCarryTrace& out) const {
  const State& state = *state_;
  if (id.value >= state.rigs.size() || !state.rigs[id.value].live) {
    return PhysicsError::UnknownSecondaryRig;
  }
  state.world->read_carry(state.rigs[id.value].solver, out);
  return PhysicsError::None;
}
#endif

PhysicsError Scene::remove_secondary_rig(SecondaryRigId id) {
  State& state = *state_;
  if (id.value >= state.rigs.size() || !state.rigs[id.value].live) {
    return PhysicsError::UnknownSecondaryRig;
  }
  StoredRig& rig = state.rigs[id.value];
  state.world->remove_rig(rig.solver);
  state.rig_bodies -= rig.bodies + rig.colliders + 1U;
  rig.live = false;
  return PhysicsError::None;
}

} // namespace bw::physics
