// Integration test: the scene's bodies and line traces through the solver
// library behind it, on meshes made here (bw/physics/scene.hpp, hit.hpp).
#include "bw/animation/secondary_motion.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/testing/harness.hpp"
#include "bw/testing/player_fixture.hpp"
#include "bw/testing/secondary_fixture.hpp"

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
// at (2k, 0, height): (v1 - v0) x (v2 - v0) along +z, the engine's up.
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
                          {x, 0.0F, height, x, -1.0F, height, x + 1.0F, 0.0F, height});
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
// `height`, from -half to half in x and y.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Strip square(float height, float half, std::uint32_t cells) {
  Strip mesh{};
  const float step = 2.0F * half / static_cast<float>(cells);
  for (std::uint32_t i = 0; i <= cells; ++i) {
    for (std::uint32_t k = 0; k <= cells; ++k) {
      mesh.positions.insert(mesh.positions.end(), {-half + step * static_cast<float>(i),
                                                   half - step * static_cast<float>(k), height});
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
  const Vector3f place{10.0F, 4.0F, 3.0F};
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
    const Vector3f from = place + Vector3f{x, -0.25F, 4.0F};
    const Vector3f to = place + Vector3f{x, -0.25F, -4.0F};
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
    near(hit.location, place + Vector3f{x, -0.25F, row.height}, index, "location");
    near(hit.point, hit.location, index, "point");
    near(hit.normal, Vector3f{0.0F, 0.0F, 1.0F}, index, "normal");
    near(hit.surface_normal, Vector3f{0.0F, 0.0F, 1.0F}, index, "surface normal");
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
      scene->trace(Vector3f{100.25F, -0.25F, 1.0F}, Vector3f{100.25F, -0.25F, -1.0F},
                   bw::physics::by_channel(bw::physics::kChannelCharacter),
                   bw::physics::QueryOptions{}, bw::physics::QueryMode::Single, out);
  require(far.count == 0U, "the refused body is met by no trace");
}

// (hit.hpp, contract 4; query.hpp, contract 1): a sweep's location is the
// shape's centre at the hit, its point the contact on the surface, its
// normal from the contact toward the shape and its surface normal the
// face's; a sphere stops a radius above the floor, a box its half extent
// along z, a capsule its half height, caps included.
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
      Row{bw::physics::box_shape(Vector3f{1.0F, 0.75F, 0.25F}), 0.25F},
      Row{bw::physics::capsule_shape({0.3F, 1.0F}), 1.0F},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const Vector3f from{0.3F, -0.3F, 3.0F};
    const Vector3f to{0.3F, -0.3F, -1.0F};
    std::array<bw::physics::Hit, 1> out{};
    const bw::physics::QueryResult result =
        world.scene->sweep(rows[index].shape, from, to, kNoRotation, kCharacter,
                           bw::physics::QueryOptions{}, bw::physics::QueryMode::Single, out);
    require(result.count == 1U, index, "one hit");
    const bw::physics::Hit& hit = out[0];
    const float fraction = (3.0F - rows[index].stop) / 4.0F;
    near(hit.fraction, fraction, index, "fraction");
    near(hit.distance, fraction * 4.0F, index, "distance");
    near(hit.location, Vector3f{0.3F, -0.3F, rows[index].stop}, index, "location");
    near(hit.point.z, 0.0F, index, "the point on the surface");
    near(hit.normal, Vector3f{0.0F, 0.0F, 1.0F}, index, "normal");
    near(hit.surface_normal, Vector3f{0.0F, 0.0F, 1.0F}, index, "surface normal");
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
  // The same across +y, facing -y: y is the axis the solver's boundary turns.
  World walled_y(*backend);
  walled_y.add(Strip{{-2.0F, 2.0F, -2.0F, 2.0F, 2.0F, -2.0F, -2.0F, 2.0F, 2.0F, 2.0F, 2.0F, 2.0F},
                     {0, 1, 2, 2, 1, 3}});
  require(walled_y.scene
                  ->sweep(bw::physics::sphere_shape(0.5F), Vector3f{0.0F, 0.0F, 0.0F},
                          Vector3f{0.0F, 4.0F, 0.0F}, kNoRotation, kCharacter, {},
                          bw::physics::QueryMode::Single, out)
                  .count == 1U,
          "the +y wall");
  near(out[0].point, Vector3f{0.0F, 2.0F, 0.0F}, 1, "point on the +y wall");
  near(out[0].normal, Vector3f{0.0F, -1.0F, 0.0F}, 1, "normal toward the sphere");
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
  const Vector3f start{0.3F, -0.3F, 0.3F};
  struct Row {
    Vector3f to;
    bool find;
    std::uint32_t count;
  };
  const std::array rows{
      Row{Vector3f{1.3F, -0.3F, 0.3F}, true, 1},
      Row{start, true, 1},
      Row{Vector3f{1.3F, -0.3F, 0.3F}, false, 0},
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
    near(hit.normal, Vector3f{0.0F, 0.0F, 1.0F}, index, "the separating direction");
    near(hit.penetration_depth, 0.2F, index, "the depth along it");
    near(hit.surface_normal, hit.normal, index, "surface normal");
    near(hit.point.z, 0.0F, index, "the contact on the floor");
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
  bw::physics::BodyDescription near_overlap = at(Vector3f{0.0F, 0.0F, 3.0F});
  near_overlap.responses = overlap;
  const bw::physics::BodyId first = world.add(square(0.0F, 4.0F, 6), near_overlap);
  const bw::physics::BodyId middle =
      world.add(square(0.0F, 4.0F, 6), at(Vector3f{0.0F, 0.0F, 2.0F}));
  world.add(square(0.0F, 4.0F, 6), at(Vector3f{0.0F, 0.0F, 1.0F}));
  // A sphere wider than the cells meets several faces of each body.
  const auto sweep = [&](bw::physics::QueryMode mode, std::span<bw::physics::Hit> out) {
    return world.scene->sweep(bw::physics::sphere_shape(1.6F), Vector3f{0.1F, -0.1F, 6.0F},
                              Vector3f{0.1F, -0.1F, -2.0F}, kNoRotation, kCharacter,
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
        Vector3f{rows[index].x + 0.2F, -0.3F, 1.0F}, Vector3f{rows[index].x + 0.2F, -0.3F, -1.0F},
        rows[index].ask, options, bw::physics::QueryMode::Single, out);
    require((result.count == 1U) == rows[index].met, index, "met");
  }
  std::array<bw::physics::Hit, 1> out{};
  require(world.scene->trace(Vector3f{0.2F, -0.3F, 1.0F}, Vector3f{0.2F, -0.3F, -1.0F}, kCharacter,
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
        world.scene->trace(Vector3f{x + 0.2F, -0.3F, 3.0F}, Vector3f{x + 0.2F, -0.3F, -3.0F},
                           kCharacter, options, bw::physics::QueryMode::Multi, out);
    require(result.count == 1U, index, "one mesh answers");
    near(out[0].location.z, rows[index].height, index, "the mesh read");
    require(out[0].shape == rows[index].shape, index, "the shape read");
  }
  World sided(*backend);
  sided.add(low, at(Vector3f{0.0F, 0.0F, 0.0F}), false);
  sided.add(low, at(Vector3f{10.0F, 0.0F, 0.0F}), true);
  for (std::uint32_t body = 0; body < 2U; ++body) {
    const float x = 10.0F * static_cast<float>(body);
    std::array<bw::physics::Hit, 1> out{};
    const bw::physics::QueryResult traced =
        sided.scene->trace(Vector3f{x + 0.2F, -0.3F, -2.0F}, Vector3f{x + 0.2F, -0.3F, 2.0F},
                           kCharacter, {}, bw::physics::QueryMode::Single, out);
    require(traced.count == body, body, "a trace from behind");
    if (traced.count == 1U) {
      near(out[0].surface_normal, Vector3f{0.0F, 0.0F, -1.0F}, body, "turned toward the trace");
    }
    const bw::physics::QueryResult swept =
        sided.scene->sweep(bw::physics::sphere_shape(0.2F), Vector3f{x + 0.2F, -0.3F, -2.0F},
                           Vector3f{x + 0.2F, -0.3F, 2.0F}, kNoRotation, kCharacter, {},
                           bw::physics::QueryMode::Single, out);
    require(swept.count == body, body, "a sweep from behind");
    if (swept.count == 1U) {
      near(out[0].surface_normal, Vector3f{0.0F, 0.0F, -1.0F}, body, "turned toward the sweep");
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
  bw::physics::BodyDescription soft = at(Vector3f{0.0F, 0.0F, 0.2F});
  soft.responses = overlap_only;
  const bw::physics::BodyId a = world.add(square(0.0F, 2.0F, 4), at(Vector3f{0.0F, 0.0F, 0.0F}));
  const bw::physics::BodyId b = world.add(square(0.0F, 2.0F, 4), soft);
  world.add(square(0.0F, 2.0F, 4), at(Vector3f{0.0F, 0.0F, 5.0F}));
  bw::physics::QueryOptions options{};
  options.return_face = true;
  options.return_surface = true;
  const bw::physics::QueryShape box = bw::physics::box_shape(Vector3f{1.5F, 1.5F, 0.4F});
  const Vector3f centre{0.1F, -0.1F, 0.3F};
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

// (scene.hpp, contract 10): a root moved along x carries two jointed links,
// which lag it as dynamic bodies; a drive whose space places are equal
// carries nothing (every body's place and velocities as they were until the
// step); a reset puts every body at rest at its place; moved with its space,
// the rig follows its root without lag.
void secondary_kinematic_dynamic_reset() {
  using bw::physics::SecondaryPlace;
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 8});
  const std::vector<std::byte> bytes = bw::testing::secondary_fixture(2).bytes();
  bw::physics::SecondaryAssetView asset;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok(), "the asset");
  std::vector<SecondaryPlace> places(3);
  const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 5.0F, 0.0F}});
  const std::vector<Vector3f> pushes(3, Vector3f{bw::math::zero_init});
  std::vector<bw::physics::SecondaryBodyState> states(3);
  for (std::size_t k = 0; k < 3U; ++k) {
    places[k].position = Vector3f{0.0F, 0.0F, -0.1F * static_cast<float>(k)};
  }
  const bw::physics::SecondaryRigResult rig =
      scene->add_secondary_rig(asset, places, collider, -1.0F);
  for (int tick = 1; tick <= 30; ++tick) {
    for (SecondaryPlace& place : places) {
      place.position.x = static_cast<float>(tick) / 60.0F;
    }
    require(rig.ok() &&
                scene->drive_secondary_rig(rig.id, {places, collider, pushes, -1.0F},
                                           1.0F / 60.0F) == PhysicsError::None &&
                scene->step(1.0F / 60.0F) == PhysicsError::None,
            "a step");
  }
  require(scene->read_secondary_rig(rig.id, states) == PhysicsError::None, "the read");
  require(std::abs(states[0].place.position.x - 0.5F) <= 1.0e-5F, "the root reaches its place");
  require(states[2].place.position.x < 0.499F && states[2].linear.x > 0.0F, "a link lags");
  {
    bw::physics::SecondaryDrive still{places, collider, pushes, -1.0F};
    still.space_from = still.space_to =
        SecondaryPlace{Vector3f{0.5F, 0.25F, 0.0F}, bw::math::Quaternion4f{0.0F, 0.0F, 0.6F, 0.8F}};
    std::vector<bw::physics::SecondaryBodyState> driven(3);
    require(scene->drive_secondary_rig(rig.id, still, 1.0F / 60.0F) == PhysicsError::None &&
                scene->read_secondary_rig(rig.id, driven) == PhysicsError::None,
            "a drive with equal space places");
    for (std::size_t k = 1; k < 3U; ++k) {
      const bw::physics::SecondaryBodyState& a = states[k];
      const bw::physics::SecondaryBodyState& b = driven[k];
      require(a.place.position == b.place.position && a.place.rotation.x == b.place.rotation.x &&
                  a.place.rotation.y == b.place.rotation.y &&
                  a.place.rotation.z == b.place.rotation.z &&
                  a.place.rotation.w == b.place.rotation.w && a.linear == b.linear &&
                  a.angular == b.angular,
              k, "not carried");
    }
    require(scene->step(1.0F / 60.0F) == PhysicsError::None, "its step");
  }
  for (SecondaryPlace& place : places) {
    place.position.y = 10.0F;
  }
  require(scene->reset_secondary_rig(rig.id, {places, collider, pushes, -1.0F}) ==
                  PhysicsError::None &&
              scene->read_secondary_rig(rig.id, states) == PhysicsError::None,
          "the reset");
  for (std::size_t k = 0; k < 3U; ++k) {
    require(states[k].linear.length() <= 1.0e-6F && states[k].angular.length() <= 1.0e-6F &&
                (states[k].place.position - places[k].position).length() <= 1.0e-6F,
            k, "at rest at its place");
  }
  for (int tick = 1; tick <= 30; ++tick) {
    for (SecondaryPlace& place : places) {
      place.position.x = 0.5F + (static_cast<float>(tick) / 60.0F);
    }
    bw::physics::SecondaryDrive carried{places, collider, pushes, -1.0F};
    carried.space_from.position.x = 0.5F + (static_cast<float>(tick - 1) / 60.0F);
    carried.space_to.position.x = places[0].position.x;
    require(scene->drive_secondary_rig(rig.id, carried, 1.0F / 60.0F) == PhysicsError::None &&
                scene->step(1.0F / 60.0F) == PhysicsError::None,
            "a carried step");
  }
  require(scene->read_secondary_rig(rig.id, states) == PhysicsError::None, "the carried read");
  require(std::abs(states[2].place.position.x - 1.0F) <= 1.0e-4F &&
              std::abs(states[2].linear.x) <= 1.0e-3F,
          "a carried link keeps up with its root");
}

// (scene.hpp, contract 10): two rigs of one asset; only the first is pushed
// and then reset, and the second stays where it hangs.
void secondary_instance_isolation() {
  using bw::physics::SecondaryPlace;
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 16});
  const std::vector<std::byte> bytes = bw::testing::secondary_fixture(1).bytes();
  bw::physics::SecondaryAssetView asset;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok(), "the asset");
  std::vector<SecondaryPlace> places{{}, {Vector3f{0.0F, 0.0F, -0.1F}}};
  const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 5.0F, 0.0F}});
  const std::vector<Vector3f> push{Vector3f{bw::math::zero_init}, Vector3f{50.0F, 0.0F, 0.0F}};
  const std::vector<Vector3f> none(2, Vector3f{bw::math::zero_init});
  const bw::physics::SecondaryRigResult a =
      scene->add_secondary_rig(asset, places, collider, -1.0F);
  const std::vector<SecondaryPlace> away{{Vector3f{0.0F, 2.0F, 0.0F}},
                                         {Vector3f{0.0F, 2.0F, -0.1F}}};
  const bw::physics::SecondaryRigResult b = scene->add_secondary_rig(asset, away, collider, -1.0F);
  std::vector<bw::physics::SecondaryBodyState> sa(2);
  std::vector<bw::physics::SecondaryBodyState> sb(2);
  for (int tick = 0; tick < 10; ++tick) {
    require(a.ok() && b.ok() &&
                scene->drive_secondary_rig(a.id, {places, collider, push, -1.0F}, 1.0F / 60.0F) ==
                    PhysicsError::None &&
                scene->drive_secondary_rig(b.id, {away, collider, none, -1.0F}, 1.0F / 60.0F) ==
                    PhysicsError::None &&
                scene->step(1.0F / 60.0F) == PhysicsError::None,
            "a step");
  }
  require(scene->read_secondary_rig(a.id, sa) == PhysicsError::None &&
              sa[1].place.position.x > 1.0e-3F,
          "the first rig is pushed");
  require(scene->reset_secondary_rig(a.id, {places, collider, none, -1.0F}) == PhysicsError::None &&
              scene->read_secondary_rig(a.id, sa) == PhysicsError::None &&
              scene->read_secondary_rig(b.id, sb) == PhysicsError::None,
          "the reads");
  require(sa[1].linear.length() == 0.0F && std::abs(sb[1].place.position.x) <= 1.0e-6F &&
              std::abs(sb[1].linear.x) <= 1.0e-6F,
          "only the first rig is pushed and reset");
}

// (scene.hpp, contract 10): an animated root that translates and turns, with
// the space unmoved and no push, then holds still. Each step the root's read
// velocities are its move over the step; its link follows through the joint
// alone, its joint point staying on the root's origin; the joint starts it
// slower than the root and it keeps its own velocity when the root stops
// (nothing assigns it the root's).
void secondary_parent_excitation() {
  using bw::physics::SecondaryPlace;
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 8});
  const std::vector<std::byte> bytes = bw::testing::secondary_fixture(1).bytes();
  bw::physics::SecondaryAssetView asset;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok(), "the asset");
  constexpr float kStep = 1.0F / 60.0F;
  constexpr float kTurn = 3.0F;
  const Vector3f velocity{0.6F, -0.3F, 0.0F};
  const Vector3f up{0.0F, 0.0F, 1.0F};
  const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 5.0F, 0.0F}});
  const std::vector<Vector3f> none(2, Vector3f{bw::math::zero_init});
  const auto places_at = [&](int tick) {
    const float t = static_cast<float>(std::min(tick, 20)) * kStep;
    const bw::math::Quaternion4f turn = bw::math::Quaternion4f::from_axis_angle(up, kTurn * t);
    const Vector3f origin = velocity * t;
    return std::vector<SecondaryPlace>{{origin, turn},
                                       {origin + turn.rotate(Vector3f{0.0F, 0.0F, -0.1F}), turn}};
  };
  const bw::physics::SecondaryRigResult rig =
      scene->add_secondary_rig(asset, places_at(0), collider, -1.0F);
  std::vector<bw::physics::SecondaryBodyState> states(2);
  float link_speed = 0.0F;
  for (int tick = 1; tick <= 40; ++tick) {
    const std::vector<SecondaryPlace> places = places_at(tick);
    require(rig.ok() &&
                scene->drive_secondary_rig(rig.id, {places, collider, none, -1.0F}, kStep) ==
                    PhysicsError::None &&
                scene->step(kStep) == PhysicsError::None &&
                scene->read_secondary_rig(rig.id, states) == PhysicsError::None,
            static_cast<std::size_t>(tick), "a step");
    const bool moving = tick <= 20;
    const auto row = static_cast<std::size_t>(tick);
    near(states[0].linear, moving ? velocity : Vector3f{bw::math::zero_init}, row,
         "the root's velocity is its move over the step");
    // The turn's angle comes back from a float rotation of 0.05 rad: a
    // milliradian a second of rounding.
    require((states[0].angular - (moving ? up * kTurn : Vector3f{bw::math::zero_init})).length() <=
                1.0e-3F,
            row, "the root's turn over the step");
    const Vector3f joint =
        states[1].place.position + states[1].place.rotation.rotate(Vector3f{0.0F, 0.0F, 0.1F});
    require((joint - states[0].place.position).length() <= 1.0e-4F, row,
            "the link's joint point stays on the root");
    // A copy of the root's velocity into the link would start it at the
    // root's speed and stop it with the root.
    if (tick == 1) {
      require(states[1].linear.length() < 0.5F * states[0].linear.length(), row,
              "the joint starts the link slower than its root");
    }
    if (tick == 21) {
      require(states[1].linear.length() > 0.5F * link_speed, row,
              "the link keeps its own velocity when the root stops");
    }
    link_speed = states[1].linear.length();
  }
}

// (scene.hpp, contract 10; secondary_asset.hpp, rule 4): a link's applied
// acceleration, stated in its own frame, moves it as the same acceleration
// turned by its rotation and given as the drive's push: its mass times it,
// once, for a light and a heavy link alike. A root may carry none.
void secondary_applied_force() {
  using bw::physics::SecondaryPlace;
  {
    bw::testing::SecondaryFixture pushed_root = bw::testing::secondary_fixture(1);
    pushed_root.bodies[0].applied_acceleration = {1.0F, 0.0F, 0.0F};
    bw::physics::SecondaryAssetView refused;
    const bw::physics::SecondaryAssetFailure failure =
        bw::physics::decode_secondary_asset(pushed_root.bytes(), refused);
    require(failure.error == bw::physics::SecondaryAssetError::BodyInvalid && failure.index == 0U,
            "a root's applied acceleration is refused");
  }
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 32});
  // A turn off every axis and a vector with all three components, so the
  // body frame's every axis is read.
  const bw::math::Quaternion4f turn = bw::math::Quaternion4f::from_axis_angle(
      Vector3f{0.3F, 0.5F, 0.8F} * (1.0F / Vector3f{0.3F, 0.5F, 0.8F}.length()), 1.2F);
  const Vector3f local{1.5F, 0.4F, 0.3F};
  const std::array<float, 2> masses{0.1F, 0.4F};
  for (std::size_t row = 0; row < masses.size(); ++row) {
    bw::testing::SecondaryFixture plain = bw::testing::secondary_fixture(1);
    plain.bodies[1].mass = masses.at(row);
    bw::testing::SecondaryFixture applied = plain;
    applied.bodies[1].applied_acceleration = {local.x, local.y, local.z};
    const std::vector<std::byte> plain_bytes = plain.bytes();
    const std::vector<std::byte> applied_bytes = applied.bytes();
    bw::physics::SecondaryAssetView plain_asset;
    bw::physics::SecondaryAssetView applied_asset;
    require(bw::physics::decode_secondary_asset(plain_bytes, plain_asset).ok() &&
                bw::physics::decode_secondary_asset(applied_bytes, applied_asset).ok(),
            row, "the assets");
    const auto places_at = [&](float y) {
      const Vector3f origin{0.0F, y, 0.0F};
      return std::vector<SecondaryPlace>{{origin, turn},
                                         {origin + turn.rotate(Vector3f{0.0F, 0.0F, -0.1F}), turn}};
    };
    const float a_y = 4.0F * static_cast<float>(row);
    const float b_y = a_y + 2.0F;
    const std::vector<SecondaryPlace> a_places = places_at(a_y);
    const std::vector<SecondaryPlace> b_places = places_at(b_y);
    const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 50.0F, 0.0F}});
    const std::vector<Vector3f> none(2, Vector3f{bw::math::zero_init});
    const std::vector<Vector3f> pushed{Vector3f{bw::math::zero_init}, turn.rotate(local)};
    const bw::physics::SecondaryRigResult a =
        scene->add_secondary_rig(applied_asset, a_places, collider, -1.0F);
    const bw::physics::SecondaryRigResult b =
        scene->add_secondary_rig(plain_asset, b_places, collider, -1.0F);
    std::vector<bw::physics::SecondaryBodyState> sa(2);
    std::vector<bw::physics::SecondaryBodyState> sb(2);
    require(a.ok() && b.ok() &&
                scene->drive_secondary_rig(a.id, {a_places, collider, none, -1.0F}, 1.0F / 60.0F) ==
                    PhysicsError::None &&
                scene->drive_secondary_rig(b.id, {b_places, collider, pushed, -1.0F},
                                           1.0F / 60.0F) == PhysicsError::None &&
                scene->step(1.0F / 60.0F) == PhysicsError::None &&
                scene->read_secondary_rig(a.id, sa) == PhysicsError::None &&
                scene->read_secondary_rig(b.id, sb) == PhysicsError::None,
            row, "a step");
    require(sa[1].linear.length() > 1.0e-3F, row, "the applied acceleration moves the link");
    const Vector3f apart{0.0F, b_y - a_y, 0.0F};
    require((sa[1].place.position + apart - sb[1].place.position).length() <= 1.0e-6F &&
                (sa[1].linear - sb[1].linear).length() <= 1.0e-5F &&
                (sa[1].angular - sb[1].angular).length() <= 1.0e-4F &&
                std::abs(std::abs(sa[1].place.rotation.dot(sb[1].place.rotation)) - 1.0F) <=
                    1.0e-6F,
            row, "as the same acceleration pushed by the drive");
    require(scene->remove_secondary_rig(a.id) == PhysicsError::None &&
                scene->remove_secondary_rig(b.id) == PhysicsError::None,
            row, "the rigs go");
  }
}

// A link's two swing angles in its joint (scene.hpp, contract 10): the
// rotation of its joint frame in its parent's, its twist about x taken
// off, each swing component's quarter angle from its half-angle tangent.
struct Swing {
  float y{};
  float z{};
};
Swing swing_of(std::span<const bw::physics::SecondaryBodyState> states, std::size_t k,
               const bw::physics::SecondaryBodyRecord& link) {
  const auto rotation = [](const std::array<float, 4>& q) {
    return bw::math::Quaternion4f{q[0], q[1], q[2], q[3]};
  };
  const bw::math::Quaternion4f& parent =
      states[static_cast<std::size_t>(link.parent)].place.rotation;
  const bw::math::Quaternion4f& child = states[k].place.rotation;
  const bw::math::Quaternion4f one = parent * rotation(link.frame_in_parent.rotation);
  const bw::math::Quaternion4f q = bw::math::Quaternion4f{-one.x, -one.y, -one.z, one.w} *
                                   (child * rotation(link.frame_in_child.rotation));
  const float s = std::sqrt((q.w * q.w) + (q.x * q.x));
  const float y = ((q.w * q.y) - (q.x * q.z)) / s;
  const float z = ((q.w * q.z) + (q.x * q.y)) / s;
  return {4.0F * std::atan2(y, 1.0F + s), 4.0F * std::atan2(z, 1.0F + s)};
}

// (scene.hpp, contract 10): a link pressed hard against its swing limits
// comes to rest on them as a pyramid, each swing angle at its own limit:
// pushed across its joint frame's z it turns about y alone to the limit
// about y, across y about z alone to the limit about z, and pushed between
// them to the corner where both angles stand at their limits (past the
// largest cone of those limits, and not where a pyramid of 2 atan2(S.y,
// S.w) and 2 atan2(S.z, S.w) would stop).
void secondary_swing_pyramid() {
  using bw::physics::SecondaryPlace;
  constexpr float kLimitY = 0.5F;
  constexpr float kLimitZ = 1.0F;
  constexpr float kStep = 1.0F / 60.0F;
  // A quarter of a degree: the diagonal's corner sits 2 degrees about y
  // and 0.8 about z from the other pyramid's.
  constexpr float kTolerance = 0.0044F;
  struct Row {
    float across_y;
    float across_z;
    float y;
    float z;
  };
  // A push of 400 m/s^2, against gravity's 9.8, across the frame's axes;
  // the diagonal's direction, 55 degrees from y toward z, would swing the
  // link past both limits if it were free.
  constexpr std::array kRows{Row{0.0F, 1.0F, kLimitY, 0.0F}, Row{1.0F, 0.0F, 0.0F, kLimitZ},
                             Row{0.57357644F, 0.81915204F, kLimitY, kLimitZ}};
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 8});
  bw::testing::SecondaryFixture fixture = bw::testing::secondary_fixture(1);
  fixture.bodies[1].swing_limits = {kLimitY, kLimitZ};
  const std::vector<std::byte> bytes = fixture.bytes();
  bw::physics::SecondaryAssetView asset;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok(), "the asset");
  const auto rotation = [](const std::array<float, 4>& q) {
    return bw::math::Quaternion4f{q[0], q[1], q[2], q[3]};
  };
  const bw::math::Quaternion4f frame = rotation(fixture.bodies[1].frame_in_parent.rotation);
  const std::vector<SecondaryPlace> places{{}, {Vector3f{0.0F, 0.0F, -0.1F}}};
  const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 5.0F, 0.0F}});
  for (std::size_t row = 0; row < kRows.size(); ++row) {
    const Row& r = kRows.at(row);
    const Vector3f push = (frame.rotate(Vector3f{0.0F, 1.0F, 0.0F}) * r.across_y +
                           frame.rotate(Vector3f{0.0F, 0.0F, 1.0F}) * r.across_z) *
                          400.0F;
    const std::vector<Vector3f> pushes{Vector3f{bw::math::zero_init}, push};
    const bw::physics::SecondaryRigResult rig =
        scene->add_secondary_rig(asset, places, collider, -1.0F);
    std::vector<bw::physics::SecondaryBodyState> states(2);
    for (int tick = 0; tick < 120; ++tick) {
      require(rig.ok() &&
                  scene->drive_secondary_rig(rig.id, {places, collider, pushes, -1.0F}, kStep) ==
                      PhysicsError::None &&
                  scene->step(kStep) == PhysicsError::None,
              row, "a step");
    }
    require(scene->read_secondary_rig(rig.id, states) == PhysicsError::None, row, "the read");
    const Swing swing = swing_of(states, 1, fixture.bodies[1]);
    require(std::abs(std::abs(swing.y) - r.y) <= kTolerance &&
                std::abs(std::abs(swing.z) - r.z) <= kTolerance,
            row, "each swing angle at its own limit");
    require(scene->remove_secondary_rig(rig.id) == PhysicsError::None, row, "the rig goes");
  }
}

