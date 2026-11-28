#include "bw/content_converter/clip_reader.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bytes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the out-of-line part of bw/content_converter/clip_reader.hpp.
//
// Readings of the header that the code encodes:
//   A failure names the first rule broken in reading order (header, map,
//   flags and offsets, then each track in track order); `index` is the
//   track (motion) or channel (shape, material) concerned, 0 for the
//   header.
//   A motion map entry below -1 is TrackMapInvalid. A compress track that
//   does not start with its tag is BadMagic for that track.
//   A descriptor's format word 0x46000000 is 32-bit floats; any other
//   value is half-floats. A rotation of half-floats has 8 bytes a key and
//   one of floats 16; a translation or scale must be floats with 12.
//   A keyed channel's constant is the track's stored constant (compress)
//   or the identity rotation, zero translation and unit scale
//   (nocompress); the sampler reads keys, not the constant, for it.
//   A shape or material channel whose track offset is 0 has no track. A
//   material channel with a track and no name in the list is NameInvalid
//   for that channel.
namespace bw::content_converter {

namespace {

constexpr std::array<char, 4> kCompressMagic{'7', 'B', 'A', '\0'};
constexpr std::array<char, 4> kNocompressMagic{'_', 'B', 'A', 'B'};
constexpr std::array<char, 4> kTrackTag{'\0', 'D', 'A', 'G'};
constexpr std::array<char, 4> kShapeMagic{'_', 'S', 'A', 'B'};
constexpr std::array<char, 4> kMaterialMagic{'M', 'T', 'A', 'B'};
constexpr std::array<char, 4> kNameListMagic{'C', 'I', 'L', 'B'};
constexpr std::uint32_t kFloatFormat = 0x46000000U;
constexpr std::size_t kClipHeaderBytes = 0x18;
constexpr std::size_t kCompressTrackBytes = 0x38;
constexpr std::size_t kDescriptorBytes = 32;
constexpr std::size_t kNocompressTrackBytes = 28;
constexpr std::size_t kNocompressKeyFloats = 10;
constexpr std::size_t kShapeTrackBytes = 28;
constexpr std::size_t kMaterialTrackBytes = 32;
constexpr std::size_t kChannelNameBytes = 32;
constexpr std::size_t kNameEntryBytes = 40;
constexpr std::size_t kMaterialKeyBytes = 8;

ClipReadFailure fail(ClipReadError error, std::uint32_t index = 0) noexcept {
  return {error, index};
}

// `count` 32-bit floats from byte `at`.
struct FloatArray {
  std::size_t at{};
  std::size_t count{};
};
std::vector<float> floats(std::span<const std::byte> data, FloatArray array) {
  std::vector<float> out(array.count);
  for (std::size_t i = 0; i < array.count; ++i) {
    out[i] = bytes::f32(data, array.at + (i * 4U));
  }
  return out;
}

// A track's place in the payload and its index in the clip's track table.
struct TrackAt {
  std::uint32_t offset{};
  std::uint32_t index{};
};

// A keyed track: its key count and where its times and values start.
struct Keys {
  std::uint32_t count{};
  std::uint32_t times{};
  std::uint32_t values{};
};

std::vector<std::byte> float_bytes(const std::vector<float>& values) {
  const std::span<const std::byte> view = std::as_bytes(std::span(values));
  return {view.begin(), view.end()};
}

std::vector<std::byte> copy(std::span<const std::byte> data, std::size_t at, std::size_t count) {
  const std::span<const std::byte> view = data.subspan(at, count);
  return {view.begin(), view.end()};
}

ClipChannelData constant_channel(animation::ClipKeyEncoding encoding, std::array<float, 4> value) {
  ClipChannelData channel;
  channel.encoding = encoding;
  channel.constant = value;
  return channel;
}

enum class Slot : std::uint8_t { Scale, Rotation, Translation };

// One compress descriptor's keys into `out`, which holds the constant.
ClipReadFailure read_descriptor(std::span<const std::byte> data, std::uint32_t at, Slot slot,
                                std::uint32_t track, ClipChannelData& out) {
  using E = ClipReadError;
  if (!bytes::within(at, kDescriptorBytes, data.size())) {
    return fail(E::Truncated, track);
  }
  const bool halfs = bytes::u32(data, at) != kFloatFormat;
  const std::uint32_t count = bytes::u32(data, at + 8U);
  const std::uint32_t per_key = bytes::u32(data, at + 12U);
  const std::uint32_t times = bytes::u32(data, at + 24U);
  const std::uint32_t values = bytes::u32(data, at + 28U);
  if (slot == Slot::Rotation) {
    out.encoding = halfs ? animation::ClipKeyEncoding::Half4 : animation::ClipKeyEncoding::Float4;
  } else {
    out.encoding = animation::ClipKeyEncoding::Float3;
  }
  if ((slot != Slot::Rotation && halfs) || per_key != animation::key_bytes(out.encoding)) {
    return fail(E::ChannelFormatUnsupported, track);
  }
  if (count == 0U) {
    return fail(E::KeyCountInvalid, track);
  }
  if (!bytes::within(times, std::uint64_t{count} * 4U, data.size()) ||
      !bytes::within(values, std::uint64_t{count} * per_key, data.size())) {
    return fail(E::Truncated, track);
  }
  out.times = floats(data, {times, count});
  out.values = copy(data, values, std::size_t{count} * per_key);
  return {};
}

ClipReadFailure read_compress_track(std::span<const std::byte> data, TrackAt place,
                                    ClipTrackData& out) {
  using E = ClipReadError;
  const std::uint32_t at = place.offset;
  const std::uint32_t track = place.index;
  if (!bytes::within(at, kCompressTrackBytes, data.size())) {
    return fail(E::Truncated, track);
  }
  if (bytes::tag(data, at) != kTrackTag) {
    return fail(E::BadMagic, track);
  }
  const auto f = [&](std::size_t offset) { return bytes::f32(data, at + offset); };
  out.scale = constant_channel(animation::ClipKeyEncoding::Float3, {f(4), f(8), f(12), 0.0F});
  out.rotation =
      constant_channel(animation::ClipKeyEncoding::Float4, {f(0x10), f(0x14), f(0x18), f(0x1c)});
  out.translation =
      constant_channel(animation::ClipKeyEncoding::Float3, {f(0x20), f(0x24), f(0x28), 0.0F});
  const std::array<std::pair<Slot, ClipChannelData*>, 3> slots{
      {{Slot::Scale, &out.scale},
       {Slot::Rotation, &out.rotation},
       {Slot::Translation, &out.translation}}};
  for (std::size_t s = 0; s < slots.size(); ++s) {
    const std::uint32_t descriptor = bytes::u32(data, at + 0x2cU + (s * 4U));
    if (descriptor == 0U) {
      continue;
    }
    if (const ClipReadFailure r =
            read_descriptor(data, descriptor, slots[s].first, track, *slots[s].second);
        !r.ok()) {
      return r;
    }
  }
  return {};
}

ClipReadFailure read_nocompress_track(std::span<const std::byte> data, TrackAt place,
                                      ClipTrackData& out) {
  using E = ClipReadError;
  const std::uint32_t at = place.offset;
  const std::uint32_t track = place.index;
  if (!bytes::within(at, kNocompressTrackBytes, data.size())) {
    return fail(E::Truncated, track);
  }
  const std::uint32_t count = bytes::u32(data, at + 8U);
  const std::uint32_t times = bytes::u32(data, at + 20U);
  const std::uint32_t values = bytes::u32(data, at + 24U);
  if (count == 0U) {
    return fail(E::KeyCountInvalid, track);
  }
  if (!bytes::within(times, std::uint64_t{count} * 4U, data.size()) ||
      !bytes::within(values, std::uint64_t{count} * kNocompressKeyFloats * 4U, data.size())) {
    return fail(E::Truncated, track);
  }
  out.rotation = constant_channel(animation::ClipKeyEncoding::Float4, {0.0F, 0.0F, 0.0F, 1.0F});
  out.translation = constant_channel(animation::ClipKeyEncoding::Float3, {});
  out.scale = constant_channel(animation::ClipKeyEncoding::Float3, {1.0F, 1.0F, 1.0F, 0.0F});
  const std::vector<float> time = floats(data, {times, count});
  for (ClipChannelData* channel : {&out.rotation, &out.translation, &out.scale}) {
    channel->times = time;
  }
  for (std::uint32_t k = 0; k < count; ++k) {
    const std::size_t key = values + (std::size_t{k} * kNocompressKeyFloats * 4U);
    const auto append = [&](ClipChannelData& channel, std::size_t first, std::size_t length) {
      const std::span<const std::byte> part = data.subspan(key + (first * 4U), length * 4U);
      channel.values.insert(channel.values.end(), part.begin(), part.end());
    };
    append(out.rotation, 0, 4);
    append(out.translation, 4, 3);
    append(out.scale, 7, 3);
  }
  return {};
}

// One f32 of each key: keys `stride` bytes apart, the value `component`
// floats into the key.
struct KeyFloat {
  std::size_t stride{};
  std::size_t component{};
};

// A weight track of `keys`, one f32 value a key as `value` places it.
ClipWeightTrackData weight_track(std::span<const std::byte> data, std::string name, Keys keys,
                                 KeyFloat value) {
  ClipWeightTrackData track;
  track.name = std::move(name);
  track.channel.encoding = animation::ClipKeyEncoding::Float1;
  track.channel.times = floats(data, {keys.times, keys.count});
  std::vector<float> weights(keys.count);
  for (std::uint32_t k = 0; k < keys.count; ++k) {
    weights[k] = bytes::f32(data, keys.values + (k * value.stride) + (value.component * 4U));
  }
  track.channel.values = float_bytes(weights);
  return track;
}

// conversion.hpp, "Space": a rotation (x, y, z, w) becomes (-x, -y, z, w)
// and a translation (x, y, z) becomes (x, y, -z), constants and keys; a
// float or half is negated by its sign bit, its top bit, so a half key
// keeps its encoding. Scale is kept.
void flip_sign(std::vector<std::byte>& values, std::size_t at) { values[at] ^= std::byte{0x80}; }
void mirror_track(ClipTrackData& track) {
  ClipChannelData& rotation = track.rotation;
  rotation.constant[0] = -rotation.constant[0];
  rotation.constant[1] = -rotation.constant[1];
  const std::size_t rotation_key = animation::key_bytes(rotation.encoding);
  const std::size_t component = rotation.encoding == animation::ClipKeyEncoding::Half4 ? 2U : 4U;
  for (std::size_t key = 0; key + rotation_key <= rotation.values.size(); key += rotation_key) {
    flip_sign(rotation.values, key + component - 1U);
    flip_sign(rotation.values, key + (2U * component) - 1U);
  }
  ClipChannelData& translation = track.translation;
  translation.constant[2] = -translation.constant[2];
  const std::size_t translation_key = animation::key_bytes(translation.encoding);
  for (std::size_t key = 0; key + translation_key <= translation.values.size();
       key += translation_key) {
    flip_sign(translation.values, key + 11U);
  }
}

// The shape and material clips' shared header: end, rate and the channel
// count, with the track offset table at `table`.
struct WeightClipHeader {
  std::uint32_t channels{};
  std::size_t table{};
};

} // namespace

ClipReadFailure read_motion_clip(std::span<const std::byte> payload,
                                 std::uint32_t skeleton_bone_count, ClipAssetData& out) {
  using E = ClipReadError;
  out = {};
  if (payload.size() < kClipHeaderBytes) {
    return fail(payload.size() >= 4U && (bytes::tag(payload, 0) == kCompressMagic ||
                                         bytes::tag(payload, 0) == kNocompressMagic)
                    ? E::Truncated
                    : E::BadMagic);
  }
  const std::array<char, 4> magic = bytes::tag(payload, 0);
  if (magic != kCompressMagic && magic != kNocompressMagic) {
    return fail(E::BadMagic);
  }
  const std::uint32_t bones = bytes::u32(payload, 0x14);
  if (!bytes::within(kClipHeaderBytes, std::uint64_t{bones} * 8U, payload.size())) {
    return fail(E::Truncated);
  }
  if (bones != skeleton_bone_count) {
    return fail(E::BoneCountMismatch);
  }
  std::vector<std::int32_t> map(bones);
  std::int32_t highest = -1;
  for (std::uint32_t b = 0; b < bones; ++b) {
    map[b] = bytes::i32(payload, kClipHeaderBytes + (std::size_t{b} * 4U));
    if (map[b] < -1) {
      return fail(E::TrackMapInvalid);
    }
    highest = std::max(highest, map[b]);
  }
  const auto track_count = static_cast<std::uint32_t>(highest + 1);
  std::vector<bool> taken(track_count, false);
  for (const std::int32_t entry : map) {
    if (entry >= 0) {
      if (taken[static_cast<std::size_t>(entry)]) {
        return fail(E::TrackMapInvalid, static_cast<std::uint32_t>(entry));
      }
      taken[static_cast<std::size_t>(entry)] = true;
    }
  }
  const std::size_t offsets = kClipHeaderBytes + (std::size_t{bones} * 8U);
  if (!bytes::within(offsets, std::uint64_t{track_count} * 4U, payload.size())) {
    return fail(E::Truncated);
  }
  out.bone_count = bones;
  out.end = bytes::f32(payload, 8);
  out.rate = bytes::f32(payload, 12);
  out.loops = bytes::u32(payload, 0x10) != 0U;
  out.interpolation = animation::ClipInterpolation::Linear;
  for (std::uint32_t b = 0; b < bones; ++b) {
    if (map[b] < 0) {
      continue;
    }
    const auto track = static_cast<std::uint32_t>(map[b]);
    const std::uint32_t at = bytes::u32(payload, offsets + (std::size_t{track} * 4U));
    ClipTrackData data;
    data.bone = b;
    const ClipReadFailure r = magic == kCompressMagic
                                  ? read_compress_track(payload, {at, track}, data)
                                  : read_nocompress_track(payload, {at, track}, data);
    if (!r.ok()) {
      return r;
    }
    mirror_track(data);
    out.tracks.push_back(std::move(data));
  }
  return {};
}

namespace {

ClipReadFailure read_weight_header(std::span<const std::byte> payload,
                                   const std::array<char, 4>& magic, std::size_t names_bytes,
                                   bool loops, ClipAssetData& out, WeightClipHeader& header) {
  using E = ClipReadError;
  out = {};
  if (payload.size() < kClipHeaderBytes) {
    return fail(payload.size() >= 4U && bytes::tag(payload, 0) == magic ? E::Truncated
                                                                        : E::BadMagic);
  }
  if (bytes::tag(payload, 0) != magic) {
    return fail(E::BadMagic);
  }
  header.channels = bytes::u32(payload, 0x14);
  header.table = kClipHeaderBytes + (std::size_t{header.channels} * names_bytes);
  if (!bytes::within(kClipHeaderBytes, std::uint64_t{header.channels} * (names_bytes + 4U),
                     payload.size())) {
    return fail(E::Truncated);
  }
  out.end = bytes::f32(payload, 8);
  out.rate = bytes::f32(payload, 12);
  out.loops = loops;
  out.interpolation = animation::ClipInterpolation::Linear;
  return {};
}

} // namespace

ClipReadFailure read_shape_clip(std::span<const std::byte> payload, bool loops,
                                ClipAssetData& out) {
  using E = ClipReadError;
  WeightClipHeader header;
  if (const ClipReadFailure r =
          read_weight_header(payload, kShapeMagic, kChannelNameBytes, loops, out, header);
      !r.ok()) {
    return r;
  }
  for (std::uint32_t c = 0; c < header.channels; ++c) {
    const std::uint32_t at = bytes::u32(payload, header.table + (std::size_t{c} * 4U));
    if (at == 0U) {
      continue;
    }
    const bytes::CString name = bytes::c_string(
        payload.subspan(kClipHeaderBytes + (std::size_t{c} * kChannelNameBytes), kChannelNameBytes),
        0);
    if (!name.found || name.text.empty()) {
      return fail(E::NameInvalid, c);
    }
    if (!bytes::within(at, kShapeTrackBytes, payload.size())) {
      return fail(E::Truncated, c);
    }
    const std::uint32_t count = bytes::u32(payload, at + 8U);
    const std::uint32_t times = bytes::u32(payload, at + 20U);
    const std::uint32_t values = bytes::u32(payload, at + 24U);
    if (count == 0U) {
      return fail(E::KeyCountInvalid, c);
    }
    if (!bytes::within(times, std::uint64_t{count} * 4U, payload.size()) ||
        !bytes::within(values, std::uint64_t{count} * 4U, payload.size())) {
      return fail(E::Truncated, c);
    }
    out.weight_tracks.push_back(
        weight_track(payload, std::string(name.text), {count, times, values}, {4U, 0U}));
  }
  return {};
}

ClipReadFailure read_material_clip(std::span<const std::byte> payload,
                                   std::span<const std::byte> names, bool loops,
                                   ClipAssetData& out) {
  using E = ClipReadError;
  WeightClipHeader header;
  if (const ClipReadFailure r = read_weight_header(payload, kMaterialMagic, 0U, loops, out, header);
      !r.ok()) {
    return r;
  }
  if (names.size() < 8U || bytes::tag(names, 0) != kNameListMagic) {
    return fail(names.size() >= 4U && bytes::tag(names, 0) == kNameListMagic ? E::Truncated
                                                                             : E::BadMagic);
  }
  const std::uint32_t entries = bytes::u32(names, 4);
  if (!bytes::within(8U, std::uint64_t{entries} * kNameEntryBytes, names.size())) {
    return fail(E::Truncated);
  }
  std::vector<std::string_view> channel_names(header.channels);
  for (std::uint32_t e = 0; e < entries; ++e) {
    const std::size_t at = 8U + (std::size_t{e} * kNameEntryBytes);
    const std::uint32_t channel = bytes::u32(names, at + 36U);
    const bytes::CString name = bytes::c_string(names.subspan(at + 4U, kChannelNameBytes), 0);
    if (channel >= header.channels || !name.found || name.text.empty()) {
      return fail(E::NameInvalid, channel);
    }
    channel_names[channel] = name.text;
  }
  // Each written name's channel, so a second channel of one name is
  // compared with the first.
  std::vector<std::pair<std::string_view, std::uint32_t>> written;
  for (std::uint32_t c = 0; c < header.channels; ++c) {
    const std::uint32_t at = bytes::u32(payload, header.table + (std::size_t{c} * 4U));
    if (at == 0U) {
      continue;
    }
    if (channel_names[c].empty()) {
      return fail(E::NameInvalid, c);
    }
    if (!bytes::within(at, kMaterialTrackBytes, payload.size())) {
      return fail(E::Truncated, c);
    }
    const std::uint32_t count = bytes::u32(payload, at + 8U);
    const std::uint32_t stride = bytes::u32(payload, at + 12U);
    const std::uint32_t times = bytes::u32(payload, at + 24U);
    const std::uint32_t values = bytes::u32(payload, at + 28U);
    if (stride != kMaterialKeyBytes) {
      return fail(E::ChannelFormatUnsupported, c);
    }
    if (count == 0U) {
      return fail(E::KeyCountInvalid, c);
    }
    if (!bytes::within(times, std::uint64_t{count} * 4U, payload.size()) ||
        !bytes::within(values, std::uint64_t{count} * kMaterialKeyBytes, payload.size())) {
      return fail(E::Truncated, c);
    }
    ClipWeightTrackData u = weight_track(payload, std::string(channel_names[c]) + ".u",
                                         {count, times, values}, {kMaterialKeyBytes, 0U});
    ClipWeightTrackData v = weight_track(payload, std::string(channel_names[c]) + ".v",
                                         {count, times, values}, {kMaterialKeyBytes, 1U});
    const auto same = std::find_if(written.begin(), written.end(),
                                   [&](const auto& w) { return w.first == channel_names[c]; });
    if (same != written.end()) {
      const ClipWeightTrackData& first = out.weight_tracks[same->second];
      const ClipWeightTrackData& second = out.weight_tracks[same->second + 1U];
      if (first.channel.times != u.channel.times || first.channel.values != u.channel.values ||
          second.channel.values != v.channel.values) {
        return fail(E::ChannelNamesDiffer, c);
      }
      continue;
    }
    written.emplace_back(channel_names[c], static_cast<std::uint32_t>(out.weight_tracks.size()));
    out.weight_tracks.push_back(std::move(u));
    out.weight_tracks.push_back(std::move(v));
  }
  return {};
}

} // namespace bw::content_converter
