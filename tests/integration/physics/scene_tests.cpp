// Integration test: the scene's bodies and line traces through the solver
// library behind it, on meshes made here (bw/physics/scene.hpp, hit.hpp).
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

using bw::math::Vector3f;
using bw::physics::PhysicsError;
using bw::testing::require;

std::unique_ptr<bw::physics::Backend> started() {
  bw::physics::BackendResult result = bw::physics::Backend::start(bw::memory::general_allocator());
  require(result.ok(), "the backend starts");
  return std::move(result.backend);
}

// `count` up-facing triangles in a row along x, triangle k with its corner
// at (2k, height, 0): (v1 - v0) x (v2 - v0) along +y.
struct Strip {
  std::vector<float> positions{};
  std::vector<std::uint32_t> indices{};
  std::vector<bw::physics::SurfaceType> surfaces{};
};
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Strip strip(std::uint32_t count, float height, std::uint8_t first_surface) {
  Strip mesh{};
  for (std::uint32_t k = 0; k < count; ++k) {
    const float x = 2.0F * static_cast<float>(k);
    mesh.positions.insert(mesh.positions.end(),
                          {x, height, 0.0F, x, height, 1.0F, x + 1.0F, height, 0.0F});
    mesh.indices.insert(mesh.indices.end(), {3 * k, 3 * k + 1, 3 * k + 2});
    mesh.surfaces.push_back(bw::physics::SurfaceType{static_cast<std::uint8_t>(first_surface + k)});
  }
  return mesh;
}

bw::physics::TriangleMeshSource source_of(const Strip& mesh, bool with_surfaces) {
  return {mesh.positions, mesh.indices,
          with_surfaces ? std::span<const bw::physics::SurfaceType>(mesh.surfaces)
                        : std::span<const bw::physics::SurfaceType>{}};
}

void near(float observed, float expected, std::size_t row, const char* what) {
  require(std::abs(observed - expected) <= 1.0e-4F, row,
          std::string(what) + " " + std::to_string(observed) + " want " + std::to_string(expected));
}

void near(const Vector3f& observed, const Vector3f& expected, std::size_t row, const char* what) {
  near(observed.x, expected.x, row, what);
  near(observed.y, expected.y, row, what);
  near(observed.z, expected.z, row, what);
}

// An up-facing square of cells x cells quads, two triangles each, at
// `height`, from -half to half in x and z.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Strip square(float height, float half, std::uint32_t cells) {
  Strip mesh{};
  const float step = 2.0F * half / static_cast<float>(cells);
  for (std::uint32_t i = 0; i <= cells; ++i) {
    for (std::uint32_t k = 0; k <= cells; ++k) {
      mesh.positions.insert(mesh.positions.end(), {-half + step * static_cast<float>(i), height,
                                                   -half + step * static_cast<float>(k)});
    }
  }
  for (std::uint32_t i = 0; i < cells; ++i) {
    for (std::uint32_t k = 0; k < cells; ++k) {
      const std::uint32_t a = i * (cells + 1) + k;
      const std::uint32_t c = a + cells + 1;
      mesh.indices.insert(mesh.indices.end(), {a, a + 1, c, c, a + 1, c + 1});
    }
  }
  return mesh;
}

const bw::math::Quaternion4f kNoRotation{bw::math::identity_init};

// A scene of a backend the scenario started.
struct World {
  explicit World(bw::physics::Backend& backend)
      : scene(bw::physics::Scene::create(backend, bw::physics::SceneDescription{})) {}
  std::unique_ptr<bw::physics::Scene> scene;

  // A body of `mesh` as its simple collision, placed at `location`, with
  // `body`'s other fields.
  bw::physics::BodyId add(const Strip& mesh, bw::physics::BodyDescription body = {},
                          bool double_sided = false) {
    const bw::physics::DescriptionResult description = scene->add_description(
        {source_of(mesh, false), {}, bw::physics::CollisionUse::SimpleAndComplex, double_sided});
    require(description.ok(), "a description of the test's mesh");
    body.description = description.id;
    const bw::physics::BodyResult added = scene->add_body(body);
    require(added.ok(), "a body of the test's mesh");
    return added.id;
  }
};

bw::physics::BodyDescription at(const Vector3f& location) {
  bw::physics::BodyDescription body{};
  body.location = location;
  return body;
}

// The bodies of hits, as a set.
std::vector<std::uint32_t> bodies_of(std::span<const bw::physics::Hit> hits) {
  std::vector<std::uint32_t> bodies;
  bodies.reserve(hits.size());
  for (const bw::physics::Hit& hit : hits) {
    bodies.push_back(hit.body.value);
  }
  std::sort(bodies.begin(), bodies.end());
  return bodies;
}

const bw::physics::Ask kCharacter = bw::physics::by_channel(bw::physics::kChannelCharacter);

// (hit.hpp, contracts 2, 3, 7 and 8): a trace's fraction, distance and
// location; point equal to location; both normals the face's on the side
// the trace came from; the face as its position in the mesh's own list
// whatever order the solver keeps; the surface from the face's table, or
// the body's where the mesh has none; the body and the shape read.
void trace_hit_fields() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const std::unique_ptr<bw::physics::Scene> scene =
      bw::physics::Scene::create(*backend, bw::physics::SceneDescription{});
  constexpr std::uint32_t kFaces = 12;
  const Strip complex = strip(kFaces, 0.0F, 20);
  const Strip simple = strip(kFaces, 0.5F, 60);
  const bw::physics::DescriptionResult description =
      scene->add_description({source_of(simple, false), source_of(complex, true),
                              bw::physics::CollisionUse::SimpleAndComplex, false});
  require(description.ok(), "the description is added");
  const Vector3f place{10.0F, 3.0F, -4.0F};
  bw::physics::BodyDescription body{};
  body.description = description.id;
  body.location = place;
  body.surface = bw::physics::SurfaceType{7};
  const bw::physics::BodyResult added = scene->add_body(body);
  require(added.ok(), "the body is added");

  struct Row {
    std::uint32_t face;
    bw::physics::Complexity complexity;
    bool return_face;
    float height;
    std::uint32_t shape;
    std::uint8_t surface;
  };
  using C = bw::physics::Complexity;
  const std::array rows{
      Row{0, C::Complex, true, 0.0F, 1, 20},  Row{7, C::Complex, true, 0.0F, 1, 27},
      Row{11, C::Complex, true, 0.0F, 1, 31}, Row{5, C::Simple, true, 0.5F, 0, 7},
      Row{3, C::Complex, false, 0.0F, 1, 0},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const Row& row = rows[index];
    const float x = 2.0F * static_cast<float>(row.face) + 0.25F;
    const Vector3f from = place + Vector3f{x, 4.0F, 0.25F};
    const Vector3f to = place + Vector3f{x, -4.0F, 0.25F};
    bw::physics::QueryOptions options{};
    options.complexity = row.complexity;
    options.return_face = row.return_face;
    options.return_surface = row.return_face;
    std::array<bw::physics::Hit, 1> out{};
    const bw::physics::QueryResult result =
        scene->trace(from, to, bw::physics::by_channel(bw::physics::kChannelCharacter), options,
                     bw::physics::QueryMode::Single, out);
    require(result.count == 1U && result.blocking, index, "one blocking hit");
    const bw::physics::Hit& hit = out[0];
    const float fraction = (4.0F - row.height) / 8.0F;
    near(hit.fraction, fraction, index, "fraction");
    near(hit.distance, fraction * 8.0F, index, "distance");
    near(hit.location, place + Vector3f{x, row.height, 0.25F}, index, "location");
    near(hit.point, hit.location, index, "point");
    near(hit.normal, Vector3f{0.0F, 1.0F, 0.0F}, index, "normal");
    near(hit.surface_normal, Vector3f{0.0F, 1.0F, 0.0F}, index, "surface normal");
    require(hit.face == (row.return_face ? row.face : bw::physics::kNoFace), index, "face");
    require(hit.surface.value == row.surface, index, "surface");
    require(hit.body == added.id && hit.shape == row.shape, index, "body and shape");
    require(hit.blocking && !hit.start_penetrating, index, "blocking, not penetrating");
  }
}

