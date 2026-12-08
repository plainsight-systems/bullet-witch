#ifndef BW_TESTS_SUPPORT_BW_TESTING_GLB_FIXTURE_HPP
#define BW_TESTS_SUPPORT_BW_TESTING_GLB_FIXTURE_HPP
// Exported character files built in memory for the character import's
// tests (bw/content_converter/character_import.hpp): a binary glTF 2.0
// model (a header, a JSON chunk and a binary chunk) holding one skinned
// mesh, its skin, its joint nodes under one unnamed node that holds the
// mesh, and embedded PNG images; the export's material records and clip
// table as JSON text; and PNG files (8-bit RGBA, filter 0, deflate stored
// blocks) of given pixels. Every number is written shortest round-trip, so
// a float read back is the float written.

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// The JSON text is assembled by concatenation for readability; a fixture's
// few allocations are not worth the indirection of a writer. The builders
// take lists of names whose roles their parameter names say.
// NOLINTBEGIN(performance-inefficient-string-concatenation,bugprone-easily-swappable-parameters)
namespace bw::testing::glb {

using Bytes = std::vector<std::byte>;

inline void append_u32_be(Bytes& out, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.push_back(static_cast<std::byte>((value >> static_cast<unsigned>(shift)) & 0xFFU));
  }
}

inline void append_u32_le(Bytes& out, std::uint32_t value) {
  for (unsigned shift = 0; shift < 32U; shift += 8U) {
    out.push_back(static_cast<std::byte>((value >> shift) & 0xFFU));
  }
}

inline std::uint32_t crc32(const Bytes& bytes, std::size_t from) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (std::size_t i = from; i < bytes.size(); ++i) {
    crc ^= std::to_integer<std::uint32_t>(bytes[i]);
    for (int k = 0; k < 8; ++k) {
      crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
  }
  return ~crc;
}

inline void png_chunk(Bytes& out, std::string_view type, const Bytes& data) {
  append_u32_be(out, static_cast<std::uint32_t>(data.size()));
  const std::size_t start = out.size();
  for (const char c : type) {
    out.push_back(static_cast<std::byte>(c));
  }
  out.insert(out.end(), data.begin(), data.end());
  append_u32_be(out, crc32(out, start));
}

// A PNG of width * height RGBA pixels, rows top to bottom.
inline Bytes png_rgba(std::uint32_t width, std::uint32_t height,
                      const std::vector<std::uint8_t>& rgba) {
  Bytes out;
  for (const std::uint8_t b :
       std::array<std::uint8_t, 8>{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}) {
    out.push_back(static_cast<std::byte>(b));
  }
  Bytes ihdr;
  append_u32_be(ihdr, width);
  append_u32_be(ihdr, height);
  for (const std::uint8_t b : std::array<std::uint8_t, 5>{8, 6, 0, 0, 0}) {
    ihdr.push_back(static_cast<std::byte>(b));
  }
  png_chunk(out, "IHDR", ihdr);
  Bytes raw;
  for (std::uint32_t y = 0; y < height; ++y) {
    raw.push_back(std::byte{0});
    for (std::uint32_t x = 0; x < width * 4U; ++x) {
      raw.push_back(static_cast<std::byte>(rgba[(std::size_t{y} * width * 4U) + x]));
    }
  }
  Bytes zlib{std::byte{0x78}, std::byte{0x01}};
  std::size_t at = 0;
  do {
    const std::size_t length = std::min<std::size_t>(raw.size() - at, 65535U);
    const bool last = at + length == raw.size();
    zlib.push_back(std::byte{last ? std::uint8_t{1} : std::uint8_t{0}});
    zlib.push_back(static_cast<std::byte>(length & 0xFFU));
    zlib.push_back(static_cast<std::byte>(length >> 8U));
    zlib.push_back(static_cast<std::byte>(~length & 0xFFU));
    zlib.push_back(static_cast<std::byte>((~length >> 8U) & 0xFFU));
    zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(at),
                raw.begin() + static_cast<std::ptrdiff_t>(at + length));
    at += length;
  } while (at < raw.size());
  std::uint32_t a = 1;
  std::uint32_t b = 0;
  for (const std::byte v : raw) {
    a = (a + std::to_integer<std::uint32_t>(v)) % 65521U;
    b = (b + a) % 65521U;
  }
  append_u32_be(zlib, (b << 16U) | a);
  png_chunk(out, "IDAT", zlib);
  png_chunk(out, "IEND", {});
  return out;
}

inline std::string number(float value) {
  std::array<char, 32> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  return error == std::errc{} ? std::string(buffer.data(), end) : std::string("0");
}

template <std::size_t N> std::string numbers(const std::array<float, N>& values) {
  std::string text = "[";
  for (std::size_t i = 0; i < N; ++i) {
    text += (i == 0U ? "" : ",") + number(values[i]);
  }
  return text + "]";
}

struct Vertex {
  std::array<float, 3> position{};
  std::array<float, 3> normal{0.0F, 0.0F, 1.0F};
  std::array<float, 4> tangent{1.0F, 0.0F, 0.0F, 1.0F};
  std::array<float, 2> uv{};
  // The game's stored tangent, in the game's frame (x the file's negated),
  // carried as TEXCOORD_2.xy and TEXCOORD_3.x; zero for a draw with none.
  std::array<float, 3> stored_tangent{};
  // Skin joint indices and 16-bit weights.
  std::array<std::uint8_t, 4> joints{};
  std::array<std::uint16_t, 4> weights{65535, 0, 0, 0};
};

struct Primitive {
  // The glTF material's name, ending draw_NN.
  std::string material{};
  std::vector<Vertex> vertices{};
  std::vector<std::uint16_t> indices{};
  bool tangent{true};
  bool normal{true};
  // Image indices of the material's textures; none when absent.
  std::optional<std::size_t> base_image{};
  std::optional<std::size_t> normal_image{};
  std::optional<std::size_t> occlusion_image{};
  // Morph targets in the model's target_names order: a POSITION delta a vertex.
  std::vector<std::vector<std::array<float, 3>>> targets{};
};

struct Joint {
  std::string name{};
  // The joint index of the parent, or -1 for the joint under the mesh node.
  int parent{-1};
  std::array<float, 3> translation{};
  std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
  std::array<float, 3> scale{1.0F, 1.0F, 1.0F};
  // Column-major, as glTF stores it.
  std::array<float, 16> inverse_bind{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  std::optional<std::array<float, 16>> matrix{}; // a clip node storing a matrix
};

struct Model {
  std::vector<Joint> joints{};
  std::vector<Primitive> primitives{};
  std::vector<Bytes> images{};
  std::vector<std::string> target_names{};
  // Set to make buffer 0 name an external file.
  bool external_buffer{};
};

class BinaryBuilder {
public:
  // Appends bytes as a new buffer view, 4-aligned; returns its index.
  std::size_t view(const Bytes& bytes) {
    while (bin_.size() % 4U != 0U) {
      bin_.push_back(std::byte{0});
    }
    views_ += std::string(views_.empty() ? "" : ",") +
              "{\"buffer\":0,\"byteOffset\":" + std::to_string(bin_.size()) +
              ",\"byteLength\":" + std::to_string(bytes.size()) + "}";
    bin_.insert(bin_.end(), bytes.begin(), bytes.end());
    return view_count_++;
  }
  std::size_t accessor(const Bytes& bytes, std::string_view type, int component, std::size_t count,
                       bool normalized = false, std::string_view extra = {}) {
    const std::size_t v = view(bytes);
    accessors_ += std::string(accessors_.empty() ? "" : ",") +
                  "{\"bufferView\":" + std::to_string(v) +
                  ",\"componentType\":" + std::to_string(component) +
                  ",\"count\":" + std::to_string(count) + ",\"type\":\"" + std::string(type) +
                  "\"" + (normalized ? ",\"normalized\":true" : "") + std::string(extra) + "}";
    return accessor_count_++;
  }
  [[nodiscard]] const Bytes& bin() const noexcept { return bin_; }
  [[nodiscard]] const std::string& views() const noexcept { return views_; }
  [[nodiscard]] const std::string& accessors() const noexcept { return accessors_; }

private:
  Bytes bin_{};
  std::string views_{};
  std::string accessors_{};
  std::size_t view_count_{};
  std::size_t accessor_count_{};
};

template <class T> void append_value(Bytes& out, const T& value) {
  const auto at = out.size();
  out.resize(at + sizeof(T));
  std::memcpy(out.data() + at, &value, sizeof(T));
}

// The GLB of a JSON text and a binary chunk.
inline Bytes glb_of(std::string json, const Bytes& bin) {
  while (json.size() % 4U != 0U) {
    json += ' ';
  }
  Bytes chunk = bin;
  while (chunk.size() % 4U != 0U) {
    chunk.push_back(std::byte{0});
  }
  Bytes out;
  for (const char c : std::string_view("glTF")) {
    out.push_back(static_cast<std::byte>(c));
  }
  append_u32_le(out, 2);
  append_u32_le(out, static_cast<std::uint32_t>(12U + 8U + json.size() + 8U + chunk.size()));
  append_u32_le(out, static_cast<std::uint32_t>(json.size()));
  append_u32_le(out, 0x4E4F534AU);
  for (const char c : json) {
    out.push_back(static_cast<std::byte>(c));
  }
  append_u32_le(out, static_cast<std::uint32_t>(chunk.size()));
  append_u32_le(out, 0x004E4942U);
  out.insert(out.end(), chunk.begin(), chunk.end());
  return out;
}

inline Bytes build(const Model& model) {
  BinaryBuilder b;
  std::string meshes;
  std::string materials;
  for (std::size_t p = 0; p < model.primitives.size(); ++p) {
    const Primitive& prim = model.primitives[p];
    Bytes positions;
    Bytes normals;
    Bytes tangents;
    Bytes uvs;
    Bytes carried2;
    Bytes carried3;
    Bytes joints;
    Bytes weights;
    std::array<float, 3> lo{1e30F, 1e30F, 1e30F};
    std::array<float, 3> hi{-1e30F, -1e30F, -1e30F};
    for (const Vertex& v : prim.vertices) {
      for (std::size_t k = 0; k < 3; ++k) {
        append_value(positions, v.position[k]);
        append_value(normals, v.normal[k]);
        lo[k] = std::min(lo[k], v.position[k]);
        hi[k] = std::max(hi[k], v.position[k]);
      }
      for (const float t : v.tangent) {
        append_value(tangents, t);
      }
      append_value(uvs, v.uv[0]);
      append_value(uvs, v.uv[1]);
      append_value(carried2, v.stored_tangent[0]);
      append_value(carried2, v.stored_tangent[1]);
      append_value(carried3, v.stored_tangent[2]);
      append_value(carried3, 0.0F);
      for (std::size_t k = 0; k < 4; ++k) {
        append_value(joints, v.joints[k]);
        append_value(weights, v.weights[k]);
      }
    }
    Bytes indices;
    for (const std::uint16_t i : prim.indices) {
      append_value(indices, i);
    }
    const std::size_t n = prim.vertices.size();
    const std::size_t index_accessor = b.accessor(indices, "SCALAR", 5123, prim.indices.size());
    const std::size_t position = b.accessor(positions, "VEC3", 5126, n, false,
                                            ",\"min\":" + numbers(lo) + ",\"max\":" + numbers(hi));
    std::string attributes = "\"POSITION\":" + std::to_string(position);
    if (prim.normal) {
      attributes += ",\"NORMAL\":" + std::to_string(b.accessor(normals, "VEC3", 5126, n));
    }
    if (prim.tangent) {
      attributes += ",\"TANGENT\":" + std::to_string(b.accessor(tangents, "VEC4", 5126, n));
    }
    attributes += ",\"TEXCOORD_0\":" + std::to_string(b.accessor(uvs, "VEC2", 5126, n));
    // The exports carry four sets on every draw: the second a copy of the
    // first here, then the stored tangent's two.
    attributes += ",\"TEXCOORD_1\":" + std::to_string(b.accessor(uvs, "VEC2", 5126, n));
    attributes += ",\"TEXCOORD_2\":" + std::to_string(b.accessor(carried2, "VEC2", 5126, n));
    attributes += ",\"TEXCOORD_3\":" + std::to_string(b.accessor(carried3, "VEC2", 5126, n));
    attributes += ",\"JOINTS_0\":" + std::to_string(b.accessor(joints, "VEC4", 5121, n));
    attributes += ",\"WEIGHTS_0\":" + std::to_string(b.accessor(weights, "VEC4", 5123, n, true));
    std::string targets;
    for (const std::vector<std::array<float, 3>>& deltas : prim.targets) {
      const std::span<const std::byte> raw = std::as_bytes(std::span(deltas));
      targets += std::string(targets.empty() ? ",\"targets\":[" : ",") + "{\"POSITION\":" +
                 std::to_string(b.accessor(Bytes(raw.begin(), raw.end()), "VEC3", 5126, n)) + "}";
    }
    meshes += std::string(p == 0U ? "" : ",") + "{\"attributes\":{" + attributes + "}" +
              (targets.empty() ? "" : targets + "]") +
              ",\"indices\":" + std::to_string(index_accessor) +
              ",\"material\":" + std::to_string(p) + "}";
    std::string material = "{\"name\":\"" + prim.material + "\"";
    if (prim.base_image) {
      material += ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" +
                  std::to_string(*prim.base_image) + "}}";
    }
    if (prim.normal_image) {
      material += ",\"normalTexture\":{\"index\":" + std::to_string(*prim.normal_image) + "}";
    }
    if (prim.occlusion_image) {
      material += ",\"occlusionTexture\":{\"index\":" + std::to_string(*prim.occlusion_image) + "}";
    }
    materials += std::string(p == 0U ? "" : ",") + material + "}";
  }
  Bytes matrices;
  for (const Joint& joint : model.joints) {
    for (const float f : joint.inverse_bind) {
      append_value(matrices, f);
    }
  }
  const std::size_t inverse_binds = b.accessor(matrices, "MAT4", 5126, model.joints.size());
  std::string images;
  std::string textures;
  for (std::size_t i = 0; i < model.images.size(); ++i) {
    images += std::string(i == 0U ? "" : ",") + "{\"mimeType\":\"image/png\",\"bufferView\":" +
              std::to_string(b.view(model.images[i])) + "}";
    textures += std::string(i == 0U ? "" : ",") + "{\"source\":" + std::to_string(i) + "}";
  }
  // Node 0 holds the mesh and the skin; joint j is node j + 1.
  std::string nodes = "{\"mesh\":0,\"skin\":0,\"children\":[";
  bool first = true;
  for (std::size_t j = 0; j < model.joints.size(); ++j) {
    if (model.joints[j].parent < 0) {
      nodes += std::string(first ? "" : ",") + std::to_string(j + 1U);
      first = false;
    }
  }
  nodes += "]}";
  std::string joint_list;
  for (std::size_t j = 0; j < model.joints.size(); ++j) {
    const Joint& joint = model.joints[j];
    std::string children;
    for (std::size_t c = 0; c < model.joints.size(); ++c) {
      if (model.joints[c].parent == static_cast<int>(j)) {
        children += std::string(children.empty() ? "" : ",") + std::to_string(c + 1U);
      }
    }
    nodes += ",{\"name\":\"" + joint.name + "\",\"translation\":" + numbers(joint.translation) +
             ",\"rotation\":" + numbers(joint.rotation) + ",\"scale\":" + numbers(joint.scale) +
             (children.empty() ? "" : ",\"children\":[" + children + "]") + "}";
    joint_list += std::string(j == 0U ? "" : ",") + std::to_string(j + 1U);
  }
  std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}]";
  json += ",\"nodes\":[" + nodes + "]";
  std::string names;
  for (const std::string& name : model.target_names) {
    names += (names.empty() ? "\"" : ",\"") + name + "\"";
  }
  json += ",\"meshes\":[{\"primitives\":[" + meshes + "]" +
          (names.empty() ? "" : ",\"extras\":{\"targetNames\":[" + names + "]}") + "}]";
  json += ",\"materials\":[" + materials + "]";
  json += ",\"skins\":[{\"inverseBindMatrices\":" + std::to_string(inverse_binds) +
          ",\"joints\":[" + joint_list + "]}]";
  json += ",\"accessors\":[" + b.accessors() + "]";
  json += ",\"bufferViews\":[" + b.views() + "]";
  json +=
      ",\"buffers\":[{\"byteLength\":" + std::to_string((b.bin().size() + 3U) & ~std::size_t{3}) +
      (model.external_buffer ? ",\"uri\":\"outside.bin\"" : "") + "}]";
  if (!model.images.empty()) {
    json += ",\"images\":[" + images + "],\"textures\":[" + textures + "]";
  }
  json += "}";
  return glb_of(json, b.bin());
}

// A clip file: named nodes (joint j is node j + 1 under an unnamed node 0)
// and one animation of linear channels.
struct Channel {
  std::size_t joint{};
  // "translation", "rotation" or "scale".
  std::string path{};
  std::vector<float> times{};
  // Three floats a key, four for a rotation.
  std::vector<float> values{};
};
struct ClipModel {
  std::vector<Joint> joints{};
  std::vector<Channel> channels{};
};

inline Bytes build_clip(const ClipModel& clip) {
  BinaryBuilder b;
  std::string samplers;
  std::string channels;
  for (std::size_t c = 0; c < clip.channels.size(); ++c) {
    const Channel& channel = clip.channels[c];
    Bytes times;
    for (const float t : channel.times) {
      append_value(times, t);
    }
    Bytes values;
    for (const float v : channel.values) {
      append_value(values, v);
    }
    const bool rotation = channel.path == "rotation";
    const float last = channel.times.empty() ? 0.0F : channel.times.back();
    const std::size_t input = b.accessor(times, "SCALAR", 5126, channel.times.size(), false,
                                         ",\"min\":[0],\"max\":[" + number(last) + "]");
    const std::size_t output =
        b.accessor(values, rotation ? "VEC4" : "VEC3", 5126, channel.times.size());
    samplers += std::string(c == 0U ? "" : ",") + "{\"input\":" + std::to_string(input) +
                ",\"output\":" + std::to_string(output) + "}";
    channels += std::string(c == 0U ? "" : ",") + "{\"sampler\":" + std::to_string(c) +
                ",\"target\":{\"node\":" + std::to_string(channel.joint + 1U) + ",\"path\":\"" +
                channel.path + "\"}}";
  }
  std::string nodes = "{\"children\":[";
  bool first = true;
  for (std::size_t j = 0; j < clip.joints.size(); ++j) {
    if (clip.joints[j].parent < 0) {
      nodes += std::string(first ? "" : ",") + std::to_string(j + 1U);
      first = false;
    }
  }
  nodes += "]}";
  for (std::size_t j = 0; j < clip.joints.size(); ++j) {
    const Joint& joint = clip.joints[j];
    std::string children;
    for (std::size_t c = 0; c < clip.joints.size(); ++c) {
      if (clip.joints[c].parent == static_cast<int>(j)) {
        children += std::string(children.empty() ? "" : ",") + std::to_string(c + 1U);
      }
    }
    nodes += ",{\"name\":\"" + joint.name + "\"" +
             (joint.matrix ? ",\"matrix\":" + numbers(*joint.matrix)
                           : ",\"translation\":" + numbers(joint.translation) + ",\"rotation\":" +
                                 numbers(joint.rotation) + ",\"scale\":" + numbers(joint.scale)) +
             (children.empty() ? "" : ",\"children\":[" + children + "]") + "}";
  }
  std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}]";
  json += ",\"nodes\":[" + nodes + "]";
  json += ",\"animations\":[{\"samplers\":[" + samplers + "],\"channels\":[" + channels + "]}]";
  json += ",\"accessors\":[" + b.accessors() + "]";
  json += ",\"bufferViews\":[" + b.views() + "]";
  json +=
      ",\"buffers\":[{\"byteLength\":" + std::to_string((b.bin().size() + 3U) & ~std::size_t{3}) +
      "}]}";
  return glb_of(json, b.bin());
}

// One material record of the export's material file.
struct Record {
  std::uint32_t draw{};
  bool hidden{};
  std::uint32_t group_word{};
  // Slot (BTX0, BTX1, NMAP, AMOC) to image name.
  std::map<std::string, std::string> textures{};
  bool vertex_colour{};
  bool second_uv{};
  bool stored_tangents{true};
  bool blend{};
  std::uint32_t reference{128};
  std::uint32_t of{255};
  // SPCC's first two components; the other constants are the default
  // records the exports hold.
  std::array<float, 2> spcc{40.0F, 0.1F};
};

inline std::string draw_key(std::uint32_t draw) {
  return draw < 10U ? "draw_0" + std::to_string(draw) : "draw_" + std::to_string(draw);
}

inline std::string materials_json(const std::vector<Record>& records) {
  std::string json = "{\"asset\":\"X\",\"source\":\"x\",\"layers\":[],\"notes\":[],\"draws\":{";
  for (std::size_t r = 0; r < records.size(); ++r) {
    const Record& record = records[r];
    std::string textures;
    for (const auto& [slot, image] : record.textures) {
      textures += std::string(textures.empty() ? "" : ",") + "\"" + slot + "\":{\"image\":\"" +
                  image + "\",\"game_file\":\"x.png\",\"standard_file\":\"x.png\"" +
                  (slot == "BTX1" ? ",\"exported_file\":\"" + image +
                                        ".png\",\"exported_from\":\"x\",\"encoding\":\"sRGB\","
                                        "\"sha256\":\"x\",\"authoritative\":\"x\"}"
                                  : std::string("}"));
    }
    json +=
        std::string(r == 0U ? "" : ",") + "\"" + draw_key(record.draw) +
        "\":{\"id\":" + std::to_string(record.draw) +
        ",\"layer\":0,\"hidden\":" + (record.hidden ? "true" : "false") +
        ",\"group\":0,\"vertices\":3,\"triangles\":1,\"group_word\":" +
        std::to_string(record.group_word) + ",\"textures\":{" + textures +
        "},\"constants\":{\"PARF\":[0,0,0,0],\"CCOL\":[1,1,1,1],\"FRSA\":[1,0,1,0],"
        "\"FRSB\":[1,0,1,0],\"FRSR\":[4,0.85,0.15,0],\"LUMI\":[0,0,0,1],"
        "\"REFP\":[1.7,1,0,0.2],\"SPCC\":[" +
        number(record.spcc[0]) + "," + number(record.spcc[1]) +
        ",0,0],\"ENVP\":[1,1,1,1]},\"feature\":[1,2],\"feature_effective\":[1,2],\"states\":{},"
        "\"blend_state\":" +
        (record.blend ? "{\"record\":\"BTNO\",\"enabled\":true,\"source\":\"SRCALPHA\","
                        "\"destination\":\"INVSRCALPHA\",\"operation\":\"ADD\",\"separate_alpha\":"
                        "false,\"resolver\":\"x\",\"stored\":[0,0,0]}"
                      : "null") +
        ",\"vertex_colour\":" + (record.vertex_colour ? "true" : "false") +
        ",\"second_uv\":" + (record.second_uv ? "true" : "false") +
        ",\"stored_tangents\":" + (record.stored_tangents ? "true" : "false") + ",\"alpha\":" +
        (record.blend ? std::string("{\"mode\":\"blend\"}")
                      : "{\"mode\":\"cutout\",\"reference\":" + std::to_string(record.reference) +
                            ",\"of\":" + std::to_string(record.of) + "}") +
        "}";
  }
  return json + "},\"stored_tangent_channels\":{\"tangent_x\":{\"attribute\":\"TEXCOORD_2\","
                "\"component\":0},\"tangent_y\":{\"attribute\":\"TEXCOORD_2\",\"component\":1},"
                "\"tangent_z\":{\"attribute\":\"TEXCOORD_3\",\"component\":0},\"unused\":{"
                "\"attribute\":\"TEXCOORD_3\",\"component\":1,\"value\":0.0},\"decode\":\"x\"}}";
}

// The clip table: the bones, the animated bones and each clip's record as
// JSON text written by the caller.
inline std::string clips_json(const std::vector<std::string>& bones,
                              const std::vector<std::string>& animated = {},
                              const std::vector<std::string>& clip_records = {}) {
  const auto list = [](const std::vector<std::string>& names) {
    std::string text;
    for (std::size_t n = 0; n < names.size(); ++n) {
      text += std::string(n == 0U ? "" : ",") + "\"" + names[n] + "\"";
    }
    return text;
  };
  std::string clips;
  for (std::size_t c = 0; c < clip_records.size(); ++c) {
    clips += std::string(c == 0U ? "" : ",") + clip_records[c];
  }
  return "{\"rig\":\"X\",\"rate\":60,\"bones\":[" + list(bones) + "],\"animated\":[" +
         list(animated) + "],\"clips\":[" + clips + "]}";
}

inline Bytes bytes_of(std::string_view text) {
  Bytes out;
  for (const char c : text) {
    out.push_back(static_cast<std::byte>(c));
  }
  return out;
}

} // namespace bw::testing::glb
// NOLINTEND(performance-inefficient-string-concatenation,bugprone-easily-swappable-parameters)

#endif
