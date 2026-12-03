#include "character_import_parsers.hpp"

#include <cgltf.h>
#include <yyjson.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the out-of-line part of character_import_parsers.hpp.
//
// The JSON reader is yyjson, reading a copy of the bytes it does not
// modify; numbers keep their integer type when written without a fraction
// or exponent, so as_uint answers only for a non-negative integer.
// The glTF reader is cgltf; accessors are read element by element with its
// accessor readers, which honour byte strides and sparse storage.
namespace bw::content_converter::parsers {

namespace {

// The parser's file callback: every read is refused, so nothing names a
// path the import would follow.
cgltf_result refuse_file(const cgltf_memory_options* /*memory*/, const cgltf_file_options* /*file*/,
                         const char* /*path*/, cgltf_size* /*size*/, void** /*data*/) {
  return cgltf_result_file_not_found;
}

bool identity(const cgltf_node& node) {
  if (node.has_matrix) {
    constexpr std::array<float, 16> kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return std::equal(kIdentity.begin(), kIdentity.end(), std::begin(node.matrix));
  }
  const bool translation =
      !node.has_translation ||
      (node.translation[0] == 0.0F && node.translation[1] == 0.0F && node.translation[2] == 0.0F);
  const bool rotation =
      !node.has_rotation || (node.rotation[0] == 0.0F && node.rotation[1] == 0.0F &&
                             node.rotation[2] == 0.0F && node.rotation[3] == 1.0F);
  const bool scale =
      !node.has_scale || (node.scale[0] == 1.0F && node.scale[1] == 1.0F && node.scale[2] == 1.0F);
  return translation && rotation && scale;
}

NodeTransform transform_of(const cgltf_node& node) {
  NodeTransform t;
  if (node.has_translation) {
    std::copy_n(std::begin(node.translation), 3, t.translation.begin());
  }
  if (node.has_rotation) {
    std::copy_n(std::begin(node.rotation), 4, t.rotation.begin());
  }
  if (node.has_scale) {
    std::copy_n(std::begin(node.scale), 3, t.scale.begin());
  }
  return t;
}

cgltf_attribute_type type_of(Attribute attribute, cgltf_int& index) {
  index = 0;
  switch (attribute) {
  case Attribute::Position:
    return cgltf_attribute_type_position;
  case Attribute::Normal:
    return cgltf_attribute_type_normal;
  case Attribute::Tangent:
    return cgltf_attribute_type_tangent;
  case Attribute::TexCoord0:
    return cgltf_attribute_type_texcoord;
  case Attribute::TexCoord1:
    index = 1;
    return cgltf_attribute_type_texcoord;
  case Attribute::TexCoord2:
    index = 2;
    return cgltf_attribute_type_texcoord;
  case Attribute::TexCoord3:
    index = 3;
    return cgltf_attribute_type_texcoord;
  case Attribute::Color0:
    return cgltf_attribute_type_color;
  case Attribute::Joints:
    return cgltf_attribute_type_joints;
  case Attribute::Weights:
    return cgltf_attribute_type_weights;
  }
  return cgltf_attribute_type_invalid;
}

template <std::size_t N>
bool read_float_accessor(const cgltf_accessor* accessor, cgltf_type type,
                         std::vector<std::array<float, N>>& out) {
  out.clear();
  if (accessor == nullptr || accessor->type != type ||
      accessor->component_type != cgltf_component_type_r_32f) {
    return false;
  }
  out.resize(accessor->count);
  for (cgltf_size i = 0; i < accessor->count; ++i) {
    if (cgltf_accessor_read_float(accessor, i, out[i].data(), N) == 0) {
      return false;
    }
  }
  return true;
}

bool read_uint4(const cgltf_accessor* accessor, std::span<const cgltf_component_type> types,
                std::optional<bool> normalized, std::vector<std::array<std::uint32_t, 4>>& out) {
  out.clear();
  if (accessor == nullptr || accessor->type != cgltf_type_vec4 ||
      std::find(types.begin(), types.end(), accessor->component_type) == types.end() ||
      (normalized && (accessor->normalized != 0) != *normalized)) {
    return false;
  }
  out.resize(accessor->count);
  for (cgltf_size i = 0; i < accessor->count; ++i) {
    std::array<cgltf_uint, 4> value{};
    if (cgltf_accessor_read_uint(accessor, i, value.data(), 4) == 0) {
      return false;
    }
    std::copy(value.begin(), value.end(), out[i].begin());
  }
  return true;
}

} // namespace

struct GltfModel::Data {
  cgltf_data* gltf{};
  const cgltf_skin* skin{};
  const cgltf_mesh* mesh{};
  // load_static: the mesh has no skin and takes every texture coordinate
  // set below kMaxStaticTexCoordSets.
  bool static_mesh{};
  // A copy of the bytes the parse points into.
  std::vector<std::byte> bytes{};
  std::optional<std::size_t> joint_of(const cgltf_node* node) const {
    if (skin == nullptr || node == nullptr) {
      return std::nullopt;
    }
    for (cgltf_size j = 0; j < skin->joints_count; ++j) {
      if (skin->joints[j] == node) {
        return j;
      }
    }
    return std::nullopt;
  }
  const cgltf_primitive& primitive(std::size_t p) const { return mesh->primitives[p]; }
  const cgltf_accessor* texcoord(std::size_t p, std::uint32_t set) const {
    const cgltf_primitive& prim = primitive(p);
    for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
      if (prim.attributes[a].type == cgltf_attribute_type_texcoord &&
          prim.attributes[a].index == static_cast<cgltf_int>(set)) {
        return prim.attributes[a].data;
      }
    }
    return nullptr;
  }
  const cgltf_accessor* accessor(std::size_t p, Attribute attribute) const {
    cgltf_int index = 0;
    const cgltf_attribute_type type = type_of(attribute, index);
    const cgltf_primitive& prim = primitive(p);
    for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
      if (prim.attributes[a].type == type && prim.attributes[a].index == index) {
        return prim.attributes[a].data;
      }
    }
    return nullptr;
  }
};

