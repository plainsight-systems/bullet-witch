// A dump's state sidecar (state_sidecar.hpp).
#include "state_sidecar.hpp"

#include "bw/development/preview/camera.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/development/preview/scene.hpp"
#include "bw/math/vector/vector3.hpp"
#include "switches.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <system_error>

namespace bw::dev_viewer {
namespace {

// Seconds and other doubles, shortest round trip; to_chars is
// locale-independent.
std::string number(double value) {
  std::array<char, 64> buffer{};
  const double written = value == 0.0 ? 0.0 : value;
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), written);
  return error == std::errc{} ? std::string(buffer.data(), end) : std::string("null");
}

std::string number(float value) { return shortest_float(value); }

std::string flag(bool on) { return on ? "true" : "false"; }

std::string vector(const math::Vector3f& v) {
  return "[" + number(v.x) + ", " + number(v.y) + ", " + number(v.z) + "]";
}

std::string member(const char* name, const std::string& value) {
  return std::string("\"") + name + "\": " + value;
}

} // namespace

std::string sidecar_json(const SidecarFacts& facts) {
  const development::preview::PreviewSnapshot& snapshot = *facts.snapshot;
  const development::preview::PreviewCharacterState& character = snapshot.character;
  const world::Clocks& clocks = snapshot.clocks;
  const math::Quaternion4f& q = character.transform.rotation;
  // The yaw of the object's forward axis (+x) turned by its rotation.
  const float yaw =
      std::atan2(2.0F * ((q.w * q.z) + (q.x * q.y)), 1.0F - (2.0F * ((q.y * q.y) + (q.z * q.z)))) *
      (180.0F / std::numbers::pi_v<float>);
  std::string json = "{\n";
  json += "  " +
          member("world", "{" + member("ticks", std::to_string(snapshot.ticks)) + ", " +
                              member("time", number(clocks.world)) + "}") +
          ",\n";
  json += "  " +
          member("clocks", "{" + member("world", number(clocks.world)) + ", " +
                               member("unpaused", number(clocks.unpaused)) + ", " +
                               member("real", number(clocks.real)) + ", " +
                               member("audio", number(clocks.audio)) + ", " +
                               member("step", number(clocks.step)) + "}") +
          ",\n";
  json += "  " + member("simulated", flag(snapshot.simulated)) + ",\n";
  json += "  " + member("admitted_step", number(snapshot.simulation_step)) + ",\n";
  json += "  " + member("last_simulation_tick", std::to_string(facts.last_simulation_tick)) + ",\n";
  json += "  " + member("last_simulation_delta", number(facts.last_simulation_delta)) + ",\n";
  json += "  " + member("last_rig_reset", flag(facts.last_rig_reset)) + ",\n";
  json += "  " +
          member("playback", "{" + member("paused", flag(snapshot.playback.paused)) + ", " +
                                 member("dilation", number(snapshot.playback.dilation)) + ", " +
                                 member("step", number(snapshot.playback.step)) + "}") +
          ",\n";
  json +=
      "  " +
      member("character",
             "{" + member("location", vector(character.transform.location)) + ", " +
                 member("rotation", "[" + number(q.x) + ", " + number(q.y) + ", " + number(q.z) +
                                        ", " + number(q.w) + "]") +
                 ", " + member("yaw_degrees", number(yaw)) + ", " +
                 member("velocity", vector(character.velocity)) + ", " +
                 member("planar_speed",
                        number(std::hypot(character.velocity.x, character.velocity.y))) +
                 ", " + member("falling", flag(character.falling)) + ", " +
                 member("mode", character.mode == development::preview::PreviewMotionMode::Manual
                                    ? "\"manual\""
                                    : "\"steered\"") +
                 "}") +
      ",\n";
  json +=
      "  " +
      member(
          "input",
          "{" + member("move", "[" + number(facts.move[0]) + ", " + number(facts.move[1]) + "]") +
              ", " + member("move_source", facts.drive ? "\"drive\"" : "\"controller\"") + ", " +
              member("steering_yaw_degrees", number(facts.steering_yaw)) + ", " +
              member("steering_basis", facts.steering_fixed ? "\"fixed\"" : "\"camera\"") + "}") +
      ",\n";
  const game::alicia::LocomotionState& animation = facts.animation;
  json += "  " +
          member("locomotion",
                 "{" + member("on", flag(facts.locomotion)) + ", " +
                     member("weights", "{" + member("stand", number(animation.weights[0])) + ", " +
                                           member("walk", number(animation.weights[1])) + ", " +
                                           member("dash", number(animation.weights[2])) + "}") +
                     ", " + member("rate", number(animation.rate)) + ", " +
                     member("coordinate", number(animation.coordinate)) + ", " +
                     member("phase", number(facts.phase)) + "}") +
          ",\n";
  const development::preview::PreviewCameraView& camera = *facts.camera;
  std::string orbit = "null";
  if (camera.orbit) {
    orbit = "{" + member("yaw", number(camera.orbit->yaw)) + ", " +
            member("pitch", number(camera.orbit->pitch)) + ", " +
            member("distance", number(camera.orbit->distance)) + ", " +
            member("offset", vector(camera.orbit->offset)) + "}";
  }
  json += "  " +
          member("camera",
                 "{" +
                     member("mode", camera.mode == development::preview::PreviewCameraMode::Game
                                        ? "\"game\""
                                        : "\"orbit\"") +
                     ", " + member("eye", vector(camera.view.eye)) + ", " +
                     member("target", vector(camera.view.target)) + ", " +
                     member("vertical_fov", number(camera.view.vertical_fov)) + ", " +
                     member("cut", flag(camera.cut)) + ", " + member("orbit", orbit) + ", " +
                     member("envelope", "{" + member("min", vector(character.bounds.min)) + ", " +
                                            member("max", vector(character.bounds.max)) + "}") +
                     "}") +
          ",\n";
  json += "  " + member("switches", "{" + facts.switches + "}") + ",\n";
  json += "  " +
          member("rig", "{" + member("present", flag(character.rig_present)) + ", " +
                            member("attached", flag(facts.rig_attached)) + ", " +
                            member("simulated", flag(character.rig_simulated)) + ", " +
                            member("reset", flag(character.rig_reset)) + ", " +
                            member("time", number(facts.rig_time)) + "}") +
          ",\n";
  const game::wind::WindDriverStep& wind = *facts.wind;
  json += "  " +
          member("wind", "{" + member("driven", flag(wind.ok)) + ", " +
                             member("time", number(wind.time)) + ", " +
                             member("gust_left", number(wind.gust_left)) + ", " +
                             member("gust_duration", number(wind.gust_duration)) + ", " +
                             member("gust_strength", number(wind.gust_strength)) + ", " +
                             member("gust_direction", vector(wind.gust_direction)) + "}") +
          "\n";
  json += "}\n";
  return json;
}

std::filesystem::path sidecar_path(const std::filesystem::path& dump) {
  std::filesystem::path path = dump;
  path.replace_extension(".json");
  return path;
}

} // namespace bw::dev_viewer
