#include "bw/rendering/geometry/bone_buffer.hpp"

#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/resources.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/rendering/geometry/bone_buffer.hpp.
//
// Each range keeps three marks: uploaded since begin_frame (UploadedTwice),
// a slot changed since the last declared upload, and both slots changed
// since then, which a new range starts with: its identity slots reach the
// device on the first declared upload after it, so a range that is never
// uploaded is read as the identity on the device as on the CPU.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Renderer/Private/Skinning/SkinningSceneExtension.cpp:448-486, 1120
// Omitted: the pooled per-section buffers and bone subsets of
// GPUSkinVertexFactory.cpp:190-223, 303; one range holds the whole
// skeleton.
// Omitted: the moving and release of ranges (SkinningSceneExtension.cpp:
// 1835-1842, 1936-1946) and the transform providers (:106-110, 501-625);
// no range moves or leaves alone and every pose is animation's.
namespace bw::geometry {
namespace {

constexpr std::uint8_t kUploadedThisFrame = 1U << 0U;
constexpr std::uint8_t kSlotChanged = 1U << 1U;
constexpr std::uint8_t kBothChanged = 1U << 2U;
constexpr std::uint64_t kTransformBytes = std::uint64_t{kBoneTransformFloats} * sizeof(float);
constexpr std::uint64_t kMinimumBufferBytes = 16;

constexpr std::array<float, kBoneTransformFloats> kIdentity{1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F,
                                                            0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};

} // namespace

// The private members declare_bone_upload reads and clears.
struct BoneBufferUpload {
  static std::vector<BoneRange>& ranges(BoneBuffer& b) noexcept { return b.ranges_; }
  static std::vector<std::uint8_t>& slot_bits(BoneBuffer& b) noexcept { return b.slot_bits_; }
  static std::vector<std::uint8_t>& marks(BoneBuffer& b) noexcept { return b.marks_; }
  static const std::vector<float>& floats(const BoneBuffer& b) noexcept { return b.floats_; }
};

namespace {

// The range's position in allocation order, or ranges.size().
std::size_t find_range(const std::vector<BoneRange>& ranges, BoneRange range) noexcept {
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    if (ranges[i] == range) {
      return i;
    }
  }
  return ranges.size();
}

} // namespace

BoneBuffer::BoneBuffer(std::uint32_t capacity_transforms)
    : capacity_(capacity_transforms),
      floats_(std::size_t{capacity_transforms} * kBoneTransformFloats, 0.0F) {}

BoneBufferError BoneBuffer::allocate(std::uint32_t bone_count, BoneRange& range) {
  if (bone_count == 0U) {
    return BoneBufferError::CountInvalid;
  }
  const std::uint64_t needed = 2ULL * bone_count;
  if (needed > std::uint64_t{capacity_} - used_) {
    return BoneBufferError::Full;
  }
  range = BoneRange{used_, bone_count};
  for (std::uint64_t t = 0; t < needed; ++t) {
    std::copy(kIdentity.begin(), kIdentity.end(),
              floats_.begin() + static_cast<std::ptrdiff_t>((used_ + t) * kBoneTransformFloats));
  }
  used_ += static_cast<std::uint32_t>(needed);
  ranges_.push_back(range);
  slot_bits_.push_back(0U);
  marks_.push_back(kBothChanged);
  return BoneBufferError::None;
}

void BoneBuffer::begin_frame() noexcept {
  for (std::size_t i = 0; i < ranges_.size(); ++i) {
    const std::uint8_t current = slot_bits_[i] & 1U;
    slot_bits_[i] = static_cast<std::uint8_t>(current | (current << 1U));
    marks_[i] = static_cast<std::uint8_t>(marks_[i] & ~kUploadedThisFrame);
  }
}

BoneBufferError BoneBuffer::upload(BoneRange range, std::span<const float> transforms) {
  const std::size_t index = find_range(ranges_, range);
  if (index == ranges_.size()) {
    return BoneBufferError::RangeInvalid;
  }
  if (transforms.size() != std::size_t{range.bone_count} * kBoneTransformFloats) {
    return BoneBufferError::SizeMismatch;
  }
  if ((marks_[index] & kUploadedThisFrame) != 0U) {
    return BoneBufferError::UploadedTwice;
  }
  const std::uint8_t previous = slot_bits_[index] & 1U;
  const auto current = static_cast<std::uint8_t>(previous ^ 1U);
  slot_bits_[index] = static_cast<std::uint8_t>(current | (previous << 1U));
  const std::size_t first =
      (std::size_t{range.first} + (std::size_t{current} * range.bone_count)) * kBoneTransformFloats;
  std::copy(transforms.begin(), transforms.end(),
            floats_.begin() + static_cast<std::ptrdiff_t>(first));
  marks_[index] = static_cast<std::uint8_t>(marks_[index] | kUploadedThisFrame | kSlotChanged);
  return BoneBufferError::None;
}

std::uint32_t BoneBuffer::slots(BoneRange range) const noexcept {
  return slot_bits_[find_range(ranges_, range)];
}

std::span<const float> BoneBuffer::transforms(BoneRange range, std::uint32_t slot) const noexcept {
  const std::size_t first =
      (std::size_t{range.first} + (std::size_t{slot} * range.bone_count)) * kBoneTransformFloats;
  return std::span<const float>(floats_).subspan(first, std::size_t{range.bone_count} *
                                                            kBoneTransformFloats);
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/GPUSkinVertexFactory.cpp:190-223, 296-320
BoneUploadFailure declare_bone_upload(rhi::Device& device, BoneBuffer& buffer, BoneBufferGpu& gpu,
                                      graph::FrameGraph& graph) {
  // Every device object first, so a refusal declares nothing.
  if (!gpu.buffer) {
    rhi::BufferDescription description{};
    description.size =
        std::max(std::uint64_t{buffer.capacity()} * kTransformBytes, kMinimumBufferBytes);
    description.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDestination;
    description.initial_access = rhi::kShaderResourceMask;
    description.debug_name = "geometry feed bone buffer";
    rhi::BufferResult created = device.create_buffer(description);
    if (!created.ok()) {
      return {created.error(), std::string(created.detail())};
    }
    rhi::ShaderResourceViewResult viewed =
        device.create_shader_resource_view(created.value(), rhi::BufferViewDescription{});
    if (!viewed.ok()) {
      return {viewed.error(), std::string(viewed.detail())};
    }
    gpu.buffer = std::move(created.value());
    gpu.view = std::move(viewed.value());
  }
  std::vector<BoneRange>& ranges = BoneBufferUpload::ranges(buffer);
  std::vector<std::uint8_t>& marks = BoneBufferUpload::marks(buffer);
  const std::vector<std::uint8_t>& slot_bits = BoneBufferUpload::slot_bits(buffer);
  const std::vector<float>& floats = BoneBufferUpload::floats(buffer);
  std::vector<BoneBufferGpu::Run> runs;
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    const BoneRange range = ranges[i];
    if ((marks[i] & kBothChanged) != 0U) {
      runs.push_back(BoneBufferGpu::Run{range.first, 2U * range.bone_count});
    } else if ((marks[i] & kSlotChanged) != 0U) {
      runs.push_back(BoneBufferGpu::Run{range.first + ((slot_bits[i] & 1U) * range.bone_count),
                                        range.bone_count});
    }
  }
  rhi::Ref<rhi::Buffer> upload;
  if (!runs.empty()) {
    std::vector<std::byte> packed;
    for (const BoneBufferGpu::Run& run : runs) {
      const auto bytes = std::as_bytes(
          std::span<const float>(floats).subspan(std::size_t{run.first} * kBoneTransformFloats,
                                                 std::size_t{run.count} * kBoneTransformFloats));
      packed.insert(packed.end(), bytes.begin(), bytes.end());
    }
    rhi::BufferDescription description{};
    description.size = packed.size();
    description.usage = rhi::BufferUsage::CopySource;
    description.initial_access = rhi::Access::CopySource;
    description.debug_name = "geometry feed bone upload";
    rhi::BufferResult created = device.create_buffer(description, packed);
    if (!created.ok()) {
      return {created.error(), std::string(created.detail())};
    }
    upload = std::move(created.value());
  }

  gpu.handle = graph.import_buffer(
      graph::ImportedBuffer{gpu.buffer.get(), rhi::kShaderResourceMask, rhi::kShaderResourceMask});
  graph.mark_history(gpu.handle);
  gpu.runs = std::move(runs);
  gpu.upload = std::move(upload);
  gpu.upload_handle = {};
  if (gpu.runs.empty()) {
    return {};
  }
  gpu.upload_handle = graph.import_buffer(
      graph::ImportedBuffer{gpu.upload.get(), rhi::Access::CopySource, rhi::Access::CopySource});
  const std::array<graph::BufferUse, 2> uses{
      graph::BufferUse{gpu.handle, graph::Access::CopyDestination},
      graph::BufferUse{gpu.upload_handle, graph::Access::CopySource}};
  graph.add_pass(graph::PassDeclaration{
      "geometry feed bone upload", graph::PassKind::Copy, {}, uses, gpu.record});
  for (std::uint8_t& mark : marks) {
    mark = static_cast<std::uint8_t>(mark & ~(kSlotChanged | kBothChanged));
  }
  return {};
}

void BoneBufferGpu::Record::operator()(graph::RecordContext& context) const {
  rhi::Buffer* source = context.buffer(gpu->upload_handle);
  rhi::Buffer* destination = context.buffer(gpu->handle);
  std::uint64_t offset = 0;
  for (const Run& run : gpu->runs) {
    const std::uint64_t bytes = std::uint64_t{run.count} * kTransformBytes;
    context.list().copy_buffer(
        *source, *destination,
        rhi::BufferCopy{offset, std::uint64_t{run.first} * kTransformBytes, bytes});
    offset += bytes;
  }
}

} // namespace bw::geometry
