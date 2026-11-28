#include "bw/rendering/materials/material_buffer.hpp"

#include "bw/memory/alignment.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/rendering/materials/material_buffer.hpp.
//
// Contract, with the readings the header leaves to the implementation:
//   - Capacity: at least shaders::kBlockAlignment and a multiple of it.
//   - add places a block at align_up(used, kBlockAlignment); used becomes
//     the block's end.
//   - A write locks exactly the range, copies the block and unlocks; the
//     CPU copy is updated only after the unlock succeeds, so a failed write
//     leaves the copy and the placement as they were.
//   - add appends each range it returns to slots_, so slots_ is in offset
//     order; update finds the slot there by binary search on the offset and
//     accepts it only when offset and size both match. Any other slot, a
//     forged one inside the placed bytes included, is SlotInvalid, as is a
//     slot whose size differs from the instance's block. queue finds the
//     slot the same way.
//   - The buffer is imported into each frame entering and leaving
//     ShaderResourcePixel, the access it is created in, so it leaves every
//     frame as it entered the first.
//   - A declared upload packs the queued blocks, in the order first queued,
//     into one new buffer made with them as its initial data; the Copy pass
//     copies the k-th block from the sum of the earlier blocks' sizes to its
//     range. The bytes packed are what the CPU copy holds at the
//     declaration, the last value queued for each range.
//
// A block is refilled when its values change, then reused by every draw.
// Every block is a range of one buffer, not a buffer of its own, which is
// what lets a draw name it by index and offset.
namespace bw::materials {
namespace {

[[nodiscard]] MaterialBufferFailure failed(MaterialBufferError error) {
  return MaterialBufferFailure{error, rhi::ResourceError::None, {}};
}

// Writes `bytes` at `offset` of the GPU buffer through one lock.
[[nodiscard]] bool write_range(rhi::Device& device, rhi::Buffer& buffer, std::uint32_t offset,
                               std::span<const std::byte> bytes) {
  rhi::LockResult locked = device.lock_buffer(buffer, rhi::BufferRange{offset, bytes.size()});
  if (!locked.ok()) {
    return false;
  }
  std::memcpy(locked.value().data(), bytes.data(), bytes.size());
  return device.unlock_buffer(buffer) == rhi::LockError::None;
}

// Whether `slot` is a range add returned (`slots` is in offset order) and
// the block it is given has the range's size.
[[nodiscard]] bool issued(const std::vector<MaterialSlot>& slots, MaterialSlot slot,
                          std::size_t block_size) noexcept {
  const auto found = std::lower_bound(
      slots.begin(), slots.end(), slot.offset,
      [](const MaterialSlot& held, std::uint32_t offset) { return held.offset < offset; });
  return found != slots.end() && found->offset == slot.offset && found->size == slot.size &&
         slot.size == block_size;
}

} // namespace

MaterialBufferFailure create_material_buffer(rhi::Device& device, std::uint32_t capacity_bytes,
                                             std::string_view debug_name, MaterialBuffer& out) {
  out = MaterialBuffer{};
  if (capacity_bytes < shaders::kBlockAlignment ||
      capacity_bytes % shaders::kBlockAlignment != 0U) {
    return failed(MaterialBufferError::CapacityInvalid);
  }
  rhi::BufferDescription description{};
  description.size = capacity_bytes;
  description.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::Upload |
                      rhi::BufferUsage::CopyDestination;
  description.initial_access = rhi::Access::ShaderResourcePixel;
  description.debug_name = debug_name;
  rhi::BufferResult created = device.create_buffer(description);
  if (!created.ok()) {
    return MaterialBufferFailure{MaterialBufferError::BufferFailed, created.error(),
                                 std::string(created.detail())};
  }
  rhi::ShaderResourceViewResult viewed =
      device.create_shader_resource_view(created.value(), rhi::BufferViewDescription{});
  if (!viewed.ok()) {
    return MaterialBufferFailure{MaterialBufferError::ViewFailed, viewed.error(),
                                 std::string(viewed.detail())};
  }
  MaterialBuffer built;
  built.buffer_ = std::move(created.value());
  built.view_ = std::move(viewed.value());
  built.bytes_.assign(capacity_bytes, std::byte{0});
  out = std::move(built);
  return {};
}

MaterialBufferFailure MaterialBuffer::add(rhi::Device& device, const MaterialInstance& instance,
                                          MaterialSlot& slot) {
  const std::span<const std::byte> block = instance.block();
  const std::uint64_t offset =
      bw::memory::align_up(std::uint64_t{used_}, std::uint64_t{shaders::kBlockAlignment});
  if (offset > bytes_.size() || block.size() > bytes_.size() - offset) {
    return failed(MaterialBufferError::Full);
  }
  const auto at = static_cast<std::uint32_t>(offset);
  if (!write_range(device, *buffer_, at, block)) {
    return failed(MaterialBufferError::WriteFailed);
  }
  std::copy(block.begin(), block.end(), bytes_.begin() + at);
  used_ = at + static_cast<std::uint32_t>(block.size());
  slot = MaterialSlot{at, static_cast<std::uint32_t>(block.size())};
  slots_.push_back(slot);
  return {};
}

MaterialBufferFailure MaterialBuffer::update(rhi::Device& device, MaterialSlot slot,
                                             const MaterialInstance& instance, bool& wrote) {
  wrote = false;
  const std::span<const std::byte> block = instance.block();
  if (!issued(slots_, slot, block.size())) {
    return failed(MaterialBufferError::SlotInvalid);
  }
  const auto held = bytes_.begin() + slot.offset;
  if (std::equal(block.begin(), block.end(), held)) {
    return {};
  }
  if (!write_range(device, *buffer_, slot.offset, block)) {
    return failed(MaterialBufferError::WriteFailed);
  }
  std::copy(block.begin(), block.end(), held);
  wrote = true;
  return {};
}

MaterialBufferFailure MaterialBuffer::queue(MaterialSlot slot, const MaterialInstance& instance,
                                            bool& queued) {
  queued = false;
  const std::span<const std::byte> block = instance.block();
  if (!issued(slots_, slot, block.size())) {
    return failed(MaterialBufferError::SlotInvalid);
  }
  const auto held = bytes_.begin() + slot.offset;
  if (std::equal(block.begin(), block.end(), held)) {
    return {};
  }
  std::copy(block.begin(), block.end(), held);
  if (std::none_of(queued_.begin(), queued_.end(),
                   [slot](const MaterialSlot& q) { return q.offset == slot.offset; })) {
    queued_.push_back(slot);
  }
  queued = true;
  return {};
}

// The private access declare_material_upload needs.
struct MaterialBufferUpload {
  static MaterialBufferFailure declare(rhi::Device& device, MaterialBuffer& buffer,
                                       MaterialUpload& upload, graph::FrameGraph& graph) {
    // The frame's buffer first, so a refusal declares nothing.
    rhi::Ref<rhi::Buffer> staging;
    if (!buffer.queued_.empty()) {
      std::vector<std::byte> packed;
      for (const MaterialSlot& slot : buffer.queued_) {
        const auto from = buffer.bytes_.begin() + slot.offset;
        packed.insert(packed.end(), from, from + slot.size);
      }
      rhi::BufferDescription description{};
      description.size = packed.size();
      description.usage = rhi::BufferUsage::CopySource;
      description.initial_access = rhi::Access::CopySource;
      description.debug_name = "material upload";
      rhi::BufferResult created = device.create_buffer(description, packed);
      if (!created.ok()) {
        return MaterialBufferFailure{MaterialBufferError::BufferFailed, created.error(),
                                     std::string(created.detail())};
      }
      staging = std::move(created.value());
    }
    upload.handle = graph.import_buffer(graph::ImportedBuffer{
        buffer.buffer_.get(), rhi::Access::ShaderResourcePixel, rhi::Access::ShaderResourcePixel});
    upload.target = buffer.buffer_.get();
    upload.staging = std::move(staging);
    upload.staging_handle = {};
    upload.ranges.clear();
    if (buffer.queued_.empty()) {
      return {};
    }
    upload.ranges = buffer.queued_;
    upload.staging_handle = graph.import_buffer(graph::ImportedBuffer{
        upload.staging.get(), rhi::Access::CopySource, rhi::Access::CopySource});
    const std::array<graph::BufferUse, 2> uses{
        graph::BufferUse{upload.handle, graph::Access::CopyDestination},
        graph::BufferUse{upload.staging_handle, graph::Access::CopySource}};
    graph.add_pass(
        graph::PassDeclaration{"material upload", graph::PassKind::Copy, {}, uses, upload.record});
    buffer.queued_.clear();
    return {};
  }
};

MaterialBufferFailure declare_material_upload(rhi::Device& device, MaterialBuffer& buffer,
                                              MaterialUpload& upload, graph::FrameGraph& graph) {
  return MaterialBufferUpload::declare(device, buffer, upload, graph);
}

void MaterialUpload::Record::operator()(graph::RecordContext& context) const {
  rhi::Buffer* source = context.buffer(upload->staging_handle);
  rhi::Buffer* destination = context.buffer(upload->handle);
  std::uint64_t offset = 0;
  for (const MaterialSlot& range : upload->ranges) {
    context.list().copy_buffer(*source, *destination,
                               rhi::BufferCopy{offset, range.offset, range.size});
    offset += range.size;
  }
}

MaterialReference MaterialBuffer::reference(MaterialSlot slot) const noexcept {
  return MaterialReference{view_->buffer_index(), slot.offset, 0, 0};
}

} // namespace bw::materials