// (scene.hpp, contract 10): the rig's floor top stands at `floor` under the
// rig wherever it is placed: a floor raised 6 cm past a hanging link lifts
// it, at the world's origin and 390 m from it. (How far a resting body may
// sink into the floor is the solver's allowance, so the two lifts are not
// compared.)
void secondary_floor_anywhere() {
  using bw::physics::SecondaryPlace;
  constexpr float kStep = 1.0F / 60.0F;
  const std::array<Vector3f, 2> origins{Vector3f{0.0F, 0.0F, 1.0F},
                                        Vector3f{-313.0F, -236.0F, 1.0F}};
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 16});
  const std::vector<std::byte> bytes = bw::testing::secondary_fixture(1).bytes();
  bw::physics::SecondaryAssetView asset;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok(), "the asset");
  const std::vector<Vector3f> none(2, Vector3f{bw::math::zero_init});
  for (std::size_t row = 0; row < origins.size(); ++row) {
    const Vector3f origin = origins.at(row);
    const std::vector<SecondaryPlace> places{{origin}, {origin + Vector3f{0.0F, 0.0F, -0.1F}}};
    const std::vector<SecondaryPlace> collider(1,
                                               SecondaryPlace{origin + Vector3f{0.0F, 5.0F, 0.0F}});
    const float hanging = origin.z - 0.1F;
    const bw::physics::SecondaryRigResult rig =
        scene->add_secondary_rig(asset, places, collider, hanging - 0.05F);
    std::vector<bw::physics::SecondaryBodyState> states(2);
    for (int tick = 1; tick <= 90; ++tick) {
      const float floor =
          hanging - 0.05F + (0.11F * static_cast<float>(std::min(tick, 30)) / 30.0F);
      require(rig.ok() &&
                  scene->drive_secondary_rig(rig.id, {places, collider, none, floor}, kStep) ==
                      PhysicsError::None &&
                  scene->step(kStep) == PhysicsError::None,
              row, "a step");
    }
    require(scene->read_secondary_rig(rig.id, states) == PhysicsError::None, row, "the read");
    require(states[1].place.position.z - hanging > 0.03F, row, "the floor lifts the link");
    require(scene->remove_secondary_rig(rig.id) == PhysicsError::None, row, "the rig goes");
  }
}

// (scene.hpp, contract 10): a rig reset while it moves, its links swinging
// against their limits and the next step's drive already given (its roots
// moving and its links pushed), steps on from the reset as a rig made at
// rest there: the reset leaves none of that drive's push or motion behind.
void secondary_reset_while_moving() {
  using bw::physics::SecondaryPlace;
  constexpr float kStep = 1.0F / 60.0F;
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto moved = bw::physics::Scene::create(*backend, {16, 64, 256, 8});
  const std::vector<std::byte> bytes = bw::testing::secondary_fixture(2).bytes();
  bw::physics::SecondaryAssetView asset;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok(), "the asset");
  const auto places_at = [](const Vector3f& origin) {
    return std::vector<SecondaryPlace>{
        {origin}, {origin + Vector3f{0.0F, 0.0F, -0.1F}}, {origin + Vector3f{0.0F, 0.0F, -0.2F}}};
  };
  const Vector3f there{40.0F, -30.0F, 2.0F};
  const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 5.0F, 0.0F}});
  const std::vector<SecondaryPlace> collider_there(
      1, SecondaryPlace{there + Vector3f{0.0F, 5.0F, 0.0F}});
  const std::vector<Vector3f> pushed{Vector3f{bw::math::zero_init}, Vector3f{0.0F, 300.0F, 0.0F},
                                     Vector3f{0.0F, 300.0F, 0.0F}};
  const std::vector<Vector3f> none(3, Vector3f{bw::math::zero_init});
  const bw::physics::SecondaryRigResult a =
      moved->add_secondary_rig(asset, places_at(Vector3f{bw::math::zero_init}), collider, -1.0F);
  for (int tick = 1; tick <= 20; ++tick) {
    const std::vector<SecondaryPlace> places =
        places_at(Vector3f{3.0F * kStep * static_cast<float>(tick), 0.0F, 0.0F});
    require(a.ok() &&
                moved->drive_secondary_rig(a.id, {places, collider, pushed, -1.0F}, kStep) ==
                    PhysicsError::None &&
                moved->step(kStep) == PhysicsError::None,
            "a moving step");
  }
  const std::vector<SecondaryPlace> rest = places_at(there);
  require(moved->drive_secondary_rig(
              a.id,
              {places_at(Vector3f{3.0F * kStep * 21.0F, 0.0F, 0.0F}), collider, pushed, -1.0F},
              kStep) == PhysicsError::None &&
              moved->reset_secondary_rig(a.id, {rest, collider_there, none, there.z - 1.0F}) ==
                  PhysicsError::None,
          "the drive and the reset");
  const auto fresh = bw::physics::Scene::create(*backend, {16, 64, 256, 8});
  const bw::physics::SecondaryRigResult b =
      fresh->add_secondary_rig(asset, rest, collider_there, there.z - 1.0F);
  std::vector<bw::physics::SecondaryBodyState> sa(3);
  std::vector<bw::physics::SecondaryBodyState> sb(3);
  for (int tick = 1; tick <= 30; ++tick) {
    const bw::physics::SecondaryDrive drive{rest, collider_there, none, there.z - 1.0F};
    require(b.ok() && moved->drive_secondary_rig(a.id, drive, kStep) == PhysicsError::None &&
                fresh->drive_secondary_rig(b.id, drive, kStep) == PhysicsError::None &&
                moved->step(kStep) == PhysicsError::None &&
                fresh->step(kStep) == PhysicsError::None &&
                moved->read_secondary_rig(a.id, sa) == PhysicsError::None &&
                fresh->read_secondary_rig(b.id, sb) == PhysicsError::None,
            static_cast<std::size_t>(tick), "a step after the reset");
    for (std::size_t k = 1; k < 3U; ++k) {
      require((sa[k].place.position - sb[k].place.position).length() <= 1.0e-5F &&
                  (sa[k].linear - sb[k].linear).length() <= 1.0e-4F &&
                  (sa[k].angular - sb[k].angular).length() <= 1.0e-3F,
              static_cast<std::size_t>(tick), "as a rig made at rest there");
    }
  }
}

// T6 (scene.hpp, 12; secondary_motion.hpp, 7): the rig's and the bridge's runtime options.
void secondary_runtime_options() {
  using bw::physics::SecondaryPlace;
  constexpr PhysicsError kOk = PhysicsError::None;
  const bw::testing::player::Fixture& f = bw::testing::player::fixture();
  bw::testing::SecondaryFixture s = bw::testing::secondary_fixture(1);
  s.header.skeleton_names_hash = f.skeleton.names_hash;
  s.strings = "bone7";
  s.collider.name_length = 5;
  s.header.linear_velocity_scale = s.header.linear_acceleration_scale = {1.0F, 1.0F, 1.0F};
  const std::vector<std::byte> bytes = s.bytes();
  bw::physics::SecondaryAssetView asset;
  bw::animation::SecondaryMotion motion;
  require(bw::physics::decode_secondary_asset(bytes, asset).ok() &&
              bw::animation::SecondaryMotion::bind(f.skeleton, asset, motion).ok(),
          "the asset binds");
  const std::unique_ptr<bw::physics::Backend> backend = started();
  const auto scene = bw::physics::Scene::create(*backend, {16, 64, 256, 8});
  const auto side = bw::math::Quaternion4f::from_axis_angle(Vector3f{0.0F, 1.0F, 0.0F}, 1.5707964F);
  const std::vector<SecondaryPlace> places{{Vector3f{bw::math::zero_init}, side},
                                           {side.rotate(Vector3f{0.0F, 0.0F, -0.1F}), side}};
  const std::vector<SecondaryPlace> collider(1, SecondaryPlace{Vector3f{0.0F, 5.0F, 0.0F}});
  const std::vector<Vector3f> push{Vector3f{bw::math::zero_init}, Vector3f{0.0F, 5.0F, 0.0F}};
  const auto rig = scene->add_secondary_rig(asset, places, collider, -1.0F);
  std::vector<bw::physics::SecondaryBodyState> after(2);
  const auto run = [&](const std::vector<Vector3f>& pushes, int steps, bool on, float scale) {
    for (int k = 0; k < steps; ++k) {
      require(rig.ok() && scene->set_secondary_rig_options(rig.id, {on, scale}) == kOk &&
                  scene->drive_secondary_rig(rig.id, {places, collider, pushes, -1.0F}, 0.02F) ==
                      kOk &&
                  scene->step(0.02F) == kOk && scene->read_secondary_rig(rig.id, after) == kOk,
              "a step");
    }
  };
  for (const float scale : {0.0F, 1.0F}) {
    run(push, 5, true, scale);
    require(after[1].linear.y > 1.0e-3F && (after[1].linear.z < -1.0e-2F) == (scale > 0.0F),
            "held out level and pushed along y: gravity by its scale, the push kept");
  }
  const std::vector<bw::physics::SecondaryBodyState> before = after;
  run(push, 5, false, 0.0F);
  require(after[1].place.position == before[1].place.position &&
              after[1].linear == before[1].linear && after[1].angular == before[1].angular,
          "a rig off is not stepped");
  run({Vector3f{bw::math::zero_init}, Vector3f{bw::math::zero_init}}, 1, true, 0.0F);
  require(after[1].linear.y <= before[1].linear.y, "on again: no push from the drives while off");
  std::array<float, 12> at{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  for (const float x : {0.5F, 1.0F, 1.5F}) {
    motion.set_component_acceleration_enabled(x > 1.0F);
    at[3] = x;
    const auto d = motion.drive(f.skeleton.bind, f.skeleton.bind, at, 0.5F, {});
    require(d.space_from.position.x == x - 0.5F && d.space_to.position.x == x &&
                motion.pushes()[1].space.x == (x > 1.0F ? -1.0F : 0.0F),
            "off: no space push, the carry kept; on: -V v, no stale acceleration");
  }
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
    Scenario{"secondary_kinematic_dynamic_reset", &secondary_kinematic_dynamic_reset},
    Scenario{"secondary_instance_isolation", &secondary_instance_isolation},
    Scenario{"secondary_parent_excitation", &secondary_parent_excitation},
    Scenario{"secondary_applied_force", &secondary_applied_force},
    Scenario{"secondary_swing_pyramid", &secondary_swing_pyramid},
    Scenario{"secondary_floor_anywhere", &secondary_floor_anywhere},
    Scenario{"secondary_reset_while_moving", &secondary_reset_while_moving},
    Scenario{"secondary_runtime_options", &secondary_runtime_options},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }
