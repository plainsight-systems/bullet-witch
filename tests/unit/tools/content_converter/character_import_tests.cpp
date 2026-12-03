// Unit test: public contracts of bw/content_converter/character_import.hpp;
// each scenario names the declaration it asserts. The exported files are
// built in memory (bw/testing/glb_fixture.hpp); BC7 and BC5 blocks are read
// back with the vendored reference decoders, which the test links.
#include "bw/animation/clip_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/character_import.hpp"
#include "bw/content_converter/curve_clip.hpp"
#include "bw/content_converter/exported_rig.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/texture_asset.hpp"
#include "bw/testing/glb_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace g = bw::geometry;
namespace glb = bw::testing::glb;
using bw::testing::require;
using Bytes = std::vector<std::byte>;

// The game-frame tangent frame of draw 0's vertices and its export: the
// export is the game's data mirrored in x.
constexpr std::array<float, 3> kGameTangent{0.6F, 0.8F, 0.0F};
constexpr std::array<float, 3> kGameNormal{0.0F, 0.0F, 1.0F};
std::array<float, 3> mirrored(const std::array<float, 3>& v) { return {-v[0], v[1], v[2]}; }
std::array<double, 3> cross(const std::array<double, 3>& a, const std::array<double, 3>& b) {
  return {(a[1] * b[2]) - (a[2] * b[1]), (a[2] * b[0]) - (a[0] * b[2]),
          (a[0] * b[1]) - (a[1] * b[0])};
}

// Bones in the clip table's order: root, spine, head, tail; the skin lists
// them head, root, spine, tail. Draw 2 comes first in the file; draw 1 is
// a hidden record with no primitive. Draw 0 weights head and root on its
// first vertex, root alone on its second, spine and root on its third,
// with a zero weight on tail and on a repeated joint; draw 2 is tail's
// alone and has no TANGENT although its record has a normal map.
glb::Model fixture_model() {
  glb::Model model;
  model.joints = {
      {"head",
       2,
       {0.0F, 0.5F, 0.0F},
       {0.0F, 0.0F, 0.0F, 1.0F},
       {1.0F, 2.0F, 1.0F},
       {1, 0, 0, 0, 0.25F, 1, 0, 0, 0, 0, 1, 0, 0, -1.5F, 0, 1}},
      {"root", -1, {}, {0.0F, 0.0F, 0.0F, 1.0F}, {1.0F, 1.0F, 1.0F}, {}},
      {"spine", 1, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 0.6F, 0.8F}, {1.0F, 1.0F, 1.0F}, {}},
      {"tail", 1, {0.0F, 0.2F, -0.3F}, {0.0F, 0.0F, 0.0F, 1.0F}, {1.0F, 1.0F, 1.0F}, {}},
  };
  model.joints[1].inverse_bind = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  model.joints[2].inverse_bind = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1};
  model.joints[3].inverse_bind = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -0.2F, 0.3F, 1};
  const std::vector<std::uint8_t> white(std::size_t{64}, 255);
  model.images = {glb::png_rgba(4, 4, white), glb::png_rgba(4, 4, white)};

  glb::Primitive draw2;
  draw2.material = "MI_X_draw_02";
  draw2.base_image = 0;
  draw2.normal_image = 1;
  for (const auto& [p, uv] : std::array<std::pair<std::array<float, 3>, std::array<float, 2>>, 3>{
           {{{0, 0, 0}, {0, 0}}, {{1, 0, 0}, {1, 0}}, {{0, 1, 0}, {0, 1}}}}) {
    glb::Vertex v;
    v.position = p;
    v.uv = uv;
    v.joints = {3, 0, 0, 0};
    // A stored tangent, not of unit length, kept as carried.
    v.stored_tangent = {-0.5F, 0.0F, 0.0F};
    draw2.vertices.push_back(v);
  }
  draw2.indices = {0, 1, 2};

  glb::Primitive draw0;
  draw0.material = "MI_X_draw_00";
  draw0.base_image = 0;
  draw0.normal_image = 1;
  const std::array<float, 3> n = mirrored(kGameNormal);
  const std::array<std::array<std::uint8_t, 4>, 3> joints{
      {{0, 1, 2, 3}, {1, 0, 0, 0}, {2, 1, 3, 1}}};
  const std::array<std::array<std::uint16_t, 4>, 3> weights{
      {{40000, 25535, 0, 0}, {65535, 0, 0, 0}, {30000, 35535, 0, 0}}};
  for (std::size_t k = 0; k < 3; ++k) {
    glb::Vertex v;
    v.position = {static_cast<float>(k), 2.0F, 0.0F};
    v.normal = n;
    // The file's own TANGENT, which the import does not read, and the
    // game's stored tangent in the carried channels.
    v.tangent = {0.0F, 0.0F, 1.0F, -1.0F};
    v.stored_tangent = kGameTangent;
    v.uv = {static_cast<float>(k) * 0.25F, 0.5F};
    v.joints = joints[k];
    v.weights = weights[k];
    draw0.vertices.push_back(v);
  }
  draw0.indices = {0, 2, 1};
  model.primitives = {draw2, draw0};
  return model;
}