// (scene.hpp, contracts 1 to 4 and 9): one row per PhysicsError, each
// breaking one rule, and the call that failed added nothing: the next id
// is the one it would have taken, and a body refused is met by no trace.
void load_errors() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  require(bw::physics::Backend::start(bw::memory::general_allocator()).failure.error ==
              PhysicsError::BackendAlreadyStarted,
          "a second backend while one is alive");

  bw::physics::SceneDescription limits{};
  limits.max_profiles = 2;
  limits.max_descriptions = 2;
  limits.max_bodies = 1;
  const std::unique_ptr<bw::physics::Scene> scene = bw::physics::Scene::create(*backend, limits);

  bw::physics::Profile profile{};
  profile.name = "first";
  require(scene->add_profile(profile).ok(), "the first profile");
  require(scene->add_profile(profile).failure.error == PhysicsError::DuplicateProfile,
          "DuplicateProfile");
  profile.name = "second";
  require(scene->add_profile(profile).ok(), "the second profile");
  profile.name = "third";
  require(scene->add_profile(profile).failure.error == PhysicsError::ProfilesFull, "ProfilesFull");
  require(scene->find_profile("third") == bw::physics::kNoProfile, "a refused profile is absent");

  const Strip floor = strip(1, 0.0F, 0);
  const bw::physics::DescriptionSource good{
      source_of(floor, false), {}, bw::physics::CollisionUse::SimpleAndComplex, false};
  bw::physics::DescriptionSource invalid = good;
  const std::array<bw::physics::SurfaceType, 2> two_surfaces{};
  invalid.simple.surfaces = two_surfaces;
  const bw::physics::DescriptionResult refused = scene->add_description(invalid);
  require(refused.failure.error == PhysicsError::DescriptionInvalid &&
              refused.failure.description.error ==
                  bw::physics::DescriptionError::SurfaceCountInvalid,
          "DescriptionInvalid carries the check's failure");
  // Every triangle has no area, so the mesh is left with none (contract 3).
  const std::array<float, 9> flat{0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 2.0F, 0.0F, 0.0F};
  const std::array<std::uint32_t, 3> flat_indices{0, 1, 2};
  const bw::physics::DescriptionResult unbuilt = scene->add_description(
      {{}, {flat, flat_indices, {}}, bw::physics::CollisionUse::SimpleAndComplex, false});
  require(unbuilt.failure.error == PhysicsError::MeshBuildFailed &&
              unbuilt.failure.description.mesh == 1U && !unbuilt.failure.detail.empty(),
          "MeshBuildFailed names the mesh and carries the solver's text");
  const bw::physics::DescriptionResult first = scene->add_description(good);
  require(first.ok(), "a description after the refused ones");
  require(scene->add_description(good).ok(), "the second description");
  require(scene->add_description(good).failure.error == PhysicsError::DescriptionsFull,
          "DescriptionsFull");

  bw::physics::BodyDescription body{};
  body.description = bw::physics::DescriptionId{5};
  require(scene->add_body(body).failure.error == PhysicsError::UnknownDescription,
          "UnknownDescription");
  body.description = first.id;
  body.profile = bw::physics::ProfileId{3};
  require(scene->add_body(body).failure.error == PhysicsError::UnknownProfile, "UnknownProfile");
  body.profile = bw::physics::kNoProfile;
  const bw::physics::BodyResult kept = scene->add_body(body);
  require(kept.ok() && kept.id.value == 0U, "a refused body took no id");
  body.location = Vector3f{100.0F, 0.0F, 0.0F};
  require(scene->add_body(body).failure.error == PhysicsError::BodiesFull, "BodiesFull");
  std::array<bw::physics::Hit, 1> out{};
  const bw::physics::QueryResult far =
      scene->trace(Vector3f{100.25F, 1.0F, 0.25F}, Vector3f{100.25F, -1.0F, 0.25F},
                   bw::physics::by_channel(bw::physics::kChannelCharacter),
                   bw::physics::QueryOptions{}, bw::physics::QueryMode::Single, out);
  require(far.count == 0U, "the refused body is met by no trace");
}

// (hit.hpp, contract 4; query.hpp, contract 1): a sweep's location is the
// shape's centre at the hit, its point the contact on the surface, its
// normal from the contact toward the shape and its surface normal the
// face's; a sphere stops a radius above the floor, a box its half extent
// along y, a capsule its half height, caps included.
void sweep_hit_fields() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  World world(*backend);
  world.add(square(0.0F, 4.0F, 4));
  struct Row {
    bw::physics::QueryShape shape{};
    float stop{};
  };
  const std::array rows{
      Row{bw::physics::sphere_shape(0.5F), 0.5F},
      Row{bw::physics::box_shape(Vector3f{1.0F, 0.25F, 0.75F}), 0.25F},
      Row{bw::physics::capsule_shape({0.3F, 1.0F}), 1.0F},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const Vector3f from{0.3F, 3.0F, 0.3F};
    const Vector3f to{0.3F, -1.0F, 0.3F};
    std::array<bw::physics::Hit, 1> out{};
    const bw::physics::QueryResult result =
        world.scene->sweep(rows[index].shape, from, to, kNoRotation, kCharacter,
                           bw::physics::QueryOptions{}, bw::physics::QueryMode::Single, out);
    require(result.count == 1U, index, "one hit");
    const bw::physics::Hit& hit = out[0];
    const float fraction = (3.0F - rows[index].stop) / 4.0F;
    near(hit.fraction, fraction, index, "fraction");
    near(hit.distance, fraction * 4.0F, index, "distance");
    near(hit.location, Vector3f{0.3F, rows[index].stop, 0.3F}, index, "location");
    near(hit.point.y, 0.0F, index, "the point on the surface");
    near(hit.normal, Vector3f{0.0F, 1.0F, 0.0F}, index, "normal");
    near(hit.surface_normal, Vector3f{0.0F, 1.0F, 0.0F}, index, "surface normal");
    require(!hit.start_penetrating && hit.blocking, index, "blocking, not penetrating");
  }
  // Toward a wall standing across +x, facing -x: the normal points back at
  // the sphere and the location is a radius short of the wall.
  World walled(*backend);
  Strip wall{};
  wall.positions = {2.0F, -2.0F, -2.0F, 2.0F, 2.0F, -2.0F, 2.0F, -2.0F, 2.0F, 2.0F, 2.0F, 2.0F};
  wall.indices = {0, 2, 1, 1, 2, 3};
  walled.add(wall);
  std::array<bw::physics::Hit, 1> out{};
  const bw::physics::QueryResult result = walled.scene->sweep(
      bw::physics::sphere_shape(0.5F), Vector3f{0.0F, 0.0F, 0.0F}, Vector3f{4.0F, 0.0F, 0.0F},
      kNoRotation, kCharacter, bw::physics::QueryOptions{}, bw::physics::QueryMode::Single, out);
  require(result.count == 1U, "the wall is met");
  near(out[0].location, Vector3f{1.5F, 0.0F, 0.0F}, 0, "location short of the wall");
  near(out[0].point, Vector3f{2.0F, 0.0F, 0.0F}, 0, "point on the wall");
  near(out[0].normal, Vector3f{-1.0F, 0.0F, 0.0F}, 0, "normal toward the sphere");
  near(out[0].surface_normal, Vector3f{-1.0F, 0.0F, 0.0F}, 0, "the wall's normal");
}

// (hit.hpp, contract 5; scene.hpp, contract 6): a sweep starting inside a
// shape returns, with initial overlaps found, fraction 0, the start as its
// location, the direction that moves the shape out with how far, the same
// as surface normal, and nothing without them; a sweep of no length gives
// the same start, or nothing.
void penetrating_start() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  World world(*backend);
  world.add(square(0.0F, 4.0F, 1));
  const Vector3f start{0.3F, 0.3F, 0.3F};
  struct Row {
    Vector3f to;
    bool find;
    std::uint32_t count;
  };
  const std::array rows{
      Row{Vector3f{1.3F, 0.3F, 0.3F}, true, 1},
      Row{start, true, 1},
      Row{Vector3f{1.3F, 0.3F, 0.3F}, false, 0},
      Row{start, false, 0},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    bw::physics::QueryOptions options{};
    options.find_initial_overlaps = rows[index].find;
    std::array<bw::physics::Hit, 2> out{};
    const bw::physics::QueryResult result =
        world.scene->sweep(bw::physics::sphere_shape(0.5F), start, rows[index].to, kNoRotation,
                           kCharacter, options, bw::physics::QueryMode::Multi, out);
    require(result.count == rows[index].count, index, "count");
    if (result.count == 0U) {
      continue;
    }
    const bw::physics::Hit& hit = out[0];
    require(hit.start_penetrating && hit.blocking, index, "a blocking start in penetration");
    near(hit.fraction, 0.0F, index, "fraction");
    near(hit.distance, 0.0F, index, "distance");
    near(hit.location, start, index, "location");
    near(hit.normal, Vector3f{0.0F, 1.0F, 0.0F}, index, "the separating direction");
    near(hit.penetration_depth, 0.2F, index, "the depth along it");
    near(hit.surface_normal, hit.normal, index, "surface normal");
    near(hit.point.y, 0.0F, index, "the contact on the floor");
  }
}

// (scene.hpp, contract 5; hit.hpp, contract 1): one hit a body shape however
// many of its faces the shape meets; Multi gives the overlaps before the
// nearest block and cuts after it, Single the nearest block, Test only
// whether one exists, and a short span the first hits, truncated.
void modes_and_order() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  World world(*backend);
  bw::physics::Responses overlap{};
  overlap.set(bw::physics::kChannelCharacter, bw::physics::Response::Overlap);
  bw::physics::BodyDescription near_overlap = at(Vector3f{0.0F, 3.0F, 0.0F});
  near_overlap.responses = overlap;
  const bw::physics::BodyId first = world.add(square(0.0F, 4.0F, 6), near_overlap);
  const bw::physics::BodyId middle =
      world.add(square(0.0F, 4.0F, 6), at(Vector3f{0.0F, 2.0F, 0.0F}));
  world.add(square(0.0F, 4.0F, 6), at(Vector3f{0.0F, 1.0F, 0.0F}));
  // A sphere wider than the cells meets several faces of each body.
  const auto sweep = [&](bw::physics::QueryMode mode, std::span<bw::physics::Hit> out) {
    return world.scene->sweep(bw::physics::sphere_shape(1.6F), Vector3f{0.1F, 6.0F, 0.1F},
                              Vector3f{0.1F, -2.0F, 0.1F}, kNoRotation, kCharacter,
                              bw::physics::QueryOptions{}, mode, out);
  };
  std::array<bw::physics::Hit, 8> out{};
  const bw::physics::QueryResult multi = sweep(bw::physics::QueryMode::Multi, out);
  require(multi.count == 2U && multi.blocking && !multi.truncated, "an overlap, then the block");
  require(out[0].body == first && !out[0].blocking, "the overlap first");
  require(out[1].body == middle && out[1].blocking, "the nearest block last");
  require(out[0].fraction < out[1].fraction, "ascending fraction");
  const bw::physics::QueryResult single = sweep(bw::physics::QueryMode::Single, out);
  require(single.count == 1U && single.blocking && out[0].body == middle,
          "Single gives the nearest block, not the overlap");
  const bw::physics::QueryResult test = sweep(bw::physics::QueryMode::Test, out);
  require(test.count == 0U && test.blocking, "Test writes no hit");
  const bw::physics::QueryResult short_span =
      sweep(bw::physics::QueryMode::Multi, std::span(out).first(1));
  require(short_span.count == 1U && short_span.truncated && short_span.blocking &&
              out[0].body == first,
          "the first hit in order, truncated");
}

// (scene.hpp, contracts 4 and 5; query.hpp, contracts 2 and 3): a body that
// names a profile answers with the profile's enabled mode, channel and
// responses; an ask by channel with the query's responses, by set and by
// profile; a shared mask bit, an ignored body and a body answering no
// query are not met.
void asks() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  World world(*backend);
  const bw::physics::Channel game{bw::physics::kFirstGameChannel};
  bw::physics::Profile profile{};
  profile.name = "game";
  profile.channel = game;
  // The profile ignores its own channel, so a query asked by the profile,
  // which then has the profile's channel and responses, meets none of its
  // bodies, where a query by the character channel does.
  profile.responses.set(game, bw::physics::Response::Ignore);
  const bw::physics::ProfileResult made = world.scene->add_profile(profile);
  require(made.ok(), "the profile");
  const Strip floor = square(0.0F, 1.0F, 1);
  bw::physics::BodyDescription named = at(Vector3f{0.0F, 0.0F, 0.0F});
  named.profile = made.id;
  named.enabled = bw::physics::Enabled::None;
  named.channel = bw::physics::kChannelCamera;
  named.responses.set_all(bw::physics::Response::Ignore);
  const bw::physics::BodyId named_id = world.add(floor, named);
  bw::physics::BodyDescription off = at(Vector3f{10.0F, 0.0F, 0.0F});
  off.enabled = bw::physics::Enabled::None;
  world.add(floor, off);
  bw::physics::BodyDescription masked = at(Vector3f{20.0F, 0.0F, 0.0F});
  masked.mask = 0b10U;
  const bw::physics::BodyId masked_id = world.add(floor, masked);

  bw::physics::Responses ignores_game{};
  ignores_game.set(game, bw::physics::Response::Ignore);
  const std::array<bw::physics::BodyId, 1> ignored{masked_id};
  struct Row {
    float x{};
    bw::physics::Ask ask{};
    bw::physics::Mask mask{};
    bool ignore{};
    bool met{};
  };
  const std::array rows{
      Row{0.0F, kCharacter, 0, false, true},
      Row{0.0F, bw::physics::by_set(bw::physics::ChannelSet{}.add(game)), 0, false, true},
      Row{0.0F, bw::physics::by_set(bw::physics::ChannelSet{}.add(bw::physics::kChannelCamera)), 0,
          false, false},
      Row{0.0F, bw::physics::by_profile(made.id), 0, false, false},
      Row{0.0F, bw::physics::by_channel(bw::physics::kChannelCharacter, ignores_game), 0, false,
          false},
      Row{10.0F, kCharacter, 0, false, false},
      Row{20.0F, kCharacter, 0b10U, false, false},
      Row{20.0F, kCharacter, 0b01U, false, true},
      Row{20.0F, kCharacter, 0, true, false},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    bw::physics::QueryOptions options{};
    options.mask = rows[index].mask;
    if (rows[index].ignore) {
      options.ignored = ignored;
    }
    std::array<bw::physics::Hit, 1> out{};
    const bw::physics::QueryResult result = world.scene->trace(
        Vector3f{rows[index].x + 0.2F, 1.0F, 0.3F}, Vector3f{rows[index].x + 0.2F, -1.0F, 0.3F},
        rows[index].ask, options, bw::physics::QueryMode::Single, out);
    require((result.count == 1U) == rows[index].met, index, "met");
  }
  std::array<bw::physics::Hit, 1> out{};
  require(world.scene->trace(Vector3f{0.2F, 1.0F, 0.3F}, Vector3f{0.2F, -1.0F, 0.3F}, kCharacter,
                             {}, bw::physics::QueryMode::Single, out)
                      .count == 1U &&
              out[0].body == named_id,
          "the profile's body");
}

// (description.hpp, contracts 2 and 3; scene.hpp, contract 7): one mesh
// answers a query, the one its use names; a face is met from its front,
// and from behind only on a double-sided description, its normal turned
// toward the query, for traces and sweeps alike.
void simple_against_complex() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  World world(*backend);
  const Strip low = square(0.0F, 1.0F, 1);
  const Strip high = square(1.0F, 1.0F, 1);
  using U = bw::physics::CollisionUse;
  using C = bw::physics::Complexity;
  struct Row {
    U use{};
    C complexity{};
    bool simple_held{};
    float height{};
    std::uint32_t shape{};
  };
  // The last row's use has the simple mesh answer both queries.
  const std::array rows{
      Row{U::SimpleAndComplex, C::Simple, true, 1.0F, 0},
      Row{U::SimpleAndComplex, C::Complex, true, 0.0F, 1},
      Row{U::ComplexAsSimple, C::Simple, true, 0.0F, 1},
      Row{U::SimpleAsComplex, C::Complex, true, 1.0F, 0},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const bw::physics::DescriptionResult description = world.scene->add_description(
        {rows[index].simple_held ? source_of(high, false) : bw::physics::TriangleMeshSource{},
         source_of(low, false), rows[index].use, false});
    const float x = 10.0F * static_cast<float>(index);
    bw::physics::BodyDescription body = at(Vector3f{x, 0.0F, 0.0F});
    body.description = description.id;
    require(description.ok() && world.scene->add_body(body).ok(), index, "the body");
    bw::physics::QueryOptions options{};
    options.complexity = rows[index].complexity;
    std::array<bw::physics::Hit, 4> out{};
    const bw::physics::QueryResult result =
        world.scene->trace(Vector3f{x + 0.2F, 3.0F, 0.3F}, Vector3f{x + 0.2F, -3.0F, 0.3F},
                           kCharacter, options, bw::physics::QueryMode::Multi, out);
    require(result.count == 1U, index, "one mesh answers");
    near(out[0].location.y, rows[index].height, index, "the mesh read");
    require(out[0].shape == rows[index].shape, index, "the shape read");
  }
  World sided(*backend);
  sided.add(low, at(Vector3f{0.0F, 0.0F, 0.0F}), false);
  sided.add(low, at(Vector3f{10.0F, 0.0F, 0.0F}), true);
  for (std::uint32_t body = 0; body < 2U; ++body) {
    const float x = 10.0F * static_cast<float>(body);
    std::array<bw::physics::Hit, 1> out{};
    const bw::physics::QueryResult traced =
        sided.scene->trace(Vector3f{x + 0.2F, -2.0F, 0.3F}, Vector3f{x + 0.2F, 2.0F, 0.3F},
                           kCharacter, {}, bw::physics::QueryMode::Single, out);
    require(traced.count == body, body, "a trace from behind");
    if (traced.count == 1U) {
      near(out[0].surface_normal, Vector3f{0.0F, -1.0F, 0.0F}, body, "turned toward the trace");
    }
    const bw::physics::QueryResult swept =
        sided.scene->sweep(bw::physics::sphere_shape(0.2F), Vector3f{x + 0.2F, -2.0F, 0.3F},
                           Vector3f{x + 0.2F, 2.0F, 0.3F}, kNoRotation, kCharacter, {},
                           bw::physics::QueryMode::Single, out);
    require(swept.count == body, body, "a sweep from behind");
    if (swept.count == 1U) {
      near(out[0].surface_normal, Vector3f{0.0F, -1.0F, 0.0F}, body, "turned toward the sweep");
    }
  }
}

// (scene.hpp, contract 5; hit.hpp, contract 9): an overlap returns one hit a
// body however many faces the shape meets, in no promised order, with
// none dropped: body, shape and blocking, fraction 0, starting in
// penetration, every other field as a new Hit has it; Test says whether a
// blocking one exists; a short span is truncated.
void overlap() {
  const std::unique_ptr<bw::physics::Backend> backend = started();
  World world(*backend);
  bw::physics::Responses overlap_only{};
  overlap_only.set(bw::physics::kChannelCharacter, bw::physics::Response::Overlap);
  bw::physics::BodyDescription soft = at(Vector3f{0.0F, 0.2F, 0.0F});
  soft.responses = overlap_only;
  const bw::physics::BodyId a = world.add(square(0.0F, 2.0F, 4), at(Vector3f{0.0F, 0.0F, 0.0F}));
  const bw::physics::BodyId b = world.add(square(0.0F, 2.0F, 4), soft);
  world.add(square(0.0F, 2.0F, 4), at(Vector3f{0.0F, 5.0F, 0.0F}));
  bw::physics::QueryOptions options{};
  options.return_face = true;
  options.return_surface = true;
  const bw::physics::QueryShape box = bw::physics::box_shape(Vector3f{1.5F, 0.4F, 1.5F});
  const Vector3f centre{0.1F, 0.3F, 0.1F};
  std::array<bw::physics::Hit, 4> out{};
  const bw::physics::QueryResult result = world.scene->overlap(
      box, centre, kNoRotation, kCharacter, options, bw::physics::QueryMode::Multi, out);
  require(result.count == 2U && result.blocking && !result.truncated, "two bodies, one blocking");
  require(bodies_of(std::span(out).first(2)) == std::vector<std::uint32_t>{a.value, b.value},
          "each body met once");
  for (std::size_t index = 0; index < 2U; ++index) {
    const bw::physics::Hit& hit = out[index];
    require(hit.blocking == (hit.body == a), index, "blocking by the two sides' answer");
    require(hit.fraction == 0.0F && hit.start_penetrating && hit.shape == 0U, index,
            "fraction 0, starting in penetration, the simple shape");
    require(hit.face == bw::physics::kNoFace && hit.surface == bw::physics::kSurfaceDefault &&
                hit.distance == 0.0F && hit.penetration_depth == 0.0F,
            index, "every other field as a new Hit has it");
  }
  require(world.scene
              ->overlap(box, centre, kNoRotation, kCharacter, options, bw::physics::QueryMode::Test,
                        out)
              .blocking,
          "Test");
  const bw::physics::QueryResult short_span =
      world.scene->overlap(box, centre, kNoRotation, kCharacter, options,
                           bw::physics::QueryMode::Multi, std::span(out).first(1));
  require(short_span.count == 1U && short_span.truncated, "a short span is truncated");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"trace_hit_fields", &trace_hit_fields},
    Scenario{"load_errors", &load_errors},
    Scenario{"sweep_hit_fields", &sweep_hit_fields},
    Scenario{"penetrating_start", &penetrating_start},
    Scenario{"modes_and_order", &modes_and_order},
    Scenario{"asks", &asks},
    Scenario{"simple_against_complex", &simple_against_complex},
    Scenario{"overlap", &overlap},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }
