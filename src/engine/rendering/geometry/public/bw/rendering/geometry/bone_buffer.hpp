#ifndef BW_RENDERING_GEOMETRY_BONE_BUFFER_HPP
#define BW_RENDERING_GEOMETRY_BONE_BUFFER_HPP

#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/resources.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Responsibility: the one buffer that holds every skinned instance's pose
// (docs/architecture/geometry.md, invariant 8): a range per placed skinned
// mesh, two slots per range, uploaded only when animation states the pose
// changed. The ranges and slots are plain memory and touch no device;
// declare_bone_upload is the one function that does.
//
// Contract.
//   1. A BoneBuffer is created with a capacity in transforms and never
//      grows. allocate(bone_count, range) gives a range of 2 * bone_count
//      transforms, slot s holding bone b at range.first + s * bone_count +
//      b; a buffer without room is Full and allocates nothing; a
//      bone_count of 0 is CountInvalid. A new range's two slots hold the
//      identity transform, its current slot is 0 and its previous slot 0.
//      Ranges are never moved or released: a stage's instances leave
//      together with the buffer.
//   2. begin_frame() makes every range's previous slot its current slot: a
//      range with no upload in a frame reads its current slot for both, so
//      its bones contribute no motion. A frame calls it once, before the
//      frame's uploads.
//   3. upload(range, transforms) swaps the range's slots, so its previous
//      slot is the pose before, writes `transforms` into the new current
//      slot and marks the range changed. `transforms` is bone_count
//      transforms of kBoneTransformFloats floats in skeleton bone order
//      (SizeMismatch otherwise, nothing written); a range this buffer did
//      not allocate is RangeInvalid. At most one upload of a range per
//      frame: a second before the next begin_frame is UploadedTwice and
//      writes nothing. The buffer compares no poses: whether to upload is
//      the caller's, from animation's changed note.
//   4. slots(range) is the range's bone_slot value: bit 0 the current
//      slot, bit 1 the previous slot. transforms(range, slot) is that
//      slot's floats.
//   5. declare_bone_upload(device, buffer, gpu, graph) declares the
//      frame's upload as instance_set.hpp's contract 7 does for instance
//      records: the device buffer is created on the first call, byte
//      addressed, capacity * kBoneTransformFloats * 4 bytes, with a raw
//      view whose index shaders read transforms through; every call
//      imports it into `graph` and sets gpu.handle; when a range changed
//      since the last call, one buffer holding the changed slots and one
//      Copy pass that copies each to its place, after which nothing is
//      marked changed. The CPU never writes the device buffer. A device
//      refusal is returned by its ResourceError with the device's detail
//      text; the changed marks are kept and nothing is declared.
//   One thread allocates, uploads, calls begin_frame and declares.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/GPUSkinVertexFactory.cpp:190-223, 296-320
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/GPUSkinVertexFactory.h:315-338, 371-381
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Renderer/Private/Skinning/SkinningSceneExtension.cpp:448-486, 1120 (one
// scene buffer, a range per instance, two slots, the slot toggled on upload, the previous read
// falling back to the current).
// Omitted: the pooled per-section vertex-factory buffers of
// GPUSkinVertexFactory.cpp:190-223 and the per-section bone subset (BoneMap,
// :303): one range holds the whole skeleton and a draw's bone map indexes it.
// Omitted: the copy of both slots when an allocation moves
// (SkinningSceneExtension.cpp:1835-1842, 1936-1946) and the release of a
// range; no range here moves or leaves alone.
// Omitted: the transform providers that write the buffer on the device
// (SkinningSceneExtension.cpp:106-110, 501-625); every pose here is
// animation's.
//
// Core guidelines read: I.1, E.27 (a named error per refusal, nothing
// changed on one), C.21, R.1 (the Refs own the buffer and view), R.14.
// Performance guidelines read: GPU.1 (only changed poses cross to the
// device), GPU.9 (one buffer, ranges inside it), MEM.4 (two slots swapped
// per upload hold the pose a frame needs from the frame before), MEM.9.
namespace bw::geometry {
struct BoneRange {
  std::uint32_t first{0xFFFFFFFFU};
  std::uint32_t bone_count{};
  [[nodiscard]] friend constexpr bool operator==(BoneRange, BoneRange) noexcept = default;
};

enum class BoneBufferError : std::uint8_t {
  None,
  Full,
  CountInvalid,
  RangeInvalid,
  SizeMismatch,
  UploadedTwice,
};

class BoneBuffer {
public:
  explicit BoneBuffer(std::uint32_t capacity_transforms);

  [[nodiscard]] BoneBufferError allocate(std::uint32_t bone_count, BoneRange& range);
  void begin_frame() noexcept;
  [[nodiscard]] BoneBufferError upload(BoneRange range, std::span<const float> transforms);

  // Preconditions of the two: `range` was allocated from this buffer; slot
  // is 0 or 1.
  [[nodiscard]] std::uint32_t slots(BoneRange range) const noexcept;
  [[nodiscard]] std::span<const float> transforms(BoneRange range,
                                                  std::uint32_t slot) const noexcept;

  [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] std::uint32_t used() const noexcept { return used_; }

private:
  friend struct BoneBufferUpload;
  std::uint32_t capacity_{};
  std::uint32_t used_{};
  std::vector<float> floats_{};
  // Per range, in allocation order: its place, its slot bits, and whether
  // it was uploaded since begin_frame and since the last declared upload.
  std::vector<BoneRange> ranges_{};
  std::vector<std::uint8_t> slot_bits_{};
  std::vector<std::uint8_t> marks_{};
};

// The device buffer, the view shaders read it through, and the upload of
// the frame declared last. Neither copied nor moved: the Copy pass borrows
// `record` until the frame is executed.
struct BoneBufferGpu {
  struct Record {
    BoneBufferGpu* gpu;
    void operator()(graph::RecordContext& context) const;
  };
  // One changed slot: `count` transforms from `first`, read from the
  // frame's upload buffer where the runs before it end.
  struct Run {
    std::uint32_t first{};
    std::uint32_t count{};
  };

  rhi::Ref<rhi::Buffer> buffer{};
  rhi::Ref<rhi::ShaderResourceView> view{};
  graph::BufferHandle handle{};
  rhi::Ref<rhi::Buffer> upload{};
  graph::BufferHandle upload_handle{};
  std::vector<Run> runs{};
  Record record{this};

  BoneBufferGpu() = default;
  BoneBufferGpu(const BoneBufferGpu&) = delete;
  BoneBufferGpu& operator=(const BoneBufferGpu&) = delete;
  BoneBufferGpu(BoneBufferGpu&&) = delete;
  BoneBufferGpu& operator=(BoneBufferGpu&&) = delete;
  ~BoneBufferGpu() = default;
};

struct BoneUploadFailure {
  rhi::ResourceError resource{rhi::ResourceError::None};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return resource == rhi::ResourceError::None; }
};

[[nodiscard]] BoneUploadFailure declare_bone_upload(rhi::Device& device, BoneBuffer& buffer,
                                                    BoneBufferGpu& gpu, graph::FrameGraph& graph);

} // namespace bw::geometry

#endif
