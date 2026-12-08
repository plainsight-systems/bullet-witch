#ifndef BW_CONTENT_CONVERTER_CHARACTER_IMPORT_PARSERS_HPP
#define BW_CONTENT_CONVERTER_CHARACTER_IMPORT_PARSERS_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the two parsers behind character_import.hpp, wrapped so
// no parser type leaves character_import_parsers.cpp: a binary glTF model
// read from memory, and a JSON document. Private to the tool's library.
//
// GltfModel::load parses the bytes as GLB, refuses any buffer or image
// that names a URI before buffers are attached (ExternalUri: nothing is
// read from a path, and the parser's file callback refuses every read),
// attaches the GLB's binary chunk, validates, and requires one skin with
// inverse bind matrices, one mesh and no required extension; the nodes
// that hold the mesh or lie above the skin's root joint carry no transform
// other than the identity. A clip file (no mesh required) has no named
// node that stores a matrix. Readers return false for an accessor of a
// component type the import does not take.
namespace bw::content_converter::parsers {

inline constexpr std::uint32_t kMaxStaticTexCoordSets = 8;

enum class GltfLoad : std::uint8_t {
  Ok,
  ParseFailed,
  ExternalUri,
  Invalid,
};

enum class Attribute : std::uint8_t {
  Position,
  Normal,
  Tangent,
  TexCoord0,
  TexCoord1,
  TexCoord2,
  TexCoord3,
  Color0,
  Joints,
  Weights,
};

enum class MaterialTexture : std::uint8_t {
  BaseColor,
  Normal,
  Occlusion,
};

struct NodeTransform {
  std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
  std::array<float, 3> translation{};
  std::array<float, 3> scale{1.0F, 1.0F, 1.0F};
};

// One animation channel of a clip file: the target node's name, the path
// and the sampler's times and values (four floats a key for a rotation,
// three otherwise).
enum class ChannelPath : std::uint8_t {
  Translation,
  Rotation,
  Scale,
};
struct AnimationChannel {
  std::string node{};
  ChannelPath path{ChannelPath::Translation};
  bool linear{};
  std::vector<float> times{};
  std::vector<float> values{};
};

class GltfModel {
public:
  GltfModel();
  ~GltfModel();
  GltfModel(const GltfModel&) = delete;
  GltfModel& operator=(const GltfModel&) = delete;
  GltfModel(GltfModel&&) = delete;
  GltfModel& operator=(GltfModel&&) = delete;

  // `require_mesh`: a model file holds a skinned mesh; a clip file holds
  // nodes and one animation and needs neither.
  [[nodiscard]] GltfLoad load(std::span<const std::byte> bytes, bool require_mesh = true);
  // A static model file (stage_import.hpp): one mesh held by one node at
  // the identity, no skin, texture coordinate sets up to
  // kMaxStaticTexCoordSets.
  [[nodiscard]] GltfLoad load_static(std::span<const std::byte> bytes);
  [[nodiscard]] const std::string& detail() const noexcept { return detail_; }
  // The file's asset.generator, empty when it has none.
  [[nodiscard]] std::string generator() const;

  [[nodiscard]] std::size_t joint_count() const noexcept;
  [[nodiscard]] std::string_view joint_name(std::size_t joint) const noexcept;
  // The joint index of the joint's parent node, or no value when the
  // parent is not a joint.
  [[nodiscard]] std::optional<std::size_t> joint_parent(std::size_t joint) const noexcept;
  [[nodiscard]] NodeTransform joint_rest(std::size_t joint) const noexcept;
  // Column-major, as the file stores it.
  [[nodiscard]] std::optional<std::array<float, 16>> inverse_bind(std::size_t joint) const noexcept;

  [[nodiscard]] std::size_t primitive_count() const noexcept;
  [[nodiscard]] bool primitive_is_triangles(std::size_t primitive) const noexcept;
  // The first attribute or morph target the import does not take, by name.
  [[nodiscard]] std::optional<std::string> primitive_unknown_attribute(std::size_t primitive) const;
  [[nodiscard]] bool has_attribute(std::size_t primitive, Attribute attribute) const noexcept;
  [[nodiscard]] std::string_view primitive_material_name(std::size_t primitive) const noexcept;