GltfModel::GltfModel() : data_(new Data{}) {}

GltfModel::~GltfModel() {
  if (data_->gltf != nullptr) {
    cgltf_free(data_->gltf);
  }
  delete data_;
}

GltfLoad GltfModel::parse(std::span<const std::byte> bytes) {
  data_->bytes.assign(bytes.begin(), bytes.end());
  cgltf_options options{};
  options.type = cgltf_file_type_glb;
  options.file.read = &refuse_file;
  cgltf_data* gltf = nullptr;
  if (cgltf_parse(&options, data_->bytes.data(), data_->bytes.size(), &gltf) !=
      cgltf_result_success) {
    detail_ = "GLB does not parse";
    return GltfLoad::ParseFailed;
  }
  data_->gltf = gltf;
  for (cgltf_size b = 0; b < gltf->buffers_count; ++b) {
    if (gltf->buffers[b].uri != nullptr) {
      detail_ = "buffer " + std::to_string(b) + " names a URI";
      return GltfLoad::ExternalUri;
    }
  }
  for (cgltf_size i = 0; i < gltf->images_count; ++i) {
    if (gltf->images[i].uri != nullptr) {
      detail_ = "image " + std::to_string(i) + " names a URI";
      return GltfLoad::ExternalUri;
    }
  }
  if (cgltf_load_buffers(&options, gltf, nullptr) != cgltf_result_success ||
      cgltf_validate(gltf) != cgltf_result_success) {
    detail_ = "GLB does not validate";
    return GltfLoad::Invalid;
  }
  if (gltf->extensions_required_count != 0U) {
    detail_ = "required extension " + std::string(gltf->extensions_required[0]);
    return GltfLoad::Invalid;
  }
  return GltfLoad::Ok;
}

GltfLoad GltfModel::load_static(std::span<const std::byte> bytes) {
  if (const GltfLoad parsed = parse(bytes); parsed != GltfLoad::Ok) {
    return parsed;
  }
  const cgltf_data* gltf = data_->gltf;
  const cgltf_node* holder = nullptr;
  for (cgltf_size n = 0; n < gltf->nodes_count; ++n) {
    if (gltf->nodes[n].mesh != nullptr) {
      if (holder != nullptr) {
        detail_ = "more than one node holds a mesh";
        return GltfLoad::Invalid;
      }
      holder = &gltf->nodes[n];
    }
  }
  if (holder == nullptr || holder->skin != nullptr || gltf->meshes_count != 1U ||
      gltf->skins_count != 0U) {
    detail_ = "no single static mesh";
    return GltfLoad::Invalid;
  }
  for (const cgltf_node* node = holder; node != nullptr; node = node->parent) {
    if (!identity(*node)) {
      detail_ = "the node holding the mesh is not at the identity";
      return GltfLoad::Invalid;
    }
  }
  data_->mesh = holder->mesh;
  data_->static_mesh = true;
  return GltfLoad::Ok;
}

GltfLoad GltfModel::load(std::span<const std::byte> bytes, bool require_mesh) {
  if (const GltfLoad parsed = parse(bytes); parsed != GltfLoad::Ok) {
    return parsed;
  }
  const cgltf_data* gltf = data_->gltf;
  if (!require_mesh) {
    for (cgltf_size n = 0; n < gltf->nodes_count; ++n) {
      if (gltf->nodes[n].name != nullptr && gltf->nodes[n].has_matrix != 0) {
        detail_ = "node " + std::string(gltf->nodes[n].name) + " stores a matrix";
        return GltfLoad::Invalid;
      }
    }
    return GltfLoad::Ok;
  }
  const cgltf_node* holder = nullptr;
  for (cgltf_size n = 0; n < gltf->nodes_count; ++n) {
    if (gltf->nodes[n].mesh != nullptr) {
      if (holder != nullptr) {
        detail_ = "more than one node holds a mesh";
        return GltfLoad::Invalid;
      }
      holder = &gltf->nodes[n];
    }
  }
  if (holder == nullptr || holder->skin == nullptr || gltf->meshes_count != 1U ||
      gltf->skins_count != 1U || holder->skin->inverse_bind_matrices == nullptr) {
    detail_ = "no single skinned mesh with inverse bind matrices";
    return GltfLoad::Invalid;
  }
  data_->skin = holder->skin;
  data_->mesh = holder->mesh;
  for (const cgltf_node* node = holder; node != nullptr; node = node->parent) {
    if (!identity(*node)) {
      detail_ = "the node holding the mesh is not at the identity";
      return GltfLoad::Invalid;
    }
  }
  for (cgltf_size j = 0; j < data_->skin->joints_count; ++j) {
    const cgltf_node* joint = data_->skin->joints[j];
    if (joint->name == nullptr) {
      detail_ = "joint " + std::to_string(j) + " has no name";
      return GltfLoad::Invalid;
    }
    if (joint->has_matrix) {
      detail_ = "joint " + std::string(joint->name) + " stores a matrix";
      return GltfLoad::Invalid;
    }
    if (!data_->joint_of(joint->parent)) {
      for (const cgltf_node* node = joint->parent; node != nullptr; node = node->parent) {
        if (!identity(*node)) {
          detail_ = "a node above joint " + std::string(joint->name) + " is not at the identity";
          return GltfLoad::Invalid;
        }
      }
    }
  }
  return GltfLoad::Ok;
}

std::string GltfModel::generator() const {
  return data_->gltf == nullptr || data_->gltf->asset.generator == nullptr
             ? std::string()
             : std::string(data_->gltf->asset.generator);
}

std::size_t GltfModel::joint_count() const noexcept {
  return data_->skin == nullptr ? 0U : data_->skin->joints_count;
}

std::string_view GltfModel::joint_name(std::size_t joint) const noexcept {
  return data_->skin->joints[joint]->name;
}

std::optional<std::size_t> GltfModel::joint_parent(std::size_t joint) const noexcept {
  return data_->joint_of(data_->skin->joints[joint]->parent);
}

NodeTransform GltfModel::joint_rest(std::size_t joint) const noexcept {
  return transform_of(*data_->skin->joints[joint]);
}

std::optional<std::array<float, 16>> GltfModel::inverse_bind(std::size_t joint) const noexcept {
  const cgltf_accessor* accessor = data_->skin->inverse_bind_matrices;
  if (accessor->type != cgltf_type_mat4 || accessor->component_type != cgltf_component_type_r_32f ||
      joint >= accessor->count) {
    return std::nullopt;
  }
  std::array<float, 16> m{};
  if (cgltf_accessor_read_float(accessor, joint, m.data(), m.size()) == 0) {
    return std::nullopt;
  }
  return m;
}

std::size_t GltfModel::primitive_count() const noexcept {
  return data_->mesh == nullptr ? 0U : data_->mesh->primitives_count;
}

bool GltfModel::primitive_is_triangles(std::size_t primitive) const noexcept {
  return data_->primitive(primitive).type == cgltf_primitive_type_triangles &&
         data_->primitive(primitive).indices != nullptr;
}

std::optional<std::string> GltfModel::primitive_unknown_attribute(std::size_t primitive) const {
  const cgltf_primitive& prim = data_->primitive(primitive);
  for (cgltf_size t = 0; t < prim.targets_count; ++t) {
    const cgltf_morph_target& target = prim.targets[t];
    for (cgltf_size a = 0; a < target.attributes_count; ++a) {
      if (target.attributes[a].type != cgltf_attribute_type_position) {
        const char* name = target.attributes[a].name;
        return "morph target " + std::to_string(t) + " " +
               std::string(name != nullptr ? name : "unnamed attribute");
      }
    }
  }
  for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
    const cgltf_attribute& attribute = prim.attributes[a];
    const bool known =
        ((attribute.type == cgltf_attribute_type_position ||
          attribute.type == cgltf_attribute_type_normal ||
          attribute.type == cgltf_attribute_type_tangent ||
          attribute.type == cgltf_attribute_type_color ||
          attribute.type == cgltf_attribute_type_joints ||
          attribute.type == cgltf_attribute_type_weights) &&
         attribute.index == 0) ||
        (attribute.type == cgltf_attribute_type_texcoord &&
         attribute.index <=
             (data_->static_mesh ? static_cast<cgltf_int>(kMaxStaticTexCoordSets) - 1 : 3));
    if (!known) {
      return std::string(attribute.name != nullptr ? attribute.name : "unnamed attribute");
    }
  }
  return std::nullopt;
}

bool GltfModel::has_attribute(std::size_t primitive, Attribute attribute) const noexcept {
  return data_->accessor(primitive, attribute) != nullptr;
}

std::string_view GltfModel::primitive_material_name(std::size_t primitive) const noexcept {
  const cgltf_material* material = data_->primitive(primitive).material;
  return material == nullptr || material->name == nullptr ? std::string_view{}
                                                          : std::string_view(material->name);
}

bool GltfModel::read_floats(std::size_t primitive, Attribute attribute,
                            std::vector<std::array<float, 2>>& out) const {
  return read_float_accessor(data_->accessor(primitive, attribute), cgltf_type_vec2, out);
}

bool GltfModel::read_floats(std::size_t primitive, Attribute attribute,
                            std::vector<std::array<float, 3>>& out) const {
  return read_float_accessor(data_->accessor(primitive, attribute), cgltf_type_vec3, out);
}

bool GltfModel::read_floats(std::size_t primitive, Attribute attribute,
                            std::vector<std::array<float, 4>>& out) const {
  return read_float_accessor(data_->accessor(primitive, attribute), cgltf_type_vec4, out);
}

bool GltfModel::read_joints(std::size_t primitive,
                            std::vector<std::array<std::uint32_t, 4>>& out) const {
  constexpr std::array<cgltf_component_type, 2> kTypes{cgltf_component_type_r_8u,
                                                       cgltf_component_type_r_16u};
  return read_uint4(data_->accessor(primitive, Attribute::Joints), kTypes, false, out);
}

bool GltfModel::read_weights(std::size_t primitive,
                             std::vector<std::array<std::uint32_t, 4>>& out) const {
  constexpr std::array<cgltf_component_type, 1> kTypes{cgltf_component_type_r_16u};
  return read_uint4(data_->accessor(primitive, Attribute::Weights), kTypes, true, out);
}

bool GltfModel::read_colors(std::size_t primitive,
                            std::vector<std::array<std::uint32_t, 4>>& out) const {
  constexpr std::array<cgltf_component_type, 1> kTypes{cgltf_component_type_r_8u};
  return read_uint4(data_->accessor(primitive, Attribute::Color0), kTypes, true, out);
}

bool GltfModel::read_indices(std::size_t primitive, std::vector<std::uint32_t>& out) const {
  out.clear();
  const cgltf_accessor* accessor = data_->primitive(primitive).indices;
  if (accessor == nullptr || accessor->type != cgltf_type_scalar) {
    return false;
  }
  out.resize(accessor->count);
  for (cgltf_size i = 0; i < accessor->count; ++i) {
    out[i] = static_cast<std::uint32_t>(cgltf_accessor_read_index(accessor, i));
  }
  return true;
}

bool GltfModel::has_texcoord(std::size_t primitive, std::uint32_t set) const noexcept {
  return data_->texcoord(primitive, set) != nullptr;
}

bool GltfModel::read_texcoord(std::size_t primitive, std::uint32_t set,
                              std::vector<std::array<float, 2>>& out) const {
  return read_float_accessor(data_->texcoord(primitive, set), cgltf_type_vec2, out);
}

std::optional<std::span<const std::byte>>
GltfModel::material_image(std::size_t primitive, MaterialTexture which) const noexcept {
  const cgltf_material* material = data_->primitive(primitive).material;
  if (material == nullptr) {
    return std::nullopt;
  }
  const cgltf_texture* texture = nullptr;
  switch (which) {
  case MaterialTexture::BaseColor:
    texture = material->has_pbr_metallic_roughness != 0
                  ? material->pbr_metallic_roughness.base_color_texture.texture
                  : nullptr;
    break;
  case MaterialTexture::Normal:
    texture = material->normal_texture.texture;
    break;
  case MaterialTexture::Occlusion:
    texture = material->occlusion_texture.texture;
    break;
  }
  if (texture == nullptr || texture->image == nullptr || texture->image->buffer_view == nullptr) {
    return std::nullopt;
  }
  const cgltf_buffer_view* view = texture->image->buffer_view;
  if (view->buffer == nullptr || view->buffer->data == nullptr ||
      view->offset + view->size > view->buffer->size) {
    return std::nullopt;
  }
  const auto* base = static_cast<const std::byte*>(view->buffer->data);
  return std::span<const std::byte>(base + view->offset, view->size);
}

std::size_t GltfModel::target_count(std::size_t primitive) const noexcept {
  return data_->primitive(primitive).targets_count;
}

std::vector<std::string> GltfModel::target_names() const {
  std::vector<std::string> names;
  if (data_->mesh == nullptr) {
    return names;
  }
  for (cgltf_size t = 0; t < data_->mesh->target_names_count; ++t) {
    const char* name = data_->mesh->target_names[t];
    names.emplace_back(name != nullptr ? name : "");
  }
  return names;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool GltfModel::read_target_positions(std::size_t primitive, std::size_t target,
                                      std::vector<std::array<float, 3>>& out) const {
  out.clear();
  const cgltf_primitive& prim = data_->primitive(primitive);
  if (target >= prim.targets_count) {
    return false;
  }
  const cgltf_morph_target& morph = prim.targets[target];
  for (cgltf_size a = 0; a < morph.attributes_count; ++a) {
    if (morph.attributes[a].type == cgltf_attribute_type_position) {
      return read_float_accessor(morph.attributes[a].data, cgltf_type_vec3, out);
    }
  }
  return false;
}

std::vector<GltfModel::SceneNode> GltfModel::scene_nodes() const {
  std::vector<SceneNode> nodes;
  const cgltf_data* gltf = data_->gltf;
  for (cgltf_size n = 0; n < gltf->nodes_count; ++n) {
    const cgltf_node& node = gltf->nodes[n];
    SceneNode out;
    out.name = node.name != nullptr ? std::string(node.name) : std::string();
    if (node.parent != nullptr) {
      out.parent = static_cast<std::size_t>(node.parent - gltf->nodes);
    }
    out.rest = transform_of(node);
    out.matrix = node.has_matrix != 0;
    out.content = node.mesh != nullptr || node.skin != nullptr || node.camera != nullptr ||
                  node.light != nullptr;
    nodes.push_back(std::move(out));
  }
  return nodes;
}

std::vector<GltfModel::NamedNode> GltfModel::named_nodes() const {
  std::vector<NamedNode> nodes;
  for (cgltf_size n = 0; n < data_->gltf->nodes_count; ++n) {
    const cgltf_node& node = data_->gltf->nodes[n];
    if (node.name != nullptr) {
      nodes.push_back({node.name, transform_of(node)});
    }
  }
  return nodes;
}

bool GltfModel::animation_channels(std::vector<AnimationChannel>& out) {
  out.clear();
  if (data_->gltf->animations_count != 1U) {
    detail_ = "animations " + std::to_string(data_->gltf->animations_count);
    return false;
  }
  const cgltf_animation& animation = data_->gltf->animations[0];
  for (cgltf_size c = 0; c < animation.channels_count; ++c) {
    const cgltf_animation_channel& channel = animation.channels[c];
    AnimationChannel read;
    if (channel.target_node == nullptr || channel.target_node->name == nullptr) {
      detail_ = "channel " + std::to_string(c) + " targets no named node";
      return false;
    }
    read.node = channel.target_node->name;
    cgltf_type value_type = cgltf_type_vec3;
    switch (channel.target_path) {
    case cgltf_animation_path_type_translation:
      read.path = ChannelPath::Translation;
      break;
    case cgltf_animation_path_type_rotation:
      read.path = ChannelPath::Rotation;
      value_type = cgltf_type_vec4;
      break;
    case cgltf_animation_path_type_scale:
      read.path = ChannelPath::Scale;
      break;
    default:
      detail_ = "channel " + std::to_string(c) + " of " + read.node + " is not a transform";
      return false;
    }
    const cgltf_animation_sampler* sampler = channel.sampler;
    read.linear = sampler->interpolation == cgltf_interpolation_type_linear;
    const cgltf_accessor* input = sampler->input;
    const cgltf_accessor* output = sampler->output;
    if (input->type != cgltf_type_scalar || input->component_type != cgltf_component_type_r_32f ||
        output->type != value_type || output->component_type != cgltf_component_type_r_32f ||
        output->count != input->count) {
      detail_ = "channel " + std::to_string(c) + " of " + read.node + " has unread accessors";
      return false;
    }
    const std::size_t width = value_type == cgltf_type_vec4 ? 4U : 3U;
    read.times.resize(input->count);
    read.values.resize(output->count * width);
    for (cgltf_size k = 0; k < input->count; ++k) {
      if (cgltf_accessor_read_float(input, k, &read.times[k], 1) == 0 ||
          cgltf_accessor_read_float(output, k, &read.values[k * width], width) == 0) {
        detail_ = "channel " + std::to_string(c) + " of " + read.node + " does not read";
        return false;
      }
    }
    out.push_back(std::move(read));
  }
  return true;
}

// ---- JSON ----------------------------------------------------------------

namespace {
yyjson_val* val(void* value) { return static_cast<yyjson_val*>(value); }
} // namespace

JsonValue JsonValue::member(std::string_view key) const noexcept {
  if (value_ == nullptr || !yyjson_is_obj(val(value_))) {
    return JsonValue{};
  }
  return JsonValue(yyjson_obj_getn(val(value_), key.data(), key.size()));
}

bool JsonValue::is_object() const noexcept {
  return value_ != nullptr && yyjson_is_obj(val(value_));
}

bool JsonValue::is_array() const noexcept {
  return value_ != nullptr && yyjson_is_arr(val(value_));
}

bool JsonValue::is_null() const noexcept {
  return value_ != nullptr && yyjson_is_null(val(value_));
}

std::size_t JsonValue::array_size() const noexcept {
  return value_ != nullptr && yyjson_is_arr(val(value_)) ? yyjson_arr_size(val(value_)) : 0U;
}

JsonValue JsonValue::element(std::size_t index) const noexcept {
  if (index >= array_size()) {
    return JsonValue{};
  }
  return JsonValue(yyjson_arr_get(val(value_), index));
}

std::optional<std::uint64_t> JsonValue::as_uint() const noexcept {
  if (value_ == nullptr) {
    return std::nullopt;
  }
  if (yyjson_is_uint(val(value_))) {
    return yyjson_get_uint(val(value_));
  }
  if (yyjson_is_sint(val(value_)) && yyjson_get_sint(val(value_)) >= 0) {
    return static_cast<std::uint64_t>(yyjson_get_sint(val(value_)));
  }
  return std::nullopt;
}

std::optional<std::int64_t> JsonValue::as_int() const noexcept {
  if (value_ == nullptr || !yyjson_is_int(val(value_))) {
    return std::nullopt;
  }
  if (yyjson_is_uint(val(value_))) {
    const std::uint64_t value = yyjson_get_uint(val(value_));
    if (value > static_cast<std::uint64_t>(INT64_MAX)) {
      return std::nullopt;
    }
    return static_cast<std::int64_t>(value);
  }
  return yyjson_get_sint(val(value_));
}

std::optional<bool> JsonValue::as_bool() const noexcept {
  if (value_ == nullptr || !yyjson_is_bool(val(value_))) {
    return std::nullopt;
  }
  return yyjson_get_bool(val(value_));
}

std::optional<double> JsonValue::as_number() const noexcept {
  if (value_ == nullptr || !yyjson_is_num(val(value_))) {
    return std::nullopt;
  }
  return yyjson_get_num(val(value_));
}

std::optional<std::string_view> JsonValue::as_string() const noexcept {
  if (value_ == nullptr || !yyjson_is_str(val(value_))) {
    return std::nullopt;
  }
  return std::string_view(yyjson_get_str(val(value_)), yyjson_get_len(val(value_)));
}

void JsonValue::for_each_member(
    const std::function<void(std::string_view, const JsonValue&)>& visit) const {
  if (!is_object()) {
    return;
  }
  yyjson_obj_iter iter = yyjson_obj_iter_with(val(value_));
  for (yyjson_val* key = yyjson_obj_iter_next(&iter); key != nullptr;
       key = yyjson_obj_iter_next(&iter)) {
    const JsonValue value(yyjson_obj_iter_get_val(key));
    visit(std::string_view(yyjson_get_str(key), yyjson_get_len(key)), value);
  }
}

JsonDocument::JsonDocument(std::span<const std::byte> bytes) {
  std::vector<char> copy(bytes.size());
  std::memcpy(copy.data(), bytes.data(), bytes.size());
  document_ = yyjson_read(copy.data(), copy.size(), 0);
}

JsonDocument::~JsonDocument() {
  if (document_ != nullptr) {
    yyjson_doc_free(static_cast<yyjson_doc*>(document_));
  }
}

JsonValue JsonDocument::root() const noexcept {
  if (document_ == nullptr) {
    return JsonValue{};
  }
  return JsonValue(yyjson_doc_get_root(static_cast<yyjson_doc*>(document_)));
}

} // namespace bw::content_converter::parsers
