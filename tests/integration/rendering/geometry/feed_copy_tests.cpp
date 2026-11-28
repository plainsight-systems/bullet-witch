// Integration test: bw/rendering/geometry/skinned_instances.hpp on this
// Mac's Metal device with the build's skinning kernel. Fixture B
// (bw/testing/feed_fixture.hpp) is encoded with the converter's encoders,
// decoded and uploaded, registered as one placed mesh, and its copy of
// stream 0 is read back through the frame graph after each frame.
//
// Argument after the scenario name: the Metal artifact directory.
#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/compiled_frame.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/graph/executor.hpp"
#include "bw/rendering/graph/schedule_policy.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/testing/feed_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace geometry = bw::geometry;
namespace graph = bw::graph;
namespace rhi = bw::rhi;
namespace feed = bw::testing::feed;
using bw::testing::require;
using Vec3 = std::array<float, 3>;
using Rows = std::array<float, geometry::kBoneTransformFloats>;

struct Arguments {
  fs::path shaders{};
};

template <class T, class E> T take(rhi::Result<T, E> result, std::string_view what) {
  if (!result.ok()) {
    throw std::runtime_error(std::string(what) + " failed: " + std::string(result.detail()));
  }
  return std::move(result.value());
}

Vec3 normalized(const Vec3& v) {
  const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  return {v[0] / length, v[1] / length, v[2] / length};
}
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 decoded(const std::array<std::int16_t, 4>& s) {
  const auto unit = [](std::int16_t c) {
    return std::max(-1.0F, static_cast<float>(c) / 32767.0F);
  };
  return {unit(s[0]), unit(s[1]), unit(s[2])};
}
// Rows applied to a point (w 1) or a direction (w 0).
Vec3 apply(const Rows& m, const Vec3& v, float w) {
  return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3] * w,
          m[4] * v[0] + m[5] * v[1] + m[6] * v[2] + m[7] * w,
          m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11] * w};
}

// One vertex of the copy as skinned_instances.hpp, contract 5 states it.
struct Expected {
  Vec3 position{};
  Vec3 normal{};
  Vec3 tangent{};
};

// The weight run_frame gives "frown" for a weight of "smile".
float frown_of(float smile) { return 0.5F * smile; }

// The vertex under `bones` (one transform per skeleton bone) with the
// target "smile" at weight `smile` and "frown" at frown_of(smile), each
// target's position and normal delta times its weight added: the group is
// shaped, so its normal is normalize(n + d_n) and its tangent made
// orthogonal to it; a weighted vertex blends the transforms its draw's map
// names by its weights over 255, not renormalized.
Expected expect(std::uint32_t v, const std::array<Rows, feed::kBones>& bones, float smile = 0.0F) {
  feed::Vertex vertex = feed::vertices()[v];
  Vec3 n = decoded(vertex.normal);
  const std::array<float, 2> weights{smile, frown_of(smile)};
  for (std::size_t t = 0; t < weights.size(); ++t) {
    const feed::Delta d = feed::delta(t, v);
    for (std::size_t a = 0; a < 3; ++a) {
      vertex.position[a] += weights[t] * d.position[a];
      n[a] += weights[t] * d.normal[a];
    }
  }
  n = normalized(n);
  const Vec3 t0 = decoded(vertex.tangent);
  const float along = dot(t0, n);
  const Vec3 t = normalized({t0[0] - n[0] * along, t0[1] - n[1] * along, t0[2] - n[2] * along});
  if (v >= 4U) {
    return {vertex.position, n, t};
  }
  Rows blend{};
  const std::array<std::uint32_t, 2> map{0, 1};
  for (std::size_t i = 0; i < 4; ++i) {
    const float w = static_cast<float>(vertex.weights[i]) / 255.0F;
    for (std::size_t k = 0; k < blend.size(); ++k) {
      blend[k] += w * bones[map[vertex.slots[i]]][k];
    }
  }
  return {apply(blend, vertex.position, 1.0F), normalized(apply(blend, n, 0.0F)),
          normalized(apply(blend, t, 0.0F))};
}

struct Scene {
  std::vector<std::byte> mesh_bytes{};
  std::vector<std::byte> shape_bytes{};
  geometry::MeshAssetView mesh{};
  geometry::MorphTargetsView shapes{};
  geometry::MeshResources resources{};
  geometry::SkinnedInstances instances{};
  geometry::SkinnedInstanceId id{};
};

// Fixture B, or `data` in its place, registered `placed` times, each with
// `particles` cloth particles; s.id is the last.
void build(rhi::Device& device, const Arguments& args, Scene& s,
           const bw::content_converter::MeshAssetData& data = feed::mesh(),
           std::uint32_t particles = 0, std::uint32_t placed = 1) {
  bw::content_converter::EncodeFailure encoded{};
  s.mesh_bytes = bw::content_converter::encode_mesh_asset(data, encoded);
  require(encoded.ok(), "fixture B's mesh encodes");
  s.shape_bytes = bw::content_converter::encode_morph_targets(feed::shapes(), encoded);
  require(encoded.ok(), "fixture B's morph set encodes");
  require(geometry::decode_mesh_asset(s.mesh_bytes, s.mesh).error == geometry::MeshAssetError::None,
          "the mesh decodes");
  require(geometry::decode_morph_targets(s.shape_bytes, s.shapes).error ==
              geometry::MorphTargetsError::None,
          "the morph set decodes");
  require(geometry::create_mesh_resources(device, s.mesh, "fixture B", s.resources).ok(),
          "the mesh's resources");
  geometry::FeedCapacity capacity{};
  capacity.placed_meshes = placed;
  capacity.bone_transforms = 2U * feed::kBones * placed;
  capacity.boxes =
      2U * static_cast<std::uint32_t>(data.draws.size() + data.clusters.size()) * placed;
  capacity.copy_bytes = std::uint64_t{1024} * placed;
  capacity.delta_bytes = std::uint64_t{1024} * placed;
  capacity.cloth_particles = particles * placed;
  const geometry::FeedFailure created =
      geometry::create_skinned_instances(device, args.shaders, capacity, s.instances);
  require(created.ok(), "create_skinned_instances: " + created.detail);
  const std::array<geometry::MorphTargetsView, 1> sets{s.shapes};
  geometry::SkinnedMeshDescription description{};
  description.mesh = &s.mesh;
  description.resources = &s.resources;
  description.morph_sets = sets;
  description.bone_count = feed::kBones;
  description.cloth_particle_count = particles;
  description.debug_name = "fixture B";
  for (std::uint32_t k = 0; k < placed; ++k) {
    const geometry::FeedFailure added =
        geometry::add_skinned_instance(s.instances, device, description, s.id);
    require(added.ok(), "add_skinned_instance: error " +
                            std::to_string(static_cast<unsigned>(added.error)) + " " +
                            added.detail);
  }
}

// One frame with `pose` set when given; what it declared, and the copy
// read back.
struct Frame {
  geometry::FeedFrame declared{};
  std::vector<std::byte> copy{};
  std::vector<std::byte> boxes{};
};

// `smile` < 0 sets no tracks this frame; `particles`, when given, are set
// as the frame's cloth; the copy read back is group `group`'s.
Frame run_frame(rhi::Device& device, Scene& s, const std::vector<float>* pose, float smile = -1.0F,
                const std::vector<float>* particles = nullptr, std::uint32_t group = 0) {
  geometry::begin_feed_frame(s.instances);
  if (pose != nullptr) {
    require(geometry::set_pose(s.instances, s.id, *pose).ok(), "set_pose");
  }
  if (particles != nullptr) {
    require(geometry::set_cloth(s.instances, s.id, *particles).ok(), "set_cloth");
  }
  if (smile >= 0.0F) {
    const std::array<std::string_view, 3> names{"other", "smile", "frown"};
    const std::array<float, 3> values{1.0F, smile, frown_of(smile)};
    require(geometry::set_tracks(s.instances, s.id, names, values).ok(), "set_tracks");
  }
  graph::FrameGraph frame_graph;
  Frame out{};
  const geometry::FeedFailure declared =
      geometry::declare_feed_frame(s.instances, device, frame_graph, out.declared);
  require(declared.ok(), "declare_feed_frame: " + declared.detail);
  const geometry::CopyRange range = geometry::copy_range(s.instances, s.id, group);
  require(range.buffer != nullptr && range.size == std::uint64_t{feed::kVertices} * feed::kStride0,
          "the group's copy is a range of stream 0's size");
  const std::uint64_t bytes = range.buffer->description().size;
  const std::uint64_t box_bytes =
      frame_graph.imported_buffer(out.declared.boxes)->buffer->description().size;
  const rhi::Ref<rhi::StagingBuffer> staging =
      take(device.create_staging_buffer(bytes + box_bytes, "copy"), "staging");
  const rhi::Ref<rhi::GpuFence> fence = take(device.create_fence("copy"), "fence");
  frame_graph.mark_readback(out.declared.copies, graph::ReadBack{staging.get(), fence.get(), 0});
  frame_graph.mark_readback(out.declared.boxes, graph::ReadBack{staging.get(), fence.get(), bytes});
  graph::CompiledFrame compiled;
  require(frame_graph
              .compile(*graph::schedule_policy_for(rhi::BackendKind::Metal), device.capabilities(),
                       compiled)
              .ok(),
          "the graph compiles");
  rhi::CommandList list;
  require(graph::execute(compiled, frame_graph, device, list).ok(), "the graph executes");
  require(device.execute(list).ok(), "execute");
  const rhi::EndFrameResult ended = device.end_frame();
  const rhi::StagingLock lock =
      take(device.lock_staging(*staging, *fence, rhi::WaitPolicy::Block), "lock_staging");
  require(!ended.gpu_fault, "no GPU fault");
  const auto first = lock.bytes.begin() + static_cast<std::ptrdiff_t>(range.offset);
  out.copy.assign(first, first + static_cast<std::ptrdiff_t>(range.size));
  out.boxes.assign(lock.bytes.begin() + static_cast<std::ptrdiff_t>(bytes), lock.bytes.end());
  require(device.unlock_staging(*staging) == rhi::StagingError::None, "unlock_staging");
  return out;
}

bool near(float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; }

// Vertex v of the copy against `want`: the position within 1e-4, normal
// and tangent components the nearest of 32767 times the value, one step
// either way, and their fourth components as stored.
void require_vertex(const std::vector<std::byte>& copy, std::uint32_t v, const Expected& want,
                    std::string_view what) {
  const std::byte* at = copy.data() + (std::size_t{v} * feed::kStride0);
  Vec3 position{};
  std::array<std::int16_t, 4> normal{};
  std::array<std::int16_t, 4> tangent{};
  std::memcpy(position.data(), at, 12);
  std::memcpy(normal.data(), at + 12, 8);
  std::memcpy(tangent.data(), at + 20, 8);
  bool same = true;
  for (std::size_t k = 0; k < 3; ++k) {
    same = same && near(position[k], want.position[k], 1e-4F) &&
           std::abs(normal[k] - feed::snorm(want.normal[k])) <= 1 &&
           std::abs(tangent[k] - feed::snorm(want.tangent[k])) <= 1;
  }
  const feed::Vertex stored = feed::vertices()[v];
  same = same && normal[3] == stored.normal[3] && tangent[3] == stored.tangent[3];
  require(same, v, std::string(what) + ": the vertex is contract 5's");
}

// The copy's vertices against `bones` (contract 5).
void require_copy(const std::vector<std::byte>& copy, const std::array<Rows, feed::kBones>& bones,
                  std::string_view what, float smile = 0.0F) {
  for (std::uint32_t v = 0; v < feed::kVertices; ++v) {
    require_vertex(copy, v, expect(v, bones, smile), what);
  }
}

// (skinned_instances.hpp, contracts 2, 4b, 4c, 5 and 9; deformation_shaders
// .hpp, contract 1): the first frame dispatches a placed mesh with no pose
// and its bones read the identity; a frame that sets a pose dispatches it
// under the pose; a frame with neither declares no dispatch and the copy
// stays. The bone-bound draw is copied with no bone applied.
void skinning_copy(const Arguments& args) {
  rhi::DeviceDescription description{};
  description.backend = rhi::BackendKind::Metal;
  description.miss_policy = rhi::PipelineMissPolicy::CreateOnMiss;
  const std::unique_ptr<rhi::Device> device = take(rhi::Device::create(description), "device");
  Scene s;
  build(*device, args, s);

  constexpr Rows kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  const Frame first = run_frame(*device, s, nullptr);
  require(first.declared.dispatched_meshes == 1U && first.declared.skin_dispatches == 2U,
          "a placed mesh not dispatched before is dispatched, one dispatch a draw");
  require_copy(first.copy, {kIdentity, kIdentity}, "a new range");

  // Bone 0: a quarter turn about z, then (1, 2, 3); bone 1: a quarter turn
  // about x, then (0, 0, 5).
  const std::array<Rows, feed::kBones> bones{Rows{0, -1, 0, 1, 1, 0, 0, 2, 0, 0, 1, 3},
                                             Rows{1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 5}};
  std::vector<float> pose(bones[0].begin(), bones[0].end());
  pose.insert(pose.end(), bones[1].begin(), bones[1].end());
  const Frame posed = run_frame(*device, s, &pose);
  require(posed.declared.dispatched_meshes == 1U && posed.declared.pose_uploads == 1U,
          "a frame that sets the pose uploads it and dispatches the placed mesh");
  require_copy(posed.copy, bones, "a pose");

  const Frame still = run_frame(*device, s, nullptr);
  require(still.declared.dispatched_meshes == 0U && still.declared.skin_dispatches == 0U &&
              still.declared.pose_uploads == 0U,
          "a frame with no pose declares no dispatch");
  require(still.copy == posed.copy, "the copy stays that of the last dispatch");
}

// The box at `index` of the read-back box buffer, minimum then maximum.
std::array<float, 6> box_at(const Frame& frame, std::uint32_t index) {
  std::array<float, 6> box{};
  std::memcpy(box.data(), frame.boxes.data() + (std::size_t{index} * sizeof(box)), sizeof(box));
  return box;
}

// (skinned_instances.hpp, contracts 3, 4a, 4b, 6 and 7; deformation_shaders
// .hpp, contract 2): each row is one frame with "smile" set to its weight
// and "frown" to half of it (none when negative) and the pose set or not.
// A shape dispatch is declared only when the binding differs from the last
// dispatch's, and once more when the targets stop; the copy holds the
// shaped vertex, both targets' deltas, which differ by vertex, summed with
// their normal deltas; the weighted draw's cluster box and draw box are
// the minimum and maximum of the copy's positions (cluster 0 names
// vertices 0 to 3), and its previous pair names the other slot, which
// holds the last dispatch's boxes, in a frame of a dispatch after the
// first and equals the current pair in every other frame; the bone-bound
// draw has no box.
void shapes_and_boxes(const Arguments& args) {
  rhi::DeviceDescription description{};
  description.backend = rhi::BackendKind::Metal;
  description.miss_policy = rhi::PipelineMissPolicy::CreateOnMiss;
  const std::unique_ptr<rhi::Device> device = take(rhi::Device::create(description), "device");
  Scene s;
  build(*device, args, s);
  constexpr Rows kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  const std::array<Rows, feed::kBones> moved{Rows{1, 0, 0, 3, 0, 1, 0, 0, 0, 0, 1, 0},
                                             Rows{1, 0, 0, 3, 0, 1, 0, 0, 0, 0, 1, 0}};
  std::vector<float> pose(moved[0].begin(), moved[0].end());
  pose.insert(pose.end(), moved[1].begin(), moved[1].end());
  struct Row {
    float smile;
    bool posed;
    std::uint32_t shapes;
    std::uint32_t dispatched;
    float copy_smile;
  };
  constexpr std::array<Row, 5> kRows{{{1.0F, false, 1, 1, 1.0F},
                                      {1.0F, false, 0, 0, 1.0F},
                                      {0.5F, true, 1, 1, 0.5F},
                                      {0.0F, false, 1, 1, 0.0F},
                                      {-1.0F, false, 0, 0, 0.0F}}};
  std::array<float, 6> last_want{};
  for (std::size_t r = 0; r < kRows.size(); ++r) {
    const Row& row = kRows[r];
    const Frame frame = run_frame(*device, s, row.posed ? &pose : nullptr, row.smile);
    require(frame.declared.shape_dispatches == row.shapes &&
                frame.declared.dispatched_meshes == row.dispatched,
            r, "the shape dispatch and the placed mesh's dispatch as declared");
    const std::array<Rows, feed::kBones>& bones =
        r >= 2U ? moved : std::array{kIdentity, kIdentity};
    require_copy(frame.copy, bones, "row " + std::to_string(r), row.copy_smile);
    const geometry::DrawDeformation weighted = geometry::draw_deformation(s.instances, s.id, 0);
    const geometry::DrawDeformation bound = geometry::draw_deformation(s.instances, s.id, 1);
    require(bound.box_current == geometry::kNoDeformation &&
                bound.cluster_box_current == geometry::kNoDeformation,
            r, "a bone-bound draw has no feed box");
    std::array<float, 6> want{1e30F, 1e30F, 1e30F, -1e30F, -1e30F, -1e30F};
    for (std::uint32_t v = 0; v < 4U; ++v) {
      const Vec3 p = expect(v, bones, row.copy_smile).position;
      for (std::size_t a = 0; a < 3; ++a) {
        want[a] = std::min(want[a], p[a]);
        want[a + 3] = std::max(want[a + 3], p[a]);
      }
    }
    const std::array<float, 6> cluster = box_at(frame, weighted.cluster_box_current + 0U);
    const std::array<float, 6> drawn = box_at(frame, weighted.box_current);
    for (std::size_t k = 0; k < want.size(); ++k) {
      require(near(cluster[k], want[k], 1e-4F) && near(drawn[k], want[k], 1e-4F), r,
              "the cluster's and the draw's box are the copy's minimum and maximum");
    }
    if (r > 0U && row.dispatched == 1U) {
      require(weighted.box_previous != weighted.box_current &&
                  weighted.cluster_box_previous != weighted.cluster_box_current,
              r, "a dispatch after the first: the previous pair names the other slot");
      const std::array<float, 6> previous = box_at(frame, weighted.box_previous);
      const std::array<float, 6> previous_cluster =
          box_at(frame, weighted.cluster_box_previous + 0U);
      for (std::size_t k = 0; k < want.size(); ++k) {
        require(near(previous[k], last_want[k], 1e-4F) &&
                    near(previous_cluster[k], last_want[k], 1e-4F),
                r, "the other slot holds the last dispatch's boxes");
      }
    } else {
      require(weighted.box_previous == weighted.box_current &&
                  weighted.cluster_box_previous == weighted.cluster_box_current,
              r, "no dispatch after the first: the previous pair is the current one");
    }
    last_want = want;
  }
}

// Vertex v of an unshaped copy of fixture B's group under `bones`: as
// expect() with no shape step, so the tangent is not made orthogonal.
Expected expect_unshaped(std::uint32_t v, const std::array<Rows, feed::kBones>& bones) {
  const feed::Vertex vertex = feed::vertices()[v];
  const Vec3 n = decoded(vertex.normal);
  const Vec3 t = decoded(vertex.tangent);
  if (v >= 4U) {
    return {vertex.position, n, t};
  }
  Rows blend{};
  const std::array<std::uint32_t, 2> map{0, 1};
  for (std::size_t i = 0; i < 4; ++i) {
    const float w = static_cast<float>(vertex.weights[i]) / 255.0F;
    for (std::size_t k = 0; k < blend.size(); ++k) {
      blend[k] += w * bones[map[vertex.slots[i]]][k];
    }
  }
  return {apply(blend, vertex.position, 1.0F), normalized(apply(blend, n, 0.0F)),
          normalized(apply(blend, t, 0.0F))};
}

// (skinned_instances.hpp, contracts 2, 3, 4b and 5; deformation_shaders
// .hpp, contract 3a): fixture B with a second group, an unshaped copy of the
// first with its own two draws, both groups bound, registered twice with
// three particles each. The second placed mesh's particles start at 3 and
// its second group's binding records at 7, after the first group's, which
// are all blend 1. In the second group vertex 0 has blend 0, vertex 1 blend
// 0.25, the others blend 1 and a record of zeros, as the converter writes
// outside the garment. Before the first set_cloth every vertex is skinned; a
// frame that sets a pose and the cloth on the second placed mesh dispatches
// it, vertex 0 takes the simulated place and the normalized differences of
// the tips' places from it, and vertex 1, skinned by the pose first, three
// quarters of the way there, not normalized again. Alone catches the
// particle or binding offset dropped, or the bones left off a bound vertex.
void cloth_blend(const Arguments& args) {
  rhi::DeviceDescription description{};
  description.backend = rhi::BackendKind::Metal;
  description.miss_policy = rhi::PipelineMissPolicy::CreateOnMiss;
  const std::unique_ptr<rhi::Device> device = take(rhi::Device::create(description), "device");
  bw::content_converter::MeshAssetData data = feed::mesh();
  bw::content_converter::MeshGroupData second = data.groups[0];
  second.first_draw = 2;
  second.morph_set = geometry::kNoMorphSet;
  data.groups.push_back(second);
  data.draws.push_back(data.draws[0]);
  data.draws.push_back(data.draws[1]);
  data.clusters.push_back(data.clusters[0]);
  data.clusters.push_back(data.clusters[1]);
  data.clusters[2].draw = 2;
  data.clusters[3].draw = 3;
  data.levels[0].cluster_count = 4;
  data.groups[0].cloth_binding.resize(feed::kVertices);
  for (geometry::MeshClothBindingRecord& r : data.groups[0].cloth_binding) {
    r.blend = 1.0F;
  }
  std::vector<geometry::MeshClothBindingRecord>& bound = data.groups[1].cloth_binding;
  bound.resize(feed::kVertices);
  bound[0] = {{0, 1, 2}, {0.2F, 0.3F, 0.5F}, 0.1F,  {0.5F, 0.25F, 0.25F},
              0.3F,      {0.1F, 0.6F, 0.3F}, -0.2F, 0.0F};
  bound[1] = {{2, 0, 1}, {0.6F, 0.2F, 0.2F}, -0.05F, {0.3F, 0.3F, 0.4F},
              0.2F,      {0.7F, 0.1F, 0.2F}, 0.15F,  0.25F};
  for (std::uint32_t v = 2; v < feed::kVertices; ++v) {
    bound[v].blend = 1.0F;
  }
  Scene s;
  build(*device, args, s, data, 3, 2);
  constexpr Rows kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  const std::array<Rows, feed::kBones> rest{kIdentity, kIdentity};
  const Frame first = run_frame(*device, s, nullptr, -1.0F, nullptr, 1);
  for (std::uint32_t v = 0; v < feed::kVertices; ++v) {
    require_vertex(first.copy, v, expect_unshaped(v, rest), "before the first set_cloth");
  }

  // Bone 0: a quarter turn about z, then (1, 2, 3); bone 1: a quarter turn
  // about x, then (0, 0, 5).
  const std::array<Rows, feed::kBones> bones{Rows{0, -1, 0, 1, 1, 0, 0, 2, 0, 0, 1, 3},
                                             Rows{1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 5}};
  std::vector<float> pose(bones[0].begin(), bones[0].end());
  pose.insert(pose.end(), bones[1].begin(), bones[1].end());
  const std::array<Vec3, 3> p{Vec3{0, 0, 2}, Vec3{1, 0, 2}, Vec3{0, 1, 2.5F}};
  const std::array<Vec3, 3> n{Vec3{0, 0, 1}, Vec3{0.6F, 0, 0.8F}, Vec3{0, 0.8F, 0.6F}};
  std::vector<float> particles;
  for (std::size_t i = 0; i < 3; ++i) {
    particles.insert(particles.end(), {p[i][0], p[i][1], p[i][2], n[i][0], n[i][1], n[i][2]});
  }
  const Frame frame = run_frame(*device, s, &pose, -1.0F, &particles, 1);
  require(frame.declared.dispatched_meshes == 1U && frame.declared.cloth_uploads == 1U,
          "a frame that sets the cloth uploads it and dispatches the placed mesh");
  for (std::uint32_t v = 0; v < feed::kVertices; ++v) {
    Expected want = expect_unshaped(v, bones);
    const geometry::MeshClothBindingRecord& r = bound[v];
    if (r.blend >= 1.0F) {
      require_vertex(frame.copy, v, want, "a blend of 1 leaves the skinned vertex");
      continue;
    }
    const auto place = [&](const std::array<float, 3>& b, float d) {
      Vec3 out{};
      for (std::size_t i = 0; i < 3; ++i) {
        for (std::size_t a = 0; a < 3; ++a) {
          out[a] += b[i] * (p[r.particles[i]][a] + n[r.particles[i]][a] * d);
        }
      }
      return out;
    };
    const Vec3 sim = place(r.position_barycentrics, r.position_distance);
    const auto tip = [&](const Vec3& t) {
      return normalized({t[0] - sim[0], t[1] - sim[1], t[2] - sim[2]});
    };
    const std::array<Vec3, 3> simulated{sim, tip(place(r.normal_barycentrics, r.normal_distance)),
                                        tip(place(r.tangent_barycentrics, r.tangent_distance))};
    std::array<Vec3*, 3> skinned{&want.position, &want.normal, &want.tangent};
    for (std::size_t k = 0; k < 3; ++k) {
      for (std::size_t a = 0; a < 3; ++a) {
        (*skinned[k])[a] += (1.0F - r.blend) * (simulated[k][a] - (*skinned[k])[a]);
      }
    }
    require_vertex(frame.copy, v, want, "the cloth blended");
  }
  require(run_frame(*device, s, nullptr, -1.0F, nullptr, 1).declared.dispatched_meshes == 0U,
          "a frame with neither pose nor cloth declares no dispatch");
}

constexpr std::array<bw::testing::Scenario<Arguments>, 3> kScenarios{{
    {"skinning_copy", skinning_copy},
    {"shapes_and_boxes", shapes_and_boxes},
    {"cloth_blend", cloth_blend},
}};

} // namespace

int main(int argc, char** argv) {
  return bw::testing::run_scenario(argc, argv, kScenarios, "<metal artifact directory>",
                                   [](std::span<char* const> rest, Arguments& out) {
                                     if (rest.size() != 1U) {
                                       return false;
                                     }
                                     out.shaders = rest[0];
                                     return true;
                                   });
}