  [[nodiscard]] bool read_floats(std::size_t primitive, Attribute attribute,
                                 std::vector<std::array<float, 2>>& out) const;
  [[nodiscard]] bool read_floats(std::size_t primitive, Attribute attribute,
                                 std::vector<std::array<float, 3>>& out) const;
  [[nodiscard]] bool read_floats(std::size_t primitive, Attribute attribute,
                                 std::vector<std::array<float, 4>>& out) const;
  // Unsigned 8- or 16-bit integers.
  [[nodiscard]] bool read_joints(std::size_t primitive,
                                 std::vector<std::array<std::uint32_t, 4>>& out) const;
  // Normalized unsigned 16-bit integers, as stored.
  [[nodiscard]] bool read_weights(std::size_t primitive,
                                  std::vector<std::array<std::uint32_t, 4>>& out) const;
  // Normalized unsigned bytes, four a vertex, as stored.
  [[nodiscard]] bool read_colors(std::size_t primitive,
                                 std::vector<std::array<std::uint32_t, 4>>& out) const;
  [[nodiscard]] bool read_indices(std::size_t primitive, std::vector<std::uint32_t>& out) const;
  // TEXCOORD_<set> as float2, for any set below kMaxStaticTexCoordSets.
  [[nodiscard]] bool has_texcoord(std::size_t primitive, std::uint32_t set) const noexcept;
  [[nodiscard]] bool read_texcoord(std::size_t primitive, std::uint32_t set,
                                   std::vector<std::array<float, 2>>& out) const;
  // The embedded image bytes of the primitive's material's texture.
  [[nodiscard]] std::optional<std::span<const std::byte>>
  material_image(std::size_t primitive, MaterialTexture which) const noexcept;

  // Morph targets: the primitive's target count, the mesh's target names
  // (its extras.targetNames, one a target, empty when absent) and a
  // target's POSITION deltas (float3; false otherwise).
  [[nodiscard]] std::size_t target_count(std::size_t primitive) const noexcept;
  [[nodiscard]] std::vector<std::string> target_names() const;
  [[nodiscard]] bool read_target_positions(std::size_t primitive, std::size_t target,
                                           std::vector<std::array<float, 3>>& out) const;

  // Clip files: every named node with its local transform, and the
  // channels of the one animation (false on a channel the import does not
  // take; detail names it).
  struct NamedNode {
    std::string name{};
    NodeTransform rest{};
  };
  [[nodiscard]] std::vector<NamedNode> named_nodes() const;
  // Every node in file order: its name (empty when it has none), its
  // parent's index, its local transform, whether it stores a matrix and
  // whether it holds a mesh, a skin, a camera or a light.
  struct SceneNode {
    std::string name{};
    std::optional<std::size_t> parent{};
    NodeTransform rest{};
    bool matrix{};
    bool content{};
  };
  [[nodiscard]] std::vector<SceneNode> scene_nodes() const;
  [[nodiscard]] bool animation_channels(std::vector<AnimationChannel>& out);

private:
  // The GLB parsed, its buffers attached and validated, no required
  // extension; both loads begin with it.
  [[nodiscard]] GltfLoad parse(std::span<const std::byte> bytes);
  struct Data;
  Data* data_{};
  std::string detail_{};
};

class JsonValue {
public:
  JsonValue() = default;
  [[nodiscard]] JsonValue member(std::string_view key) const noexcept;
  [[nodiscard]] bool is_object() const noexcept;
  [[nodiscard]] bool is_null() const noexcept;
  [[nodiscard]] bool is_array() const noexcept;
  [[nodiscard]] bool present() const noexcept { return value_ != nullptr; }
  // 0 for anything but an array.
  [[nodiscard]] std::size_t array_size() const noexcept;
  [[nodiscard]] JsonValue element(std::size_t index) const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> as_uint() const noexcept;
  [[nodiscard]] std::optional<std::int64_t> as_int() const noexcept;
  [[nodiscard]] std::optional<bool> as_bool() const noexcept;
  [[nodiscard]] std::optional<double> as_number() const noexcept;
  [[nodiscard]] std::optional<std::string_view> as_string() const noexcept;
  void for_each_member(const std::function<void(std::string_view, const JsonValue&)>& visit) const;

private:
  friend class JsonDocument;
  explicit JsonValue(void* value) noexcept : value_(value) {}
  void* value_{};
};

class JsonDocument {
public:
  explicit JsonDocument(std::span<const std::byte> bytes);
  ~JsonDocument();
  JsonDocument(const JsonDocument&) = delete;
  JsonDocument& operator=(const JsonDocument&) = delete;
  JsonDocument(JsonDocument&&) = delete;
  JsonDocument& operator=(JsonDocument&&) = delete;
  [[nodiscard]] bool ok() const noexcept { return document_ != nullptr; }
  [[nodiscard]] JsonValue root() const noexcept;

private:
  void* document_{};
};

} // namespace bw::content_converter::parsers

#endif