std::vector<glb::Record> fixture_records() {
  return {
      {0, false, 0, {{"BTX0", "X_body"}, {"NMAP", "X_body_n"}}},
      {1, true, 1, {{"BTX0", "x_magazine"}}},
      {2, false, 3, {{"BTX0", "X_body"}, {"NMAP", "X_body_n"}}},
  };
}

const std::vector<std::string> kBones{"root", "spine", "head", "tail"};

struct Files {
  Bytes model;
  Bytes materials;
  Bytes clips;
};
Files files_of(const glb::Model& model, const std::vector<glb::Record>& records,
               const std::vector<std::string>& bones) {
  return {glb::build(model), glb::bytes_of(glb::materials_json(records)),
          glb::bytes_of(glb::clips_json(bones))};
}
cc::CharacterImport import(const Files& files) {
  return cc::import_character("x", {files.model, files.materials, files.clips});
}

// The bytes of attribute `attribute` of vertex `v` in `group`.
const std::byte* attribute_at(const cc::MeshGroupData& group, g::VertexAttribute attribute,
                              std::size_t v) {
  for (std::size_t i = 0; i < group.layout.attribute_count; ++i) {
    const g::VertexAttributeDescription& a = group.layout.attributes[i];
    if (a.attribute == attribute) {
      const Bytes& stream = a.stream == 0U ? group.stream0 : group.stream1;
      return stream.data() + (v * group.layout.streams[a.stream].stride) + a.offset;
    }
  }
  return nullptr;
}
template <class T, std::size_t N>
std::array<T, N> read(const cc::MeshGroupData& group, g::VertexAttribute attribute, std::size_t v) {
  std::array<T, N> out{};
  const std::byte* at = attribute_at(group, attribute, v);
  require(at != nullptr, "the attribute is present");
  std::memcpy(out.data(), at, sizeof(out));
  return out;
}

// (character_import.hpp, contracts 1 to 8): the skeleton in the clip
// table's order whatever the skin's, its rests and its inverse binds as
// rows with the shear kept, each changed to the engine's frame
// (source_bases.hpp); draws by source number, hidden records left out
// and named, material n for draw n, the group word as visibility; a bone
// map of the bones weighted above zero only, a zero weight's slot 0, the
// weights as stored; every tangent the carried stored tangent changed by
// the original's basis, stored as is, with w -32767, which makes the
// engine's bitangent the game's changed by the same basis; one texture per
// image name; then one row per error name.
void mesh_table() {
  const Files files = files_of(fixture_model(), fixture_records(), kBones);
  const cc::CharacterImport imported = import(files);
  require(imported.failure.ok(), "the fixture imports: " + imported.failure.where);

  const cc::SkeletonAssetData& skeleton = imported.skeleton;
  require(skeleton.bones.size() == 4U, "four bones");
  const std::array<std::int32_t, 4> parents{-1, 0, 1, 0};
  for (std::size_t b = 0; b < 4; ++b) {
    require(skeleton.bones[b].name == kBones[b] && skeleton.bones[b].parent == parents[b], b,
            "bones in the clip table's order with their parents");
  }
  require(skeleton.bones[2].local_rest.translation == std::array{0.0F, 0.0F, 0.5F} &&
              skeleton.bones[2].local_rest.scale == std::array{1.0F, 1.0F, 2.0F} &&
              skeleton.bones[1].local_rest.rotation == std::array{0.6F, 0.0F, 0.0F, 0.8F},
          "each bone's rest is its node's, (-z, x, y), quaternion (z, -x, -y, w), scale (z, x, y)");
  require(skeleton.bones[2].inverse_bind ==
              std::array{1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.25F, 0.0F, 0.0F, 0.0F, 1.0F, -1.5F},
          "the inverse bind as rows, shear and translation kept, changed as the rest is");
  require(skeleton.rig_id.empty() && skeleton.control_points.empty(), "no rig, no points");

  const cc::MeshAssetData& mesh = imported.mesh;
  require(mesh.groups.size() == 2U && mesh.draws.size() == 2U && mesh.material_count == 2U,
          "two groups, two draws, two materials");
  require(imported.source_draws == std::vector<std::uint32_t>{0, 2} &&
              imported.hidden_draws == std::vector<std::uint32_t>{1},
          "draws by source number; the hidden record left out and named");
  require(mesh.draws[0].material == 0U && mesh.draws[1].material == 1U &&
              mesh.draws[0].visibility == 0U && mesh.draws[1].visibility == 3U,
          "material n for draw n; the group word is the visibility");
  require(mesh.groups[1].first_draw == 1U && mesh.draws[1].vertex_count == 3U &&
              mesh.draws[1].index_count == 3U &&
              mesh.groups[0].indices == std::vector<std::uint16_t>{0, 2, 1},
          "one draw a group, its counts, the indices as stored");
  require(mesh.skeleton_id == "model.x.mesh.skeleton", "the skeleton id");
  require(mesh.bone_maps.size() == 2U && mesh.bone_maps[0] == std::vector<std::uint32_t>{0, 1, 2} &&
              mesh.bone_maps[1] == std::vector<std::uint32_t>{3},
          "the canonical bones weighted above zero, ascending; tail's zero weight adds nothing");
  const cc::MeshGroupData& draw0 = mesh.groups[0];
  require((read<std::uint8_t, 4>(draw0, g::VertexAttribute::BoneSlots, 0) ==
           std::array<std::uint8_t, 4>{2, 0, 0, 0}) &&
              (read<std::uint8_t, 4>(draw0, g::VertexAttribute::BoneSlots, 2) ==
               std::array<std::uint8_t, 4>{1, 0, 0, 0}),
          "a slot is the bone's place in the map; a zero weight's slot is 0");
  require(read<std::uint16_t, 4>(draw0, g::VertexAttribute::BoneWeights, 0) ==
              std::array<std::uint16_t, 4>{40000, 25535, 0, 0},
          "the weights as stored");

  // The frame: w -32767 everywhere, and w * cross(n, t) is the game's
  // cross(t, n) changed by the original's basis, (-z, -x, y).
  for (std::size_t v = 0; v < 3; ++v) {
    const auto tangent = read<std::int16_t, 4>(draw0, g::VertexAttribute::Tangent, v);
    const auto normal = read<std::int16_t, 4>(draw0, g::VertexAttribute::Normal, v);
    require(tangent[3] == -32767 && normal[3] == 0, v, "w is -32767 whatever the export's");
    const auto unit = [](const std::array<std::int16_t, 4>& s) {
      return std::array<double, 3>{s[0] / 32767.0, s[1] / 32767.0, s[2] / 32767.0};
    };
    const std::array<double, 3> engine = cross(unit(normal), unit(tangent));
    const std::array<double, 3> game = cross({kGameTangent[0], kGameTangent[1], kGameTangent[2]},
                                             {kGameNormal[0], kGameNormal[1], kGameNormal[2]});
    const std::array<double, 3> want{-game[2], -game[0], game[1]};
    const double w = tangent[3] / 32767.0;
    for (std::size_t k = 0; k < 3; ++k) {
      require(std::abs((w * engine[k]) - want[k]) < 1e-4, v,
              "the engine's bitangent is the game's in the engine's frame");
    }
  }
  require(read<std::int16_t, 4>(mesh.groups[1], g::VertexAttribute::Tangent, 0) ==
              std::array<std::int16_t, 4>{0, 16384, 0, -32767},
          "the carried tangent changed by the original's basis, not renormalised");

  require(imported.textures.size() == 2U &&
              imported.textures[0].id == "model.x.texture.dds.x_body" &&
              imported.textures[0].role == cc::TextureRole::Color &&
              imported.textures[1].id == "model.x.texture.dds.x_body_n" &&
              imported.textures[1].role == cc::TextureRole::Normal,
          "one texture per image name, by role; the hidden record's image not imported");
  require(imported.materials.size() == 2U &&
              imported.materials[1].base_color == "model.x.texture.dds.x_body" &&
              imported.materials[1].normal == "model.x.texture.dds.x_body_n" &&
              imported.materials[1].alpha_reference == 128U,
          "each draw's material record");

  // One row per error name, each breaking one rule.
  struct Row {
    std::string_view note;
    std::function<void(glb::Model&, std::vector<glb::Record>&, std::vector<std::string>&)> change;
    cc::ImportError error;
  };
  const std::vector<Row> rows{
      {"a joint the bone list does not name",
       [](glb::Model& m, auto&, auto&) { m.joints[3].name = "tale"; },
       cc::ImportError::JointUnmatched},
      {"a bone named twice", [](auto&, auto&, std::vector<std::string>& b) { b[3] = "root"; },
       cc::ImportError::BoneOrderInvalid},
      {"an inverse bind whose fourth row is not 0 0 0 1",
       [](glb::Model& m, auto&, auto&) { m.joints[0].inverse_bind[3] = 0.5F; },
       cc::ImportError::InverseBindInvalid},
      {"a primitive with no record",
       [](auto&, std::vector<glb::Record>& r, auto&) { r.erase(r.begin()); },
       cc::ImportError::DrawUnmatched},
      {"a primitive with no NORMAL",
       [](glb::Model& m, auto&, auto&) { m.primitives[0].normal = false; },
       cc::ImportError::AttributeMissing},
      {"weights short of 65535",
       [](glb::Model& m, auto&, auto&) { m.primitives[1].vertices[1].weights[0] = 65534; },
       cc::ImportError::WeightsInvalid},
      {"a group word of 256",
       [](auto&, std::vector<glb::Record>& r, auto&) { r[0].group_word = 256; },
       cc::ImportError::MaterialRecordInvalid},
      {"a normal map slot the material has no texture for",
       [](glb::Model& m, auto&, auto&) { m.primitives[1].normal_image.reset(); },
       cc::ImportError::ImageMissing},
      {"one image name over two different images",
       [](glb::Model& m, auto&, auto&) {
         m.images.push_back(glb::png_rgba(1, 1, {1, 2, 3, 4}));
         m.primitives[0].base_image = 2;
       },
       cc::ImportError::ImageConflict},
      {"an external buffer", [](glb::Model& m, auto&, auto&) { m.external_buffer = true; },
       cc::ImportError::ExternalUri},
      {"zero_carried_tangent",
       [](glb::Model& m, auto&, auto&) { m.primitives[1].vertices[0].stored_tangent = {}; },
       cc::ImportError::VectorInvalid},
      {"a normal-mapped draw whose record stores no tangent",
       [](auto&, std::vector<glb::Record>& r, auto&) { r[2].stored_tangents = false; },
       cc::ImportError::TangentMissing},
  };
  for (std::size_t i = 0; i < rows.size(); ++i) {
    glb::Model model = fixture_model();
    std::vector<glb::Record> records = fixture_records();
    std::vector<std::string> bones = kBones;
    rows[i].change(model, records, bones);
    const cc::CharacterImport refused = import(files_of(model, records, bones));
    require(refused.failure.error == rows[i].error && !refused.failure.where.empty() &&
                refused.mesh.groups.empty(),
            i, rows[i].note);
  }
  // A palette of 33 bones: draw 0's vertices each weighted to their own.
  {
    glb::Model model = fixture_model();
    std::vector<std::string> bones = kBones;
    glb::Primitive& draw = model.primitives[1];
    draw.vertices.resize(33, draw.vertices[0]);
    for (std::uint8_t k = 0; k < 33; ++k) {
      if (k >= 4U) {
        model.joints.push_back({"extra" + std::to_string(k), 1, {}, {0, 0, 0, 1}, {1, 1, 1}});
        bones.push_back("extra" + std::to_string(k));
      }
      draw.vertices[k].joints = {k, 0, 0, 0};
      draw.vertices[k].weights = {65535, 0, 0, 0};
    }
    const cc::CharacterImport refused = import(files_of(model, fixture_records(), bones));
    require(refused.failure.error == cc::ImportError::PaletteTooLarge,
            "33 bones in one draw: " + std::string(cc::import_error_name(refused.failure.error)) +
                " " + refused.failure.where);
  }
  const Bytes junk = glb::bytes_of("not a glb");
  require(cc::import_character("x", {junk, files.materials, files.clips}).failure.error ==
                  cc::ImportError::GlbInvalid &&
              cc::import_character("x", {files.model, files.materials, junk}).failure.error ==
                  cc::ImportError::JsonInvalid,
          "bytes that do not parse");
  // strict_sidecar_schema (contract 7; exported_rig.hpp, 1 and 3; curve_clip.hpp): a bad nested
  // key, one the alpha's mode lacks, an optional key's type, a nested element, in full.
  const std::string base = glb::materials_json(fixture_records()), d = "materials.draws.draw_00.";
  const std::string rig =
      R"({"schema":1,"asset":"x","units":"metres","basis":"b","source":"s",)"
      R"("bones":[{"name":"root","parent":null}],"layers":{"source":"s","stack":[{"name":"b",)"
      R"("kind":"base"}]},"secondary":{"status":"s"},"absent":[]})";
  const std::string curve =
      R"({"schema":1,"schema_version":1,"clip":"c","asset":"a","kind":)"
      R"("shape","rate":1,"frames":2,"source_end_frame":1,"source_rate":1,"runtime_duration_s":1,)"
      R"("unreal_play_length_s":0,"play_length_s":0,"source_repeat_word":0,"repeat_policy":{"rig":)"
      R"("r","resolved":"once","rule":"r"},"interpolation":"LINEAR","keys_note":"k","units":"u",)"
      R"("dropped_untracked":{},"source_sha256":"h","meshes_checked":[],"curves":{"a":{"kind":)"
      R"("morph_target","target":"a","interpolation":"LINEAR","flags":{"morph_target":true,)"
      R"("material":false,"type_flags":0},"times_s":[0],"values":[0]}}})";
  const std::array<std::array<std::string, 4>, 9> keys{{
      {base, R"("game_file":"x.png")", R"("game_file":"x.png","extra":1)",
       d + "textures.BTX0.extra"},
      {base, R"(,"standard_file":"x.png")", "", d + "textures.BTX0.standard_file"},
      {base, R"(cutout","reference)", R"(blend","reference)", d + "alpha.reference"},
      {base, R"("vertices":3,)", "", d + "vertices"},
      {base, R"("layers":[])", R"("layers":{})", "materials.layers"},
      {base, R"(0},"tangent_y)", R"("0"},"tangent_y)",
       "materials.stored_tangent_channels.tangent_x.component"},
      {rig, R"("kind":"base")", R"("kind":"base","mask":123)", "rig.layers.stack.0.mask"},
      {rig, R"("absent":[])",
       R"("absent":[],"aims":0,"sockets":0,"control_points":0,"masks":0,)"
       R"("controller":0,"face":0,"checks":0,"chain_source":{"tables":"t","nodes":[1],"roots":)"
       R"([],"capsules":[],"capsule_units":"u","field_meanings":"f"})",
       "rig.chain_source.nodes.0"},
      {curve, R"("type_flags":0)", R"("type_flags":0,"typo":1)", "curves.curves.a.flags.typo"},
  }};
  for (std::size_t i = 0; i < keys.size(); ++i) {
    Files f = files;
    const std::string text =
        std::string(keys[i][0]).replace(keys[i][0].find(keys[i][1]), keys[i][1].size(), keys[i][2]);
    f.materials = glb::bytes_of(text);
    const std::vector<std::string> root{"root"};
    const std::string where = i < 6   ? import(f).failure.where
                              : i < 8 ? cc::import_rig(f.materials, {}, root).failure.where
                                      : cc::import_curve_clip(f.materials).failure.where;
    require(where == keys[i][3], i, keys[i][3] + " " + where);
  }
}

// named_curve_binding (character_import.hpp, 8 and 14; curve_clip.hpp, bind_curve_clip;
// exported_rig.hpp, 3): split vertices keep their own deltas, targets file order; BTX1 its own
// image; curves bind by name; source bank b plays on face pool b - 1's layer.
void named_curve_binding() {
  glb::Model model = fixture_model();
  model.target_names = {"b", "a"};
  model.primitives[1].vertices[2].position = model.primitives[1].vertices[0].position;
  model.primitives[1].targets = {{{1, 0, 0}, {}, {2, 0, 0}}, {{}, {}, {0, 0, 4}}};
  model.primitives[0].targets.assign(2, {{}, {}, {}}); // all zero: no morph set
  std::vector<glb::Record> records = fixture_records();
  records[0].textures["BTX1"] = "X_glow";
  records[0].second_uv = true;
  const Files f = files_of(model, records, kBones);
  const Bytes glow = glb::png_rgba(1, 1, std::vector<std::uint8_t>{1, 2, 3, 255});
  const std::array images{cc::ExportedImageFile{"X_glow.png", glow}};
  cc::CharacterImport got = cc::import_character("x", {f.model, f.materials, f.clips, images});
  std::array<float, 9> d{}; // target b at vertices 0 and 2, target a at vertex 2
  for (std::size_t k = 0; k < 3U && got.morph_sets.size() == 1U; ++k) {
    std::memcpy(&d.at(3 * k), &got.morph_sets[0].targets.at(k / 2U).deltas.at(k == 0U ? 0 : 48),
                12);
  }
  got.mesh.track_bindings = {{"M.c1", "texcoord1_offset_v", 0}};
  const cc::CurveClip shape{cc::CurveClipKind::Shape, {}, {{"b", "b"}, {"a", "a"}}};
  const cc::CurveClip uv{cc::CurveClipKind::Material, {}, {{"M.c1", "", "texcoord1_offset_v"}}};
  cc::ExportedRig rig;
  rig.layers = {{"base"},
                {"face1", bw::animation::LayerKind::Additive},
                {"face2", bw::animation::LayerKind::Additive}};
  rig.face_slots = {{0, "blink", 2}, {1, "smile", 1}};
  cc::RigData cooked;
  const cc::RigTextParse text = cc::parse_rig_text(
      "character x\nlayer base base\nlayer face1 additive\nlayer face2 additive\n");
  require(got.morph_sets.at(0).targets[0].name == "b" &&
              d == std::array{0.0F, 1.0F, 0.0F, 0.0F, 2.0F, 0.0F, -4.0F, 0.0F, 0.0F} &&
              got.materials[0].base_color_1 == "model.x.texture.dds.x_glow" &&
              cc::bind_curve_clip(shape, got.mesh, got.morph_sets).ok() &&
              cc::bind_curve_clip(uv, got.mesh, got.morph_sets).ok() &&
              !cc::bind_curve_clip(shape, got.mesh, {}).ok() &&
              cc::cook_exported_rig(text.description, rig, cooked).ok() &&
              cooked.face_slots.at(0).layer == 2U && cooked.face_slots.at(1).layer == 1U,
          "split vertices, file order, engine frame; BTX1; binding by name; bank to pool");
}

// uncompressed_texture_roles (character_import.hpp, 9): Color, Normal, Packed; each 1x1 last level.
void colour_roles() {
  const std::vector<std::uint8_t> px{9, 5, 30, 40, 250, 0, 17, 80, 90, 3, 11, 120, 130, 0, 15, 255};
  std::array<cc::TextureAssetData, 3> t{};
  for (std::size_t r = 0; r < 3; ++r) {
    require(cc::import_texture(glb::png_rgba(4, 1, px), cc::TextureRole(r), t.at(r)).ok() &&
                t.at(r).flags == 0U && t.at(r).mip_levels == 3U &&
                static_cast<int>(t.at(r).format) == (r == 1 ? 10 : 12),
            r, "formats 12, Normal 10; flags 0; three levels");
  }
  const auto is = [&t](std::size_t r, std::size_t m, const auto& want) {
    return std::ranges::equal(t.at(r).subresources.at(m).bytes, std::as_bytes(std::span(want)));
  };
  require(is(1, 0, px) && is(1, 2, std::array<std::uint8_t, 4>{120, 2, 18, 124}) &&
              is(0, 2, std::array<std::uint16_t, 4>{13603, 4345, 7895, 14276}) &&
              is(2, 2, std::array<std::uint16_t, 4>{14212, 8196, 11413, 14276}),
          "last levels");
}

// ---- clips ------------------------------------------------------------------

using Quat = std::array<double, 4>;
Quat qmul(const Quat& a, const Quat& b) {
  return {(a[3] * b[0]) + (a[0] * b[3]) + (a[1] * b[2]) - (a[2] * b[1]),
          (a[3] * b[1]) - (a[0] * b[2]) + (a[1] * b[3]) + (a[2] * b[0]),
          (a[3] * b[2]) + (a[0] * b[1]) - (a[1] * b[0]) + (a[2] * b[3]),
          (a[3] * b[3]) - (a[0] * b[0]) - (a[1] * b[1]) - (a[2] * b[2])};
}
Quat about(std::size_t axis, double degrees) {
  Quat q{0.0, 0.0, 0.0, std::cos(degrees * 3.14159265358979323846 / 360.0)};
  q.at(axis) = std::sin(degrees * 3.14159265358979323846 / 360.0);
  return q;
}
std::array<float, 4> to_float(const Quat& q) {
  return {static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]),
          static_cast<float>(q[3])};
}

const std::vector<std::string> kClipBones{"root", "Waist_direction", "arm", "tail"};
const std::vector<std::string> kAnimated{"root", "Waist_direction", "arm"};

// The clip file's nodes, in another order than the table's: arm, tail,
// root, Waist_direction. arm rests turned 90 degrees about z at (0, 1, 0)
// with scale 2.
glb::ClipModel clip_nodes() {
  glb::ClipModel clip;
  clip.joints = {
      {"arm", 3, {0.0F, 1.0F, 0.0F}, to_float(about(2, 90.0)), {2.0F, 2.0F, 2.0F}},
      {"tail", 2, {0.0F, 0.5F, 0.0F}},
      {"root", -1},
      {"Waist_direction", 2},
  };
  return clip;
}

const std::vector<float> kTwoFrames{0.0F, 1.0F / 60.0F};

// Clip "delta": offsets, two frames; arm's pose is the delta (90 degrees
// about x) after its rest, its translations and scales chosen so the
// deltas are round; Waist_direction turned 90 degrees about y; tail keyed
// too; root not keyed. Clip "plain": arm not keyed, root's translation
// keyed.
glb::ClipModel delta_clip() {
  glb::ClipModel clip = clip_nodes();
  const Quat pose = qmul(about(0, 90.0), about(2, 90.0));
  const std::array<float, 4> p = to_float(pose);
  const std::array<float, 4> waist = to_float(about(1, 90.0));
  clip.channels = {
      {0, "rotation", kTwoFrames, {p[0], p[1], p[2], p[3], p[0], p[1], p[2], p[3]}},
      {0, "translation", kTwoFrames, {0.0F, 1.5F, 0.0F, 0.0F, 2.0F, 0.0F}},
      {0, "scale", kTwoFrames, {4.0F, 4.0F, 4.0F, 2.0F, 2.0F, 2.0F}},
      {3,
       "rotation",
       kTwoFrames,
       {waist[0], waist[1], waist[2], waist[3], waist[0], waist[1], waist[2], waist[3]}},
      {1, "translation", kTwoFrames, {9.0F, 9.0F, 9.0F, 9.0F, 9.0F, 9.0F}},
  };
  return clip;
}
glb::ClipModel plain_clip() {
  glb::ClipModel clip = clip_nodes();
  clip.channels = {{2, "translation", kTwoFrames, {0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F}}};
  return clip;
}

const std::vector<std::string> kClipRecords{
    R"({"name":"delta","file":"A_delta.glb","frames":2,"offsets":true,"mask":[1,1,3,1],"loop":null,)"
    R"("blend_in":null,"blend_out":null,"events":[)"
    R"({"kind":"CANCEL","time":5},)"
    R"({"kind":"VIS","time":1,"end_time":0,"words":{"0x24":-5,"0x20":7}},)"
    R"({"kind":"SE","time":1,"end_time":3,"words":{"0x20":1100}}]})",
    R"({"name":"plain","file":"A_plain.glb","frames":2,"offsets":false,"mask":[1,1,3,1],)"
    R"("loop":true,)"
    R"("blend_in":10,"blend_out":null,"events":[]})"};

// The track of `bone`, or nothing.
const cc::ClipTrackData* track_of(const cc::ClipAssetData& clip, std::uint32_t bone) {
  for (const cc::ClipTrackData& track : clip.tracks) {
    if (track.bone == bone) {
      return &track;
    }
  }
  return nullptr;
}
std::vector<float> floats_of(const Bytes& bytes) {
  std::vector<float> out(bytes.size() / sizeof(float));
  std::memcpy(out.data(), bytes.data(), out.size() * sizeof(float));
  return out;
}

// (character_import.hpp, contracts 11 and 12, read_clip_table, import_clip,
// bone_order_hash): the table's loop (unknown kept unknown), blend frames,
// and events ordered by start with ties in file order, words by their
// keys' numbers with a negative one's bits kept and an absent end -1, an
// event past the clip's end kept; tracks for the animated bones only, in
// canonical order however the file orders its nodes; an offsets clip's
// rotation delta taken as the pose after the inverse rest (the other
// order differs for these turns), translation less the rest and scale
// over it; the direction label's rotation the identity with its dropped
// yaw reported; an unkeyed channel the identity for an offsets clip and
// the node's rest otherwise; then one row per clip error name.
void clip_table() {
  const Bytes json = glb::bytes_of(glb::clips_json(kClipBones, kAnimated, kClipRecords));
  cc::ClipTable table;
  require(cc::read_clip_table(json, table).ok(), "the clip table reads");
  require(table.rate == 60U && table.bones == kClipBones && table.animated == kAnimated &&
              table.clips.size() == 2U,
          "rate, bones, animated bones and clips");
  const cc::ExportedClip& delta = table.clips[0];
  require(!delta.loops.has_value() && table.clips[1].loops == std::optional<bool>{true} &&
              table.clips[1].blend_in_frames == std::optional<std::uint32_t>{10} &&
              !table.clips[1].blend_out_frames.has_value(),
          "an unknown loop stays unknown; blend frames or none");
  require(
      delta.events.size() == 3U && delta.events[0].start == 1 &&
          delta.events[0].kind == static_cast<std::uint32_t>(bw::animation::ClipEventKind::Vis) &&
          delta.events[1].kind == static_cast<std::uint32_t>(bw::animation::ClipEventKind::Se) &&
          delta.events[2].start == 5 && delta.events[2].end == -1 &&
          delta.events[2].word_count == 0U,
      "events by start, ties in file order; an absent end is -1; a late one kept");
  require(delta.events[0].word_count == 2U && delta.events[0].words[0] == 7U &&
              delta.events[0].words[1] == static_cast<std::uint32_t>(-5) &&
              delta.events[0].end == 0,
          "words by their keys' numbers, a negative word's bits kept");

  const cc::ClipImport imported = cc::import_clip(table, delta, glb::build_clip(delta_clip()));
  require(imported.failure.ok(), "the delta clip imports: " + imported.failure.where);
  const cc::ClipAssetData& clip = imported.clip;
  require(clip.bone_count == 4U && clip.skeleton_names_hash == cc::bone_order_hash(kClipBones) &&
              clip.rate == 60.0F && clip.end == 1.0F && !clip.loops.has_value() &&
              clip.tracks.size() == 3U && track_of(clip, 3) == nullptr &&
              clip.tracks[0].bone == 0U && clip.tracks[2].bone == 2U,
          "a track for each animated bone in canonical order; none for tail");
  const cc::ClipTrackData* arm = track_of(clip, 2);
  require(arm != nullptr && arm->rotation.times == std::vector<float>{0.0F, 1.0F},
          "every key kept, at its frame");
  const std::vector<float> rotation = floats_of(arm->rotation.values);
  // The export's 90 degrees about x is the engine's -90 degrees about y.
  const Quat expected = about(1, -90.0);
  for (std::size_t c = 0; c < 4; ++c) {
    require(std::abs(rotation.at(c) - expected.at(c)) < 1e-5, c,
            "the rotation delta is the pose after the inverse rest");
  }
  require(floats_of(arm->translation.values) ==
                  std::vector<float>{0.0F, 0.0F, 0.5F, 0.0F, 0.0F, 1.0F} &&
              floats_of(arm->scale.values) ==
                  std::vector<float>{2.0F, 2.0F, 2.0F, 1.0F, 1.0F, 1.0F},
          "translation less the rest, scale over the rest, in the engine's frame");
  const cc::ClipTrackData* waist = track_of(clip, 1);
  require(waist != nullptr && waist->rotation.times.empty() &&
              waist->rotation.constant == std::array{0.0F, 0.0F, 0.0F, 1.0F} &&
              std::abs(imported.direction_label_degrees - 90.0) < 1e-3,
          "the direction label's rotation is the identity; its dropped 90 degree yaw reported");
  const cc::ClipTrackData* root = track_of(clip, 0);
  require(root != nullptr && root->rotation.times.empty() &&
              root->rotation.constant == std::array{0.0F, 0.0F, 0.0F, 1.0F} &&
              root->scale.constant == std::array{1.0F, 1.0F, 1.0F, 0.0F},
          "an unkeyed channel of an offsets clip is the identity");

  const cc::ClipImport plain =
      cc::import_clip(table, table.clips[1], glb::build_clip(plain_clip()));
  require(plain.failure.ok() && plain.clip.loops == std::optional<bool>{true} &&
              plain.clip.blend_in_seconds == std::optional<float>{10.0F / 60.0F},
          "the plain clip imports with its loop and blend-in seconds");
  const cc::ClipTrackData* rest_arm = track_of(plain.clip, 2);
  require(rest_arm != nullptr && rest_arm->rotation.times.empty() &&
              rest_arm->rotation.constant == to_float(about(0, 90.0)) &&
              rest_arm->scale.constant == std::array{2.0F, 2.0F, 2.0F, 0.0F},
          "an unkeyed channel of a plain clip is the node's rest in the engine's frame");

  glb::ClipModel late = delta_clip();
  late.channels[1].times[1] = 1.5F / 60.0F;
  glb::ClipModel nameless = delta_clip();
  nameless.joints[0].name = "hand";
  glb::ClipModel matrix = delta_clip(); // matrix_animation_node: never read as TRS
  matrix.joints[0].matrix = std::array<float, 16>{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1};
  const std::array<std::pair<glb::ClipModel, cc::ImportError>, 3> rows{{
      {late, cc::ImportError::ClipTimesInvalid},
      {nameless, cc::ImportError::ClipChannelInvalid},
      {matrix, cc::ImportError::GlbInvalid},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    require(cc::import_clip(table, delta, glb::build_clip(rows[i].first)).failure.error ==
                rows[i].second,
            i, "a key off its frame; an animated bone with no node of its name");
  }
  // malformed_clip_arrays (contract 11): an array or object of another type, refused at its place.
  const std::string text = glb::clips_json(kClipBones, kAnimated, kClipRecords);
  const auto swap = [&](std::string_view f, std::string_view t) {
    return std::string(text).replace(text.find(f), f.size(), t);
  };
  const std::array<std::pair<std::string, std::string>, 6> arrays{{
      {swap(R"(["root","Waist_direction","arm","tail"])", "{}"), "clips.bones"},
      {swap(R"(["root","Waist_direction","arm"])", "{}"), "clips.animated"},
      {R"({"rig":"X","rate":60,"bones":["root"],"animated":[],"clips":{}})", "clips.clips"},
      {swap(R"("events":[])", R"("events":{})"), "clips.clips.1.events"},
      {swap(R"("mask":[1,1,3,1])", R"("mask":{})"), "clips.clips.0.mask"},
      {swap(R"("words":{"0x24":-5,"0x20":7})", R"("words":[7])"), "clips.clips.0.events.1.words"},
  }};
  for (std::size_t i = 0; i < arrays.size(); ++i) {
    require(cc::read_clip_table(glb::bytes_of(arrays[i].first), table).where == arrays[i].second, i,
            "");
  }
  // clip_mask_words (check_clip_mask): bit 0 on every word, bit 1 exactly where upper is 1.
  const std::array<std::pair<std::vector<std::uint32_t>, std::string>, 4> masks{
      {{{1, 1, 3, 1}, ""},
       {{0, 1, 3, 1}, "c bone 0"},
       {{1, 1, 1, 1}, "c bone 2"},
       {{1, 3, 3, 1}, "c bone 1"}}};
  for (std::size_t i = 0; i < masks.size(); ++i) {
    require(cc::check_clip_mask({"c", "", 0, false, {}, {}, {}, {}, masks[i].first},
                                std::array{0.0F, 0.0F, 1.0F, 0.0F})
                    .where == masks[i].second,
            i, "mask");
  }
}

constexpr std::array<bw::testing::Scenario<void>, 4> kScenarios{{
    {"mesh_table", mesh_table},
    {"named_curve_binding", named_curve_binding},
    {"colour_roles", colour_roles},
    {"clip_table", clip_table},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }
