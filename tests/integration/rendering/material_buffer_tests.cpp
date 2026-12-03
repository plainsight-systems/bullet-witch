// Integration test: bw/rendering/materials/material_buffer.hpp on this Mac's
// Metal device, with a lit material built from a payload of
// material_payload.hpp.
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/compiled_frame.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/graph/executor.hpp"
#include "bw/rendering/graph/schedule_policy.hpp"
#include "bw/rendering/materials/lit_template.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/testing/harness.hpp"
#include "bw/testing/material_payload.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace m = bw::materials;
using bw::testing::require;

// (material_buffer.hpp, contracts 1 to 4): ranges on 16 bytes, one after the
// other and never reused; update writes only when the block differs; the
// reference is the view's index and the range's offset; one row per error
// name the device cannot cause (CapacityInvalid, Full, SlotInvalid).
void material_buffer_ranges() {
  bw::rhi::DeviceDescription description{};
  description.backend = bw::rhi::BackendKind::Metal;
  bw::rhi::DeviceResult created = bw::rhi::Device::create(description);
  if (!created.ok()) {
    throw std::runtime_error("Device::create failed: " + std::string(created.detail()));
  }
  bw::rhi::Device& device = *created.value();

  const bw::testing::materials::Bytes payload =
      bw::testing::materials::build_payload({.switches = {{m::kBaseColorMapSwitch, 0},
                                                          {m::kNormalMapSwitch, 0},
                                                          {m::kOcclusionReflectanceMapSwitch, 0},
                                                          {m::kBaseColor1MapSwitch, 0},
                                                          {m::kVertexColorSwitch, 0},
                                                          {m::kEnvironmentMapSwitch, 0},
                                                          {m::kVertexLightSwitch, 0}}});
  m::MaterialAssetView view;
  require(m::decode_material_asset(payload, view).error == m::MaterialAssetError::None,
          "the payload decodes");
  m::Material material;
  require(m::create_material(view, {}, {}, material).ok(), "the material creates");
  m::MaterialInstance instance(material);

  m::MaterialBuffer bad;
  require(m::create_material_buffer(device, 24, "material buffer", bad).error ==
              m::MaterialBufferError::CapacityInvalid,
          "CapacityInvalid: not a multiple of 16");

  m::MaterialBuffer buffer;
  require(m::create_material_buffer(device, 2U * m::kLitMaterialBytes, "material buffer", buffer)
                  .ok() &&
              buffer.capacity_bytes() == 2U * m::kLitMaterialBytes && buffer.used_bytes() == 0U,
          "a buffer of two blocks");
  m::MaterialSlot first{};
  m::MaterialSlot second{};
  require(buffer.add(device, instance, first).ok() && buffer.add(device, instance, second).ok(),
          "two blocks fit");
  require(first.offset == 0U && second.offset == m::kLitMaterialBytes &&
              first.size == m::kLitMaterialBytes && second.offset % 16U == 0U &&
              buffer.used_bytes() == 2U * m::kLitMaterialBytes,
          "ranges on 16 bytes, one after the other");
  m::MaterialSlot third{};
  require(buffer.add(device, instance, third).error == m::MaterialBufferError::Full &&
              buffer.used_bytes() == 2U * m::kLitMaterialBytes,
          "Full: nothing placed");

  bool wrote = true;
  require(buffer.update(device, first, instance, wrote).ok() && !wrote,
          "update of an unchanged block writes nothing");
  require(instance.set_scalar(m::kRoughness, 0.75F) == m::MaterialError::None &&
              buffer.update(device, first, instance, wrote).ok() && wrote,
          "update of a changed block writes");
  require(buffer.update(device, first, instance, wrote).ok() && !wrote,
          "update after the write finds it equal");
  require(buffer.update(device, m::MaterialSlot{16, m::kLitMaterialBytes}, instance, wrote).error ==
                  m::MaterialBufferError::SlotInvalid &&
              !wrote,
          "SlotInvalid: a range add did not return, on 16 bytes inside the placed bytes");

  const m::MaterialReference a = buffer.reference(first);
  const m::MaterialReference b = buffer.reference(second);
  require(a.buffer.value == b.buffer.value && a.offset == first.offset && b.offset == second.offset,
          "one buffer index, each range's offset");
}

template <class T, class E> T take(bw::rhi::Result<T, E> result, std::string_view what) {
  if (!result.ok()) {
    throw std::runtime_error(std::string(what) + " failed: " + std::string(result.detail()));
  }
  return std::move(result.value());
}

// A frame compiled from `frame_graph`, kept until it is run.
struct Compiled {
  bw::graph::CompiledFrame frame{};
};
void compile(bw::graph::FrameGraph& frame_graph, bw::rhi::Device& device, Compiled& out) {
  require(frame_graph
              .compile(*bw::graph::schedule_policy_for(bw::rhi::BackendKind::Metal),
                       device.capabilities(), out.frame)
              .ok(),
          "the graph compiles");
}

// Runs a compiled frame whose graph read the material buffer back into
// `staging`, and returns the bytes read.
std::vector<std::byte> run(bw::rhi::Device& device, bw::graph::FrameGraph& frame_graph,
                           const Compiled& compiled, bw::rhi::StagingBuffer& staging,
                           bw::rhi::GpuFence& fence) {
  bw::rhi::CommandList list;
  require(bw::graph::execute(compiled.frame, frame_graph, device, list).ok(), "the graph executes");
  require(device.execute(list).ok(), "execute");
  require(!device.end_frame().gpu_fault, "no GPU fault");
  const bw::rhi::StagingLock lock =
      take(device.lock_staging(staging, fence, bw::rhi::WaitPolicy::Block), "lock_staging");
  std::vector<std::byte> bytes(lock.bytes.begin(), lock.bytes.end());
  require(device.unlock_staging(staging) == bw::rhi::StagingError::None, "unlock_staging");
  return bytes;
}

// The roughness of the block at `offset` of the bytes read.
float roughness_at(const std::vector<std::byte>& bytes, std::uint32_t offset) {
  float roughness = 0.0F;
  std::memcpy(&roughness, bytes.data() + offset + offsetof(m::LitMaterial, roughness),
              sizeof(roughness));
  return roughness;
}

// (material_buffer.hpp, contract 5a): queue reports a changed block once
// and an equal one not at all; declaring the upload writes nothing to the
// device, so a frame run before the declaring frame still reads the old
// block; the declaring frame reads the queued block, whatever a later frame
// queued after it. Alone catches a queued block written before the frame
// that queued it runs.
void material_upload() {
  bw::rhi::DeviceDescription description{};
  description.backend = bw::rhi::BackendKind::Metal;
  bw::rhi::DeviceResult created = bw::rhi::Device::create(description);
  if (!created.ok()) {
    throw std::runtime_error("Device::create failed: " + std::string(created.detail()));
  }
  bw::rhi::Device& device = *created.value();
  const bw::testing::materials::Bytes payload =
      bw::testing::materials::build_payload({.switches = {{m::kBaseColorMapSwitch, 0},
                                                          {m::kNormalMapSwitch, 0},
                                                          {m::kOcclusionReflectanceMapSwitch, 0},
                                                          {m::kBaseColor1MapSwitch, 0},
                                                          {m::kVertexColorSwitch, 0},
                                                          {m::kEnvironmentMapSwitch, 0},
                                                          {m::kVertexLightSwitch, 0}},
                                             .scalars = {{m::kRoughness, 0.25F}}});
  m::MaterialAssetView view;
  require(m::decode_material_asset(payload, view).error == m::MaterialAssetError::None,
          "the payload decodes");
  m::Material material;
  require(m::create_material(view, {}, {}, material).ok(), "the material creates");
  m::MaterialInstance instance(material);
  m::MaterialBuffer buffer;
  require(
      m::create_material_buffer(device, 2U * m::kLitMaterialBytes, "material buffer", buffer).ok(),
      "a buffer of two blocks");
  m::MaterialSlot first{};
  m::MaterialSlot slot{};
  require(buffer.add(device, instance, first).ok() && buffer.add(device, instance, slot).ok(),
          "two blocks placed");

  bool queued = false;
  require(instance.set_scalar(m::kRoughness, 0.75F) == m::MaterialError::None &&
              buffer.queue(slot, instance, queued).ok() && queued,
          "a changed block is queued");
  require(buffer.queue(slot, instance, queued).ok() && !queued, "an equal block is not queued");
  m::MaterialUpload declaring;
  bw::graph::FrameGraph declaring_graph;
  require(m::declare_material_upload(device, buffer, declaring, declaring_graph).ok(),
          "the upload is declared");
  Compiled declared{};

  const bw::rhi::Ref<bw::rhi::StagingBuffer> staging =
      take(device.create_staging_buffer(buffer.capacity_bytes(), "material readback"), "staging");
  const bw::rhi::Ref<bw::rhi::GpuFence> fence = take(device.create_fence("readback"), "fence");
  declaring_graph.mark_readback(declaring.handle,
                                bw::graph::ReadBack{staging.get(), fence.get(), 0});
  compile(declaring_graph, device, declared);

  // A frame with nothing queued, run before the declaring frame.
  m::MaterialUpload earlier;
  bw::graph::FrameGraph earlier_graph;
  require(m::declare_material_upload(device, buffer, earlier, earlier_graph).ok(),
          "an upload with nothing queued is declared");
  earlier_graph.mark_readback(earlier.handle, bw::graph::ReadBack{staging.get(), fence.get(), 0});
  Compiled before{};
  compile(earlier_graph, device, before);
  require(roughness_at(run(device, earlier_graph, before, *staging, *fence), slot.offset) == 0.25F,
          "a frame run before the declaring frame reads the old block");

  // A later frame queues another value before the declaring frame runs.
  require(instance.set_scalar(m::kRoughness, 0.5F) == m::MaterialError::None &&
              buffer.queue(slot, instance, queued).ok() && queued,
          "a later change is queued");
  m::MaterialUpload later;
  bw::graph::FrameGraph later_graph;
  require(m::declare_material_upload(device, buffer, later, later_graph).ok(),
          "the later upload is declared");
  const std::vector<std::byte> read = run(device, declaring_graph, declared, *staging, *fence);
  require(roughness_at(read, slot.offset) == 0.75F && roughness_at(read, first.offset) == 0.25F,
          "the declaring frame reads the block it queued, the other range as it was");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"material_buffer_ranges", &material_buffer_ranges},
    Scenario{"material_upload", &material_upload},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }
