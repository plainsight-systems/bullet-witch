// The secondary rig's replay trace (replay_trace.hpp), development builds.
#include "replay_trace.hpp"

#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/secondary_motion.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/world/secondary_rig.hpp"

#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

namespace bw::hosts {
namespace {

std::string number(float value) {
  if (value == 0.0F) {
    return "0";
  }
  std::array<char, 32> buffer{};
  const std::to_chars_result result =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  return std::string(buffer.data(), result.ptr);
}

std::string number(double value) {
  if (value == 0.0) {
    return "0";
  }
  std::array<char, 40> buffer{};
  const std::to_chars_result result =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  return std::string(buffer.data(), result.ptr);
}

std::string vec(const math::Vector3f& v) {
  return '[' + number(v.x) + ',' + number(v.y) + ',' + number(v.z) + ']';
}

std::string quat(const math::Quaternion4f& q) {
  return '[' + number(q.x) + ',' + number(q.y) + ',' + number(q.z) + ',' + number(q.w) + ']';
}

std::string matrix(const math::Matrix4f& m) {
  std::string out = "[";
  for (std::size_t r = 0; r < 4U; ++r) {
    out += r == 0U ? "[" : ",[";
    for (std::size_t c = 0; c < 4U; ++c) {
      out += (c == 0U ? "" : ",") + number(m.m.at(r).at(c));
    }
    out += ']';
  }
  return out + "]";
}

// A model transform's three rows as the frame trace's matrix.
std::string bone(std::span<const float> rows) {
  math::Matrix4f m{math::Matrix4f::translation(math::Vector3f{0.0F, 0.0F, 0.0F})};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 4U; ++c) {
      m.m.at(c).at(r) = rows[(r * 4U) + c];
    }
  }
  return matrix(m);
}

std::string bones(std::span<const float> model) {
  std::string out = "[";
  for (std::size_t b = 0; b * animation::kTransformFloats < model.size(); ++b) {
    out += (b == 0U ? "" : ",") +
           bone(model.subspan(b * animation::kTransformFloats, animation::kTransformFloats));
  }
  return out + "]";
}

std::string three(const std::array<float, 3>& v) {
  return '[' + number(v[0]) + ',' + number(v[1]) + ',' + number(v[2]) + ']';
}

std::string place(const physics::SecondaryPlace& p) {
  return "{\"position\":" + vec(p.position) + ",\"rotation\":" + quat(p.rotation) + '}';
}

const char* space_name(physics::SecondarySpace space) {
  switch (space) {
  case physics::SecondarySpace::Component:
    return "component";
  case physics::SecondarySpace::World:
    return "world";
  case physics::SecondarySpace::BaseBone:
    return "base_bone";
  }
  return "unknown";
}

// The bridge's drive record (bw/animation/secondary_motion.hpp, contract 6):
// the component's transforms, the space and its basis (the world axes of the
// space's x, y and z), v, a, the push before and after the clamp, the
// asset's external force, each root's control point frame and head place
// before and now.
std::string drive_record(const world::SecondaryRig& rig) {
  const animation::SecondaryDriveTrace& d = rig.motion().drive_trace();
  const physics::SecondaryAssetView& asset = rig.asset();
  const math::Quaternion4f& turn = d.space_to.rotation;
  std::ostringstream out;
  out << "{\"first\":" << (d.first ? "true" : "false")
      << ",\"after_reset\":" << (d.reset ? "true" : "false") << ",\"space\":\""
      << space_name(d.space) << "\",\"component_previous\":" << bone(d.component_previous)
      << ",\"component_current\":" << bone(d.component_current)
      << ",\"space_from\":" << place(d.space_from) << ",\"space_to\":" << place(d.space_to)
      << ",\"basis\":[" << vec(turn.rotate(math::Vector3f{1.0F, 0.0F, 0.0F})) << ','
      << vec(turn.rotate(math::Vector3f{0.0F, 1.0F, 0.0F})) << ','
      << vec(turn.rotate(math::Vector3f{0.0F, 0.0F, 1.0F}))
      << "],\"space_push\":" << (d.space_push ? "true" : "false")
      << ",\"velocity\":" << vec(d.velocity) << ",\"acceleration\":" << vec(d.acceleration)
      << ",\"push_space_axes_before_clamp\":" << vec(d.local_unclamped)
      << ",\"push_space_axes_after_clamp\":" << vec(d.local_clamped)
      << ",\"push_before_clamp\":" << vec(d.push_unclamped)
      << ",\"push_after_clamp\":" << vec(d.push_clamped)
      << ",\"external_force_n\":" << three(asset.header().external_force)
      << ",\"control_points\":[";
  const std::span<const physics::SecondaryPlace> heads = rig.motion().places();
  bool first = true;
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    if (asset.body(k).kind != static_cast<std::uint32_t>(physics::SecondaryBodyKind::Root)) {
      continue;
    }
    out << (first ? "" : ",") << "{\"body\":" << k
        << ",\"frame_previous\":" << bone(d.control_points_previous[k])
        << ",\"frame\":" << bone(d.control_points[k])
        << ",\"head_previous\":" << place(d.places_previous[k]) << ",\"head\":" << place(heads[k])
        << '}';
    first = false;
  }
  out << "]}";
  return out.str();
}

std::string carried(std::span<const physics::SecondaryCarryState> states) {
  std::string out = "[";
  for (std::size_t k = 0; k < states.size(); ++k) {
    const physics::SecondaryCarryState& s = states[k];
    out += (k == 0U ? "{\"before\":" : ",{\"before\":") + place(s.before) +
           ",\"after\":" + place(s.after) + ",\"linear_before\":" + vec(s.linear_before) +
           ",\"linear_after\":" + vec(s.linear_after) +
           ",\"angular_before\":" + vec(s.angular_before) +
           ",\"angular_after\":" + vec(s.angular_after) + '}';
  }
  return out + "]";
}

// The scene's carry record of the step (bw/physics/scene.hpp, contract 11).
std::string carry_record(const world::SecondaryRig& rig) {
  const physics::SecondaryCarryTrace& c = rig.carry_trace();
  std::string forces = "[";
  for (std::size_t k = 0; k < c.forces.size(); ++k) {
    forces += (k == 0U ? "" : ",") + vec(c.forces[k]);
  }
  return "{\"space_from\":" + place(c.from) + ",\"space_to\":" + place(c.to) +
         ",\"carried\":" + (c.carried ? "true" : "false") + ",\"bodies\":" + carried(c.bodies) +
         ",\"colliders\":" + carried(c.colliders) + ",\"solver_force_n\":" + forces + "]}";
}

} // namespace

std::string ReplayTrace::open(const std::filesystem::path& path, std::string_view asset) {
  errno = 0;
  file_.open(path, std::ios::binary | std::ios::trunc);
  if (!file_) {
    const int error = errno;
    return "opening " + path.string() +
           " failed: " + (error != 0 ? std::strerror(error) : "the stream reported an error");
  }
  asset_ = std::string(asset);
  return {};
}

void ReplayTrace::begin(std::uint64_t tick, const world::SecondaryRig& rig,
                        const animation::Skeleton& skeleton, std::span<const float> attached,
                        const math::Matrix4f& object, const math::Matrix4f& model) {
  if (!is_open()) {
    return;
  }
  tick_ = tick;
  first_ = true;
  const physics::SecondaryAssetView& asset = rig.asset();
  std::ostringstream line;
  line << "{\"replay\":\"begin\",\"asset\":\"" << asset_ << "\",\"tick\":" << tick
       << ",\"bone_names\":[";
  for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
    line << (b == 0U ? "" : ",") << '"' << skeleton.names[b] << '"';
  }
  line << "],\"bodies\":[";
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    const physics::SecondaryBodyRecord r = asset.body(k);
    line << (k == 0U ? "" : ",") << "{\"index\":" << k << ",\"name\":\"" << asset.body_name(k)
         << "\",\"node\":" << r.node << ",\"kind\":" << r.kind << ",\"parent\":" << r.parent
         << ",\"contact_centre\":" << three(r.contact_centre) << ",\"mass\":" << number(r.mass)
         << ",\"applied_acceleration_body\":" << three(r.applied_acceleration);
    if (r.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic)) {
      const physics::SecondarySolverInertia solver = physics::secondary_solver_inertia(asset, k);
      line << ",\"solver_inertia\":" << three(solver.inertia);
      const auto parent = static_cast<std::uint32_t>(r.parent);
      physics::SecondaryJointMass parent_mass{};
      if (asset.body(parent).kind ==
          static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic)) {
        const std::array<float, 3> i = physics::secondary_solver_inertia(asset, parent).inertia;
        parent_mass = {1.0F / asset.body(parent).mass, {1.0F / i[0], 1.0F / i[1], 1.0F / i[2]}};
      }
      const physics::SecondaryJointConditioning joint = physics::secondary_joint_conditioning(
          parent_mass,
          {1.0F / r.mass,
           {1.0F / solver.inertia[0], 1.0F / solver.inertia[1], 1.0F / solver.inertia[2]}});
      line << ",\"joint\":{\"parent_inverse_mass\":" << number(joint.parent.inverse_mass)
           << ",\"parent_inverse_inertia\":" << three(joint.parent.inverse_inertia)
           << ",\"child_inverse_mass\":" << number(joint.child.inverse_mass)
           << ",\"child_inverse_inertia\":" << three(joint.child.inverse_inertia) << '}';
    }
    line << '}';
  }
  line << "],\"projection\":{\"linear_alpha\":1,\"angular_alpha\":0,\"velocity_alpha\":0,"
          "\"teleport_distance_m\":0.05,\"inertia\":\"child's own mass, smallest inverse inertia\","
          "\"final_translation\":true,\"shock_propagation\":false,"
          "\"order\":\"joint depth from the root, then body "
          "index\",\"every_step\":true},\"initial\":{\"tick\":"
       << tick << ",\"time_before_s\":0,\"rest_pose\":\"skeleton bind pose\",\"clean_bones\":"
       << bones(skeleton.bind) << ",\"attached_bones\":" << bones(attached)
       << ",\"object_matrix\":" << matrix(object) << ",\"model_matrix\":" << matrix(model) << "}}";
  file_ << line.str() << '\n';
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void ReplayTrace::before(std::span<const float> clean, float seconds, const math::Matrix4f& object,
                         const math::Matrix4f& model, float floor_base, const ReplayWind& wind) {
  if (!is_open()) {
    return;
  }
  std::ostringstream line;
  line << "{\"replay\":\"step\",\"tick\":" << (tick_ + 1U)
       << ",\"dt_s\":" << number(static_cast<double>(seconds))
       << ",\"time_before_s\":" << number(wind.time)
       << ",\"first_update\":" << (first_ ? "true" : "false")
       << ",\"wind_enabled\":" << (wind.enabled ? "true" : "false")
       << ",\"gust\":{\"remaining_s\":" << number(wind.gust_left)
       << ",\"duration_s\":" << number(wind.gust_duration)
       << ",\"strength\":" << number(wind.gust_strength)
       << ",\"direction_world\":" << vec(wind.gust_direction) << '}'
       << ",\"wind_source\":{\"speed\":" << number(wind.speed)
       << ",\"direction_world\":" << vec(wind.direction) << '}'
       << ",\"floor_base_height_m\":" << number(floor_base)
       << ",\"object_matrix\":" << matrix(object) << ",\"model_matrix\":" << matrix(model)
       << ",\"clean_bones\":" << bones(clean);
  pending_ = line.str();
}

void ReplayTrace::after(const world::SecondaryRig& rig, const animation::Publication& published) {
  if (!is_open() || pending_.empty()) {
    return;
  }
  const physics::SecondaryAssetView& asset = rig.asset();
  const std::span<const physics::SecondaryBodyState> states = rig.states();
  const std::span<const physics::SecondaryPlace> stated = rig.motion().places();
  const std::span<const animation::SecondaryPush> pushes = rig.motion().pushes();
  const animation::SecondaryDriveTrace& drive = rig.motion().drive_trace();
  std::ostringstream line;
  line << pending_ << ",\"engine_bones\":" << bones(published.model) << ",\"engine_points\":[";
  bool first = true;
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    const physics::SecondaryBodyRecord r = asset.body(k);
    if (r.kind != static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic)) {
      continue;
    }
    const physics::SecondaryPlace& place = states[k].place;
    const math::Vector3f contact =
        place.position + place.rotation.rotate(math::Vector3f{
                             r.contact_centre[0], r.contact_centre[1], r.contact_centre[2]});
    line << (first ? "" : ",") << "{\"node\":" << r.node << ",\"position_world\":" << vec(contact)
         << '}';
    first = false;
  }
  line << "],\"bodies\":[";
  for (std::size_t k = 0; k < states.size(); ++k) {
    const physics::SecondaryBodyState& s = states[k];
    const physics::SecondaryBodyRecord record = asset.body(static_cast<std::uint32_t>(k));
    const bool dynamic =
        record.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic);
    const float mass = record.mass;
    line << (k == 0U ? "" : ",") << "{\"position\":" << vec(s.place.position)
         << ",\"rotation\":" << quat(s.place.rotation) << ",\"linear\":" << vec(s.linear)
         << ",\"angular\":" << vec(s.angular)
         << ",\"projection\":{\"gap_before\":" << number(s.projection.gap_before)
         << ",\"gap_after\":" << number(s.projection.gap_after)
         << ",\"translation\":" << vec(s.projection.translation)
         << ",\"rotation\":" << vec(s.projection.rotation)
         << "},\"push\":{\"space\":" << vec(pushes[k].space)
         << ",\"external\":" << vec(pushes[k].external) << ",\"wind\":" << vec(pushes[k].wind)
         << "},\"force_n\":{\"space_before_clamp\":"
         << vec(dynamic ? drive.push_unclamped * mass : math::Vector3f{math::zero_init})
         << ",\"space_after_clamp\":" << vec(pushes[k].space * mass)
         << ",\"external\":" << vec(pushes[k].external * mass)
         << "},\"stated_position\":" << vec(stated[k].position)
         << ",\"stated_rotation\":" << quat(stated[k].rotation) << '}';
  }
  line << "],\"drive\":" << drive_record(rig) << ",\"carry\":" << carry_record(rig)
       << ",\"morph\":[";
  for (std::size_t t = 0; t < published.track_names.size(); ++t) {
    line << (t == 0U ? "" : ",") << "{\"id\":\"" << published.track_names[t]
         << "\",\"weight\":" << number(published.track_values[t]) << '}';
  }
  line << "]}";
  file_ << line.str() << '\n';
  pending_.clear();
  first_ = false;
  ++tick_;
}

void ReplayTrace::reset(std::uint64_t tick) {
  if (!is_open()) {
    return;
  }
  file_ << "{\"replay\":\"reset\",\"tick\":" << tick << "}\n";
  tick_ = tick;
  first_ = true;
}

void ReplayTrace::clean(std::uint64_t tick, std::span<const float> clean,
                        const math::Matrix4f& object, const math::Matrix4f& model) {
  if (!is_open()) {
    return;
  }
  file_ << "{\"replay\":\"clean\",\"tick\":" << tick << ",\"object_matrix\":" << matrix(object)
        << ",\"model_matrix\":" << matrix(model) << ",\"clean_bones\":" << bones(clean) << "}\n";
}

std::string ReplayTrace::close() {
  if (!is_open()) {
    return {};
  }
  file_.close();
  return file_ ? std::string{} : std::string("closing the replay trace failed");
}

} // namespace bw::hosts
