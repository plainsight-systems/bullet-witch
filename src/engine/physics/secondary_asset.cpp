// The secondary payload's reader (bw/physics/secondary_asset.hpp).
#include "bw/physics/secondary_asset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <span>
#include <string_view>

namespace bw::physics {
namespace {

constexpr std::uint64_t kAlignment = 16;

template <class Record>
Record read_record(std::span<const std::byte> payload, std::uint64_t offset) noexcept {
  Record record{};
  std::memcpy(&record, payload.data() + offset, sizeof(Record));
  return record;
}

bool within(std::uint64_t offset, std::uint64_t bytes, std::uint64_t size) noexcept {
  return offset <= size && bytes <= size - offset;
}

bool finite(float value) noexcept { return std::isfinite(value); }

template <std::size_t N> bool finite(const std::array<float, N>& values) noexcept {
  for (const float v : values) {
    if (!finite(v)) {
      return false;
    }
  }
  return true;
}

template <std::size_t N> float length(const std::array<float, N>& v) noexcept {
  float sum = 0.0F;
  for (const float c : v) {
    sum += c * c;
  }
  return std::sqrt(sum);
}

template <std::size_t N> bool unit(const std::array<float, N>& v) noexcept {
  return finite(v) && std::abs(length(v) - 1.0F) <= kSecondaryUnitTolerance;
}

bool frame_valid(const SecondaryFrameRecord& frame) noexcept {
  return finite(frame.position) && unit(frame.rotation);
}

bool name_valid(std::uint32_t offset, std::uint32_t length, std::uint32_t string_bytes) noexcept {
  return length != 0U && length <= kMaxSecondaryNameBytes && within(offset, length, string_bytes);
}

bool not_negative(float value) noexcept { return finite(value) && value >= 0.0F; }
bool positive(float value) noexcept { return finite(value) && value > 0.0F; }
template <std::size_t N> bool not_negative(const std::array<float, N>& values) noexcept {
  return std::all_of(values.begin(), values.end(), [](float v) { return not_negative(v); });
}

// Rule 4.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool body_valid(const SecondaryBodyRecord& b, std::uint32_t index,
                std::uint32_t collider_count) noexcept {
  constexpr std::uint32_t kFlags =
      kSecondaryRenderBone | kSecondaryOutputBone | kSecondaryWindEnabled;
  const std::uint32_t colliders =
      collider_count >= 32U ? 0xFFFFFFFFU : ((1U << collider_count) - 1U);
  if ((b.flags & ~kFlags) != 0U ||
      ((b.flags & kSecondaryOutputBone) != 0U && (b.flags & kSecondaryRenderBone) == 0U) ||
      (b.collider_bits & ~colliders) != 0U || !frame_valid(b.bind) || !frame_valid(b.node_offset)) {
    return false;
  }
  if (b.applied_acceleration_frame != static_cast<std::uint32_t>(SecondaryForceFrame::Body) ||
      !finite(b.applied_acceleration)) {
    return false;
  }
  if (b.kind == static_cast<std::uint32_t>(SecondaryBodyKind::Root)) {
    const SecondaryBodyRecord empty{};
    return b.parent == kNoSecondaryParent && b.control_point != kNoControlPoint &&
           b.applied_acceleration == empty.applied_acceleration &&
           (b.flags & kSecondaryWindEnabled) == 0U && b.mass == 0.0F && b.collider_bits == 0U &&
           b.radius == 0.0F && b.half_height == 0.0F && b.inertia == empty.inertia &&
           b.swing_limits == empty.swing_limits && b.rest_stiffness == empty.rest_stiffness &&
           b.contact_centre == empty.contact_centre && b.contact_radius == 0.0F;
  }
  if (b.kind != static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic)) {
    return false;
  }
  const bool limits = b.swing_limits[0] > 0.0F && b.swing_limits[1] > 0.0F &&
                      b.swing_limits[0] <= std::numbers::pi_v<float> &&
                      b.swing_limits[1] <= std::numbers::pi_v<float>;
  return b.parent >= 0 && static_cast<std::uint32_t>(b.parent) < index &&
         b.control_point == kNoControlPoint && finite(b.capsule_centre) && unit(b.capsule_axis) &&
         not_negative(b.half_height) && positive(b.radius) && finite(b.contact_centre) &&
         positive(b.contact_radius) && positive(b.mass) && positive(b.inertia[0]) &&
         positive(b.inertia[1]) && positive(b.inertia[2]) && unit(b.inertia_rotation) &&
         frame_valid(b.frame_in_parent) && frame_valid(b.frame_in_child) && limits &&
         not_negative(b.rest_stiffness[0]) && not_negative(b.rest_stiffness[1]) &&
         b.reserved == 0U && positive(b.segment_length) && not_negative(b.wind_scale);
}

// Rule 8.
bool parameters_valid(const SecondaryPayloadHeader& h) noexcept {
  const SecondaryWindRecord& w = h.wind;
  const bool octaves = w.magnitude_octaves >= 1U && w.magnitude_octaves <= kMaxWindOctaves &&
                       w.noise_octaves >= 1U && w.noise_octaves <= kMaxWindOctaves;
  const bool base = h.simulation_space == static_cast<std::uint32_t>(SecondarySpace::BaseBone);
  const bool space = h.simulation_space <= static_cast<std::uint32_t>(SecondarySpace::BaseBone) &&
                     (base ? name_valid(h.base_bone_offset, h.base_bone_length, h.string_bytes)
                           : h.base_bone_offset == 0U && h.base_bone_length == 0U);
  return positive(h.step_seconds) && h.velocity_iterations >= 1U && h.position_iterations >= 1U &&
         not_negative(h.decay_rate) && not_negative(h.friction) && not_negative(h.restitution) &&
         not_negative(h.floor_offset) && finite(h.gravity) && unit(w.idle_direction) &&
         not_negative(w.idle_strength) && not_negative(w.gust_strengths[0]) &&
         not_negative(w.gust_strengths[1]) && not_negative(w.gust_duration_seconds) &&
         not_negative(w.gust_strength_scale) && finite(w.gust_ramp_slope) &&
         finite(w.gust_ramp_offset) && not_negative(w.gain) &&
         not_negative(w.velocity_to_acceleration) && octaves &&
         not_negative(w.magnitude_frequency) && not_negative(w.noise_frequency) &&
         not_negative(w.octave_frequency_multiplier) && not_negative(w.octave_weight_multiplier) &&
         space && finite(h.external_force) && not_negative(h.linear_acceleration_scale) &&
         not_negative(h.linear_velocity_scale) && not_negative(h.applied_acceleration_clamp);
}

} // namespace

SecondaryBodyRecord SecondaryAssetView::body(std::uint32_t index) const noexcept {
  return read_record<SecondaryBodyRecord>(
      payload_, header_.bodies_offset + (std::uint64_t{index} * sizeof(SecondaryBodyRecord)));
}

std::string_view SecondaryAssetView::body_name(std::uint32_t index) const noexcept {
  const SecondaryBodyRecord b = body(index);
  return {reinterpret_cast<const char*>(payload_.data() + header_.strings_offset + b.name_offset),
          b.name_length};
}

SecondaryColliderRecord SecondaryAssetView::collider(std::uint32_t index) const noexcept {
  return read_record<SecondaryColliderRecord>(
      payload_,
      header_.colliders_offset + (std::uint64_t{index} * sizeof(SecondaryColliderRecord)));
}

std::string_view SecondaryAssetView::collider_name(std::uint32_t index) const noexcept {
  const SecondaryColliderRecord c = collider(index);
  return {reinterpret_cast<const char*>(payload_.data() + header_.strings_offset + c.name_offset),
          c.name_length};
}

std::string_view SecondaryAssetView::base_bone_name() const noexcept {
  if (header_.base_bone_length == 0U) {
    return {};
  }
  return {reinterpret_cast<const char*>(payload_.data() + header_.strings_offset +
                                        header_.base_bone_offset),
          header_.base_bone_length};
}

SecondaryAttachmentRecord SecondaryAssetView::attachment(std::uint32_t index) const noexcept {
  return read_record<SecondaryAttachmentRecord>(
      payload_,
      header_.attachments_offset + (std::uint64_t{index} * sizeof(SecondaryAttachmentRecord)));
}

SecondaryPairRecord SecondaryAssetView::disabled_pair(std::uint32_t index) const noexcept {
  return read_record<SecondaryPairRecord>(payload_,
                                          header_.disabled_pairs_offset +
                                              (std::uint64_t{index} * sizeof(SecondaryPairRecord)));
}

SecondaryAssetFailure decode_secondary_asset(std::span<const std::byte> payload,
                                             SecondaryAssetView& view) noexcept {
  using E = SecondaryAssetError;
  const std::uint64_t size = payload.size();
  if (size < sizeof(SecondaryPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const auto h = read_record<SecondaryPayloadHeader>(payload, 0);
  if (h.bodies_offset % kAlignment != 0U || h.colliders_offset % kAlignment != 0U ||
      h.attachments_offset % kAlignment != 0U || h.disabled_pairs_offset % kAlignment != 0U ||
      h.strings_offset % kAlignment != 0U) {
    return {E::SectionMisaligned, 0};
  }
  if (!within(h.bodies_offset, std::uint64_t{h.body_count} * sizeof(SecondaryBodyRecord), size) ||
      !within(h.colliders_offset, std::uint64_t{h.collider_count} * sizeof(SecondaryColliderRecord),
              size) ||
      !within(h.attachments_offset,
              std::uint64_t{h.attachment_count} * sizeof(SecondaryAttachmentRecord), size) ||
      !within(h.disabled_pairs_offset,
              std::uint64_t{h.disabled_pair_count} * sizeof(SecondaryPairRecord), size) ||
      !within(h.strings_offset, h.string_bytes, size)) {
    return {E::SectionOutOfBounds, 0};
  }
  if (h.body_count == 0U || h.body_count > kMaxSecondaryBodies ||
      h.collider_count > kMaxSecondaryColliders) {
    return {E::CountInvalid, 0};
  }
  view.payload_ = payload;
  view.header_ = h;
  const auto refuse = [&view](E error, std::uint32_t index) {
    view = SecondaryAssetView{};
    return SecondaryAssetFailure{error, index};
  };
  for (std::uint32_t k = 0; k < h.body_count; ++k) {
    const SecondaryBodyRecord b = view.body(k);
    if (!name_valid(b.name_offset, b.name_length, h.string_bytes)) {
      return refuse(E::NameInvalid, k);
    }
    if (!body_valid(b, k, h.collider_count)) {
      return refuse(E::BodyInvalid, k);
    }
  }
  for (std::uint32_t c = 0; c < h.collider_count; ++c) {
    const SecondaryColliderRecord r = view.collider(c);
    if (!name_valid(r.name_offset, r.name_length, h.string_bytes)) {
      return refuse(E::NameInvalid, h.body_count + c);
    }
    if (!frame_valid(r.bind) || !finite(r.centre) || !unit(r.axis) ||
        !not_negative(r.half_length) || !positive(r.radius) || !positive(r.source_radius) ||
        r.radius > r.source_radius) {
      return refuse(E::ColliderInvalid, c);
    }
  }
  for (std::uint32_t a = 0; a < h.attachment_count; ++a) {
    const SecondaryAttachmentRecord r = view.attachment(a);
    if (r.a == r.b || r.a >= h.body_count || r.b >= h.body_count || !positive(r.rest_length) ||
        !not_negative(r.stiffness)) {
      return refuse(E::AttachmentInvalid, a);
    }
  }
  // Rule 7: the table walks every pair of places in order, skipping only
  // the pairs that collide.
  const std::uint32_t places = h.body_count + h.collider_count;
  const auto collide = [&view, &h](std::uint32_t a, std::uint32_t b) {
    if (a >= h.body_count || b < h.body_count) {
      return false;
    }
    const SecondaryBodyRecord body = view.body(a);
    return body.kind == static_cast<std::uint32_t>(SecondaryBodyKind::Dynamic) &&
           (body.collider_bits & (1U << (b - h.body_count))) != 0U;
  };
  std::uint32_t next = 0;
  for (std::uint32_t a = 0; a < places; ++a) {
    for (std::uint32_t b = a + 1U; b < places; ++b) {
      if (collide(a, b)) {
        continue;
      }
      if (next == h.disabled_pair_count) {
        return refuse(E::PairInvalid, next);
      }
      const SecondaryPairRecord r = view.disabled_pair(next);
      if (r.a != a || r.b != b) {
        return refuse(E::PairInvalid, next);
      }
      ++next;
    }
  }
  if (next != h.disabled_pair_count) {
    return refuse(E::PairInvalid, next);
  }
  if (!parameters_valid(h)) {
    return refuse(E::ParameterInvalid, 0);
  }
  return {E::None, 0};
}

// Contract 9: the conditioner of a world solver, over the body's constraint
// extents in its centre-of-mass principal frame.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/MassConditioning.cpp:11-55, 83-113
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/PBDRigidsEvolutionGBF.cpp:120-143
// Omitted: that file's component-ratio branch (lines 57-76), off at the
// world's default ratio of 0; and its walk of the solver's own joint
// handles: the rig's connectors are its records.
SecondarySolverInertia secondary_solver_inertia(const SecondaryAssetView& asset,
                                                std::uint32_t body) {
  using Vec = std::array<double, 3>;
  const SecondaryBodyRecord b = asset.body(body);
  // R, the principal frame into the body's, from the unit quaternion.
  std::array<double, 4> q{b.inertia_rotation[0], b.inertia_rotation[1], b.inertia_rotation[2],
                          b.inertia_rotation[3]};
  const double norm = std::sqrt((q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3]));
  for (double& c : q) {
    c /= norm;
  }
  const auto [x, y, z, w] = q;
  const std::array<Vec, 3> r{
      {{1.0 - (2.0 * ((y * y) + (z * z))), 2.0 * ((x * y) - (z * w)), 2.0 * ((x * z) + (y * w))},
       {2.0 * ((x * y) + (z * w)), 1.0 - (2.0 * ((x * x) + (z * z))), 2.0 * ((y * z) - (x * w))},
       {2.0 * ((x * z) - (y * w)), 2.0 * ((y * z) + (x * w)), 1.0 - (2.0 * ((x * x) + (y * y)))}}};
  Vec axis{b.capsule_axis[0], b.capsule_axis[1], b.capsule_axis[2]};
  const double length = std::sqrt((axis[0] * axis[0]) + (axis[1] * axis[1]) + (axis[2] * axis[2]));
  for (double& c : axis) {
    c /= length;
  }
  const Vec centre{b.capsule_centre[0], b.capsule_centre[1], b.capsule_centre[2]};
  Vec half{};
  for (std::size_t i = 0; i < 3; ++i) {
    half.at(i) = (std::abs(axis.at(i)) * b.half_height) + b.radius;
  }
  // The box turned into the principal frame (|R^T| B), then every
  // connector's arm from the centre of mass.
  Vec extent{};
  for (std::size_t i = 0; i < 3; ++i) {
    for (std::size_t j = 0; j < 3; ++j) {
      extent.at(i) += std::abs(r.at(j).at(i)) * half.at(j);
    }
  }
  const auto reach = [&](const std::array<float, 3>& point) {
    for (std::size_t i = 0; i < 3; ++i) {
      double arm = 0.0;
      for (std::size_t j = 0; j < 3; ++j) {
        arm += r.at(j).at(i) * (static_cast<double>(point.at(j)) - centre.at(j));
      }
      extent.at(i) = std::max(extent.at(i), std::abs(arm));
    }
  };
  reach(b.frame_in_child.position);
  for (std::uint32_t k = body + 1U; k < asset.body_count(); ++k) {
    const SecondaryBodyRecord child = asset.body(k);
    if (child.parent == static_cast<std::int32_t>(body)) {
      reach(child.frame_in_parent.position);
    }
  }
  for (std::uint32_t a = 0; a < asset.attachment_count(); ++a) {
    const SecondaryAttachmentRecord attachment = asset.attachment(a);
    if (attachment.a == body || attachment.b == body) {
      reach({0.0F, 0.0F, 0.0F});
    }
  }
  SecondarySolverInertia out;
  for (std::size_t i = 0; i < 3; ++i) {
    out.extents.at(i) = static_cast<float>(extent.at(i));
  }
  const std::array<float, 3>& e = out.extents;
  const float inverse_mass = 1.0F / b.mass;
  const std::array<float, 3> inverse{1.0F / b.inertia[0], 1.0F / b.inertia[1], 1.0F / b.inertia[2]};
  const bool valid = inverse_mass > kConditioningInverseMass &&
                     std::min({inverse[0], inverse[1], inverse[2]}) > kConditioningInverseInertia &&
                     std::min({e[0], e[1], e[2]}) > kConditioningExtent;
  if (valid) {
    const std::array<float, 3> squared{e[0] * e[0], e[1] * e[1], e[2] * e[2]};
    const std::array<float, 3> ratio{inverse[0] / inverse_mass, inverse[1] / inverse_mass,
                                     inverse[2] / inverse_mass};
    const std::array<float, 3> rotation{std::max(squared[1], squared[2]) * ratio[0],
                                        std::max(squared[0], squared[2]) * ratio[1],
                                        std::max(squared[0], squared[1]) * ratio[2]};
    const float allowed = std::min(std::max({e[0], e[1], e[2]}) / kConditioningDistance, 1.0F) *
                          kConditioningRotationRatio;
    for (std::size_t i = 0; i < 3; ++i) {
      out.inverse_scale.at(i) = std::min(allowed / rotation.at(i), 1.0F);
    }
  }
  for (std::size_t i = 0; i < 3; ++i) {
    out.inertia.at(i) = 1.0F / (out.inverse_scale.at(i) * inverse.at(i));
  }
  return out;
}

namespace {

using Moments = std::array<double, 3>;

double largest(const Moments& m) noexcept { return std::max({m[0], m[1], m[2]}); }

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/PBDJointConstraintUtilities.cpp:645-662
Moments condition_inertia(const Moments& inertia) noexcept {
  const double smallest = std::min({inertia[0], inertia[1], inertia[2]});
  const double most = largest(inertia);
  if (smallest > 0.0 && most / smallest > kJointMaxInertiaRatio) {
    const double least = most / kJointMaxInertiaRatio;
    Moments out{};
    for (std::size_t i = 0; i < 3; ++i) {
      out[i] = least + (((inertia[i] - smallest) / (most - smallest)) * (most - least));
    }
    return out;
  }
  return inertia;
}

SecondaryJointMass invert(double mass, const Moments& inertia) noexcept {
  return SecondaryJointMass{static_cast<float>(1.0 / mass),
                            {static_cast<float>(1.0 / inertia[0]),
                             static_cast<float>(1.0 / inertia[1]),
                             static_cast<float>(1.0 / inertia[2])}};
}

} // namespace

// Contract 10: a light parent is made heavier against its child, and each
// body's inertia more uniform, for this joint alone.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/PBDJointConstraintUtilities.cpp:665-757
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/PhysicsEngine/ImmediatePhysics/ImmediatePhysicsChaos/ImmediatePhysicsSimulation_Chaos.cpp:118-119
// (the ratios 0.2 and 5 in force for the rig's kind of simulation)
SecondaryJointConditioning secondary_joint_conditioning(const SecondaryJointMass& parent,
                                                        const SecondaryJointMass& child) noexcept {
  const auto moments = [](const SecondaryJointMass& end) {
    return condition_inertia(Moments{1.0 / static_cast<double>(end.inverse_inertia[0]),
                                     1.0 / static_cast<double>(end.inverse_inertia[1]),
                                     1.0 / static_cast<double>(end.inverse_inertia[2])});
  };
  const bool parent_dynamic = parent.inverse_mass > 0.0F;
  const bool child_dynamic = child.inverse_mass > 0.0F;
  double parent_mass = parent_dynamic ? 1.0 / static_cast<double>(parent.inverse_mass) : 0.0;
  Moments parent_inertia = parent_dynamic ? moments(parent) : Moments{};
  const double child_mass = child_dynamic ? 1.0 / static_cast<double>(child.inverse_mass) : 0.0;
  const Moments child_inertia = child_dynamic ? moments(child) : Moments{};
  if (parent_dynamic && child_dynamic) {
    parent_mass = std::max(parent_mass, kJointMinParentMassRatio * child_mass);
    const double scale =
        std::max(1.0, kJointMinParentMassRatio * largest(child_inertia) / largest(parent_inertia));
    for (double& m : parent_inertia) {
      m *= scale;
    }
  }
  SecondaryJointConditioning out;
  if (parent_dynamic) {
    out.parent = invert(parent_mass, parent_inertia);
  }
  if (child_dynamic) {
    out.child = invert(child_mass, child_inertia);
  }
  return out;
}

} // namespace bw::physics
