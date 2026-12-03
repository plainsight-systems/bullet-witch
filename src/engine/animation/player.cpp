#include "bw/animation/player.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/controls.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/sampling.hpp"
#include "bw/animation/weighted_set.hpp"
#include "transform_math.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/animation/player.hpp: clip
// and weighted set sources, every layer kind with its weight, fades with
// the output-so-far rule and the shortened blend, the three starts, rate,
// coordinate and stop requests, the blend-out stop and hold, weight
// tracks through fades and the stack, groups and the stops they make,
// play ids and play events, root motion and events, the aims, the
// evaluation and the publication.
//
// Play events. A request changes only the requested copy of the layers, so
// the BlendingOut events it raises (a replaced or stopped play) and the
// Ended events of the plays a blend of 0 clears are queued when it is made
// and handed out first by the advance that takes it; the advance then adds
// those it raises itself. Each play keeps whether it raised each kind, so
// none is raised twice. A play's Ended is raised where it leaves its layer:
// when the fade that carried it out ends, when its layer's stop fade
// reaches 0, or when a blend of 0 clears it. Every stop that brings a
// layer's weight to 0 empties it in that advance, a blend-out stop with no
// time left included, whatever its current source's clock says (contract
// 3c). When the current source finished in that advance, the advance
// records the layer's report as the source finished, at weight 0 and with
// no source held (layers.hpp, contract 5); layer_report states that record
// until the next advance. BlendedIn is checked after
// a layer's fades move and before the blend-out stops of that advance
// begin: a play whose fades end in the advance in which its own blend-out
// begins raises BlendedIn, then BlendingOut.
//
// Aims. An aim keeps the last point it was given after set_aim takes it
// away, so its weight fades out toward that point; set_aim takes effect at
// once, and the next advance moves the weight. A world point is brought
// into model space by the inverse of the evaluation's character transform,
// which player.hpp requires to be rigid.
//
// Times. A clip source's time is in its clip's frames: a request's seconds
// are times its clip's rate, and advance moves it by step * its rate * the
// clip's rate frames. A weighted set's time is its one normalized time,
// from 0 to 1, moved by step * its rate / the set's length.
//
// A rate below 0 plays a source backward: its time falls, a looping source
// wraps from 0 to its end and one that does not loop stops at 0, which is
// then its end. Sampling's root difference and event run are defined
// forward (sampling.hpp, contracts 4 and 5), so a backward stretch from b
// down to a is taken as the inverse of the forward difference from a to b,
// and its events as the forward run from a to b, the event at b left out
// after a source's first advance, handed out last to first.
//
// Requests and allocation. A request is checked against, and applied to,
// the layers as the requests since the last advance have made them
// (`requested`); the next advance takes that copy whole, so layer_report
// and the publication state the last advance until then. Everything a
// request adds is reserved in both copies when it is made, and every
// scratch pose and track array is sized when a source is added, so
// advance, evaluate and publication allocate nothing. One exception: the
// events of an advance are reserved for two cycles of every live source, so
// a step that carries a looping source through more than one whole cycle
// may grow the event list.
namespace bw::animation {
namespace {

enum class SourceKind : std::uint8_t { Clip, Set };

// A source the player holds.
struct SourceEntry {
  SourceKind kind{SourceKind::Clip};
  const ClipAssetView* clip{};
  const ClipSetAssetView* set{};
  // Set: the clip source of each sample.
  std::vector<std::uint32_t> sample_clips{};
  // Clip: each weight track's position in the player's name table.
  std::vector<std::uint32_t> track_names{};
  // Clip: the track of the skeleton's root bone, if the clip has one.
  std::optional<ClipTrackRecord> root_track{};
};

// Up to kMaxSetWeights clip sources and their weights: a clip source alone
// at weight 1, or a set's looked-up clips, merged by clip source, heaviest
// first.
struct ClipWeights {
  std::array<std::uint32_t, kMaxSetWeights> clips{};
  std::array<float, kMaxSetWeights> weights{};
  std::uint32_t count{};
};

// A source live in a layer.
struct Live {
  std::uint32_t source{};
  // Frames at the clip's rate, or the set's normalized time.
  float time{};
  float rate{1.0F};
  bool looping{};
  // Set by the first advance after the request; that advance's events
  // include the start time.
  bool started{};
  // A source that does not loop reached its end.
  bool ended{};
  // It reached its end in the last advance.
  bool finished_now{};
  // Its fade in over the output so far (contract 3b); seconds 0 is whole.
  float fade_seconds{};
  float fade_elapsed{};
  FadeCurve curve{FadeCurve::Smoothstep};
  float blend_out_seconds{};
  bool hold{};
  // A set's coordinate and the lookup's weights at it.
  float coordinate{};
  ClipWeights clips{};
  // Its fade weight on its curve, and its share of the layer's output:
  // its fade weight times one minus every newer source's.
  float weight{1.0F};
  float effective{1.0F};
  // Its root difference over the last advance.
  LocalTransform root{identity_transform()};
  // The play that put it here (layers.hpp, contract 6), whether a stop or a
  // newer play interrupted it, and which of its events it has raised
  // (player.hpp, contract 3f).
  PlayId play{};
  bool interrupted{};
  bool raised_in{};
  bool raised_out{};
  bool raised_ended{};
  // A source leaving on its own (layers.hpp, contract 2): its weight moves
  // from leave_from to 0 over leave_seconds.
  float leave_from{};
  float leave_seconds{};
  float leave_elapsed{};
};

// A move of a layer's weight from `from` to `to` over `seconds` on `curve`.
struct WeightFade {
  float from{};
  float to{};
  float seconds{};
  float elapsed{};
  FadeCurve curve{FadeCurve::Smoothstep};
};

struct LayerState {
  // Oldest first; the last is the layer's current source.
  std::vector<Live> sources{};
  float weight{};
  WeightFade fade{};
  // A stop of the layer is under way: a stop request (contract 3c), a
  // play's stop (3d, 3e) or its current source's blend-out stop. Root
  // motion is chosen before the advance's own blend-out stops begin, so a
  // layer with it set at that point gives none (contract 4) until a play
  // lands on it or it empties.
  bool blending_out{};
  LocalTransform root{identity_transform()};
  // The sources a play with an outgoing blend time replaced, each leaving
  // on its own (layers.hpp, contract 2), oldest first.
  std::vector<Live> leaving{};
};

bool finite(float value) noexcept { return std::isfinite(value); }

void copy_layer(LayerState& to, const LayerState& from) {
  to.sources.assign(from.sources.begin(), from.sources.end());
  to.weight = from.weight;
  to.fade = from.fade;
  to.blending_out = from.blending_out;
  to.root = from.root;
  to.leaving.assign(from.leaving.begin(), from.leaving.end());
}

// Each source's share of the layer's output, from the fade weights: the
// fold out = blend(out, next, w) gives source i w_i times the product of
// (1 - w_j) over every newer j, and the oldest the product alone.
void set_effective(std::vector<Live>& sources) noexcept {
  float above = 1.0F;
  for (std::size_t i = sources.size(); i-- > 0;) {
    const float w = i == 0 ? 1.0F : sources[i].weight;
    sources[i].effective = w * above;
    above *= 1.0F - w;
  }
}

LocalTransform inverse(const LocalTransform& t) noexcept {
  LocalTransform out = identity_transform();
  out.rotation = math::conjugate(t.rotation);
  const math::Vec3 moved = math::rotate(out.rotation, t.translation);
  out.translation = math::Vec3{-moved[0], -moved[1], -moved[2]};
  return out;
}

// `into` blended toward `next` by w, one transform (blend_poses).
void blend_one(LocalTransform& into, const LocalTransform& next, float w) noexcept {
  const std::array<std::span<const LocalTransform>, 2> poses{
      std::span<const LocalTransform>(&into, 1), std::span<const LocalTransform>(&next, 1)};
  const std::array<float, 2> weights{1.0F - w, w};
  blend_poses(poses, weights, std::span<LocalTransform>(&into, 1));
}

// Whether `ancestor` is a proper ancestor of `bone`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool is_ancestor(const Skeleton& skeleton, std::uint32_t ancestor, std::uint32_t bone) noexcept {
  std::int32_t at = skeleton.parents[bone];
  while (at != kNoParent) {
    if (static_cast<std::uint32_t>(at) == ancestor) {
      return true;
    }
    at = skeleton.parents[static_cast<std::size_t>(at)];
  }
  return false;
}

// An aim's listed bones each a proper ancestor of the next, the last a
// proper ancestor of the end bone.
bool aim_is_chain(const Skeleton& skeleton, const BoundRigView& rig, const BoundAimRecord& aim) {
  for (std::uint32_t k = 0; k < aim.bone_count; ++k) {
    const std::uint32_t bone = rig.aim_bone(aim.first_bone + k).bone;
    const bool last = k + 1U == aim.bone_count;
    const std::uint32_t next = last ? aim.end_bone : rig.aim_bone(aim.first_bone + k + 1U).bone;
    if (!is_ancestor(skeleton, bone, next)) {
      return false;
    }
  }
  return true;
}

} // namespace

struct Player::State {
  const Skeleton* skeleton{};
  BoundRigView rig{};
  std::uint32_t root_bone{};
  std::vector<SourceEntry> sources{};
  // The layers as the last advance left them, which layer_report states,
  // and as the requests since have made them, which the next advance takes.
  std::vector<LayerState> layers{};
  std::vector<LayerState> requested{};
  // Contract 10: per bone, 1 when apply_secondary gave it or one above it a
  // new model transform; 2 when it was named.
  std::vector<std::uint8_t> moved{};
  // Per layer: the mask's weight per bone for an override layer, else
  // empty.
  std::vector<std::vector<float>> masks{};
  // The untracked transforms of an additive source: no delta.
  std::vector<LocalTransform> identity{};
  // The stack's pose, and scratch poses: a layer's output, a source's, a
  // set's second clip's.
  std::vector<LocalTransform> pose{};
  std::vector<LocalTransform> layer_pose{};
  std::vector<LocalTransform> source_pose{};
  std::vector<LocalTransform> clip_pose{};
  // Weight track names, unique, in the order sources were added; and per
  // name the stack's value and whether a live applied source carries it,
  // with the same scratch as the poses.
  std::vector<std::string_view> names{};
  std::vector<float> stack_values{};
  std::vector<std::uint8_t> carried{};
  std::vector<float> layer_values{};
  std::vector<float> source_values{};
  std::vector<float> clip_values{};
  // The names carried, in first-carried order.
  std::vector<std::uint32_t> carried_order{};
  std::vector<float> model{};
  std::vector<float> skinning{};
  std::vector<std::string_view> track_names{};
  std::vector<float> track_values{};
  std::vector<PublishedEvent> events{};
  // Per event, where in the advance's step it falls, from 0 to 1.
  std::vector<float> event_at{};
  LocalTransform root_motion{identity_transform()};
  bool pose_changed{};
  // Plays accepted so far; the next is id accepted + 1.
  std::uint64_t accepted{};
  // Events raised by requests since the last advance, which the next one
  // hands out first; the last advance's events; and that advance's Ended
  // and BlendedIn events while it runs.
  std::vector<PlayEvent> pending_out{};
  std::vector<PlayEvent> pending_ended{};
  std::vector<PlayEvent> play_events{};
  std::vector<PlayEvent> ended_events{};
  std::vector<PlayEvent> in_events{};
  // Per aim: its last point, whether it has one now, and its weight.
  struct AimState {
    AimPoint point{};
    bool has_point{};
    float weight{};
  };
  std::vector<AimState> aims{};
  // Contract 9: per face slot, its clip source.
  std::vector<std::optional<SourceId>> face_sources{};
  // Per layer, the last advance's report (layers.hpp, contract 5), and
  // whether that advance recorded it as the layer emptied.
  std::vector<LayerReport> reports{};
  std::vector<std::uint8_t> recorded{};

  [[nodiscard]] const SourceEntry& entry(std::uint32_t source) const noexcept {
    return sources[source];
  }
  [[nodiscard]] const ClipAssetView& clip(std::uint32_t source) const noexcept {
    return *sources[source].clip;
  }

  // A live source's clip sources and weights (ClipWeights).
  [[nodiscard]] ClipWeights clips_of(std::uint32_t source, const SetWeights& looked_up) const;
  // A source's length in seconds at `clips` (layers.hpp: a clip's end over
  // its rate; a set's length).
  [[nodiscard]] float seconds_of(const Live& live) const noexcept;
  [[nodiscard]] float phase_of(const Live& live) const noexcept;
  [[nodiscard]] float seconds_left(const Live& live) const noexcept;

  void advance_layer(std::uint32_t index, LayerState& layer, float step);
  void move_source(Live& live, float step, bool collect);
  void sample_source(const Live& live, bool additive, std::span<LocalTransform> out,
                     std::span<float> values);
  void sample_clip_source(std::uint32_t source, float time, bool additive,
                          std::span<LocalTransform> out, std::span<float> values);
  void evaluate_layer(const LayerState& layer, bool additive);
  void note_carried(const LayerState& layer);
  void note_carried(const Live& live);
  void advance_leaving(LayerState& layer, float step);
  void reserve_for(std::uint32_t layer);
  void reserve_events();
  // Whether layer l is an override layer whose mask gives the root bone
  // weight (contracts 3e and 4).
  [[nodiscard]] bool root_weighted(std::uint32_t l) const noexcept {
    return !masks[l].empty() && masks[l][root_bone] > kWeightThreshold;
  }
  void interrupt(LayerState& layer);
  void stop_by_play(LayerState& layer, float seconds, FadeCurve curve);
  void raise_ended(Live& live);
  // Layers.hpp, contract 5: the report of a layer that empties in this
  // advance as its current source finishes.
  void record_finish(std::uint32_t layer, const Live& current) noexcept;
  // A layer's report from what it holds.
  [[nodiscard]] LayerReport report_of(std::uint32_t layer) const noexcept;
};

ClipWeights Player::State::clips_of(std::uint32_t source, const SetWeights& looked_up) const {
  ClipWeights out{};
  const SourceEntry& e = entry(source);
  if (e.kind == SourceKind::Clip) {
    out.clips[0] = source;
    out.weights[0] = 1.0F;
    out.count = 1;
    return out;
  }
  // Samples given one clip source are merged (contract 2).
  for (std::uint32_t k = 0; k < looked_up.count; ++k) {
    const std::uint32_t clip = e.sample_clips[looked_up.samples[k]];
    if (out.count == 1U && out.clips[0] == clip) {
      out.weights[0] += looked_up.weights[k];
      continue;
    }
    out.clips[out.count] = clip;
    out.weights[out.count] = looked_up.weights[k];
    ++out.count;
  }
  if (out.count == 2U && out.weights[1] > out.weights[0]) {
    std::swap(out.clips[0], out.clips[1]);
    std::swap(out.weights[0], out.weights[1]);
  }
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:809-906
float Player::State::seconds_of(const Live& live) const noexcept {
  if (entry(live.source).kind == SourceKind::Clip) {
    return clip(live.source).seconds();
  }
  // set_length takes clips of a length above 0; a clip of none has no rate
  // over its length to add.
  std::array<float, kMaxSetWeights> seconds{};
  std::array<float, kMaxSetWeights> weights{};
  std::size_t count = 0;
  for (std::uint32_t k = 0; k < live.clips.count; ++k) {
    const float s = clip(live.clips.clips[k]).seconds();
    if (s > 0.0F) {
      seconds[count] = s;
      weights[count] = live.clips.weights[k];
      ++count;
    }
  }
  return set_length(std::span<const float>(seconds).first(count),
                    std::span<const float>(weights).first(count));
}

float Player::State::phase_of(const Live& live) const noexcept {
  if (entry(live.source).kind == SourceKind::Set) {
    return live.time;
  }
  const float end = clip(live.source).header().end;
  return end > 0.0F ? live.time / end : 0.0F;
}

// The seconds left at the source's rate: to its end, or for a looping
// source to the end of its present cycle; going backward, to 0.
float Player::State::seconds_left(const Live& live) const noexcept {
  const bool set = entry(live.source).kind == SourceKind::Set;
  const float span = set ? 1.0F : clip(live.source).header().end;
  // The units of time one second carries at rate 1.
  float per_second = 0.0F;
  if (set) {
    const float length = seconds_of(live);
    per_second = length > 0.0F ? 1.0F / length : 0.0F;
  } else {
    per_second = clip(live.source).header().rate;
  }
  const float speed = per_second * live.rate;
  const float units = speed >= 0.0F ? span - live.time : live.time;
  if (units <= 0.0F) {
    return 0.0F;
  }
  // A source that does not move never reaches its end.
  return speed == 0.0F ? std::numeric_limits<float>::infinity() : units / std::abs(speed);
}

Player::Player() = default;
Player::Player(Player&&) noexcept = default;
Player& Player::operator=(Player&&) noexcept = default;
Player::~Player() = default;

PlayerFailure create_player(const Skeleton& skeleton, const BoundRigView& rig, Player& out) {
  out = Player{};
  if (rig.header().bone_count != skeleton.bone_count()) {
    return {PlayerError::RigSkeletonMismatch, 0};
  }
  for (std::uint32_t a = 0; a < rig.aim_count(); ++a) {
    if (!aim_is_chain(skeleton, rig, rig.aim(a))) {
      return {PlayerError::AimNotAChain, a};
    }
  }
  Player built;
  built.state_ = std::make_unique<Player::State>();
  Player::State& state = *built.state_;
  state.skeleton = &skeleton;
  state.rig = rig;
  for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
    if (skeleton.parents[b] == kNoParent) {
      state.root_bone = b;
      break;
    }
  }
  const std::size_t bones = skeleton.bone_count();
  state.layers.resize(rig.layer_count());
  state.requested.resize(rig.layer_count());
  state.layers[0].weight = 1.0F;
  state.requested[0].weight = 1.0F;
  state.masks.resize(rig.layer_count());
  for (std::uint32_t l = 0; l < rig.layer_count(); ++l) {
    const BoundLayerRecord layer = rig.layer(l);
    if (static_cast<LayerKind>(layer.kind) == LayerKind::Override) {
      state.masks[l].resize(bones);
      for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
        state.masks[l][b] = rig.mask_weight(layer.mask, b);
      }
    }
  }
  state.identity.assign(bones, identity_transform());
  state.pose = skeleton.rest;
  state.layer_pose = skeleton.rest;
  state.source_pose = skeleton.rest;
  state.clip_pose = skeleton.rest;
  state.model.assign(bones * kTransformFloats, 0.0F);
  state.skinning.assign(bones * kTransformFloats, 0.0F);
  state.moved.assign(bones, std::uint8_t{0});
  state.aims.resize(rig.aim_count());
  state.reports.resize(rig.layer_count());
  state.recorded.resize(rig.layer_count());
  out = std::move(built);
  return {};
}

PlayerError Player::add_clip(const ClipAssetView& clip, SourceId& id) {
  State& state = *state_;
  // Contract 2: a clip with bone tracks plays by bone position, so its
  // bone count and the names hash it states are the skeleton's.
  const ClipPayloadHeader& header = clip.header();
  const std::uint64_t names_hash =
      (std::uint64_t{header.skeleton_names_hash_high} << 32U) | header.skeleton_names_hash_low;
  if ((header.bone_count != 0U && header.bone_count != state.skeleton->bone_count()) ||
      (clip.track_count() != 0U && names_hash != state.skeleton->names_hash)) {
    return PlayerError::ClipSkeletonMismatch;
  }
  SourceEntry added{};
  added.kind = SourceKind::Clip;
  added.clip = &clip;
  for (std::uint32_t t = 0; t < clip.track_count(); ++t) {
    const ClipTrackRecord track = clip.track(t);
    if (track.bone == state.root_bone) {
      added.root_track = track;
    }
  }
  std::vector<std::string_view> names = state.names;
  for (std::uint32_t w = 0; w < clip.weight_track_count(); ++w) {
    const std::string_view name = clip.weight_track_name(w);
    const auto found = std::find(names.begin(), names.end(), name);
    added.track_names.push_back(static_cast<std::uint32_t>(found - names.begin()));
    if (found == names.end()) {
      names.push_back(name);
    }
  }
  const std::size_t n = names.size();
  state.names = std::move(names);
  state.stack_values.resize(n, 0.0F);
  state.carried.resize(n, 0U);
  state.layer_values.resize(n, 0.0F);
  state.source_values.resize(n, 0.0F);
  state.clip_values.resize(n, 0.0F);
  state.carried_order.reserve(n);
  state.track_names.reserve(n);
  state.track_values.reserve(n);
  id = SourceId{static_cast<std::uint32_t>(state.sources.size())};
  state.sources.push_back(std::move(added));
  return PlayerError::None;
}

PlayerError Player::add_set(const ClipSetAssetView& set, std::span<const SourceId> clips,
                            SourceId& id) {
  State& state = *state_;
  if (clips.size() != set.sample_count()) {
    return PlayerError::SetClipsInvalid;
  }
  SourceEntry added{};
  added.kind = SourceKind::Set;
  added.set = &set;
  for (const SourceId clip : clips) {
    if (!clip.valid() || clip.index >= state.sources.size() ||
        state.sources[clip.index].kind != SourceKind::Clip ||
        state.sources[clip.index].clip->track_count() == 0U) {
      return PlayerError::SetClipsInvalid;
    }
    added.sample_clips.push_back(clip.index);
  }
  id = SourceId{static_cast<std::uint32_t>(state.sources.size())};
  state.sources.push_back(std::move(added));
  return PlayerError::None;
}

// What a request adds is reserved in both copies of the layers, and the
// events for two cycles of every live source.
void Player::State::reserve_for(std::uint32_t layer) {
  layers[layer].sources.reserve(requested[layer].sources.capacity());
  layers[layer].leaving.reserve(requested[layer].leaving.capacity());
  std::size_t events_room = 0;
  for (const LayerState& l : requested) {
    for (const Live& live : l.leaving) {
      const std::size_t count =
          entry(live.source).kind == SourceKind::Clip ? entry(live.source).clip->event_count() : 0U;
      events_room += 2U * count;
    }
    for (const Live& live : l.sources) {
      std::size_t most = 0;
      const SourceEntry& e = entry(live.source);
      if (e.kind == SourceKind::Clip) {
        most = e.clip->event_count();
      } else {
        for (const std::uint32_t c : e.sample_clips) {
          most = std::max<std::size_t>(most, clip(c).event_count());
        }
      }
      events_room += 2U * most;
    }
  }
  events.reserve(events_room);
  event_at.reserve(events_room);
}

// MEM.9: every play event the next advance can raise has room. Each live
// source's play raises at most one of each kind, and the queued events are
// handed out as they are.
void Player::State::reserve_events() {
  std::size_t lives = 0;
  for (const LayerState& l : requested) {
    lives += l.sources.size() + l.leaving.size();
  }
  const std::size_t queued = pending_out.size() + pending_ended.size();
  play_events.reserve(queued + (3U * lives));
  ended_events.reserve(pending_ended.size() + lives);
  in_events.reserve(lives);
}

// Contract 3f: the current play of a layer that a newer play or a stop
// stops is interrupted, and raises its BlendingOut unless it already did.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1566-1571, 1574-1600, 1630
void Player::State::interrupt(LayerState& layer) {
  if (layer.sources.empty()) {
    return;
  }
  Live& current = layer.sources.back();
  current.interrupted = true;
  if (!current.raised_out) {
    current.raised_out = true;
    pending_out.push_back({current.play, PlayEventKind::BlendingOut, true});
  }
}

// Contracts 3d and 3e: a stop made by a play, over its blend time as
// requested and on its curve; a layer already stopping keeps the shorter of
// the time its stop has left and the new one.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2765-2770, 3671-3694, 2835-2865
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1630-1647
void Player::State::stop_by_play(LayerState& layer, float seconds, FadeCurve curve) {
  interrupt(layer);
  if (layer.blending_out && layer.fade.to == 0.0F &&
      layer.fade.seconds - layer.fade.elapsed <= seconds) {
    return;
  }
  layer.fade = WeightFade{layer.weight, 0.0F, seconds, 0.0F, curve};
  layer.blending_out = true;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1743-1782, 2784-2790
void Player::State::raise_ended(Live& live) {
  if (!live.raised_ended) {
    live.raised_ended = true;
    ended_events.push_back({live.play, PlayEventKind::Ended, live.interrupted});
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimNode_StateMachine.cpp:56-76, 603-612, 994-1052
// Omitted: the cubic that shortens the time under the cubic curve
// (AnimNode_StateMachine.cpp:78-96); the time is multiplied by one minus
// the weight under either curve (animation.md, invariant 9).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:601-605, 797-806
// Omitted: sync groups and marker matching (BlendSpace.cpp:573-729); a
// LayerPhase start takes the layer's current source's phase.
PlayResult Player::request(const PlayRequest& play) {
  State& state = *state_;
  if (play.layer >= state.rig.layer_count()) {
    return {RequestError::LayerUnknown, {}};
  }
  if (!play.source.valid() || play.source.index >= state.sources.size()) {
    return {RequestError::SourceUnknown, {}};
  }
  const SourceEntry& source = state.entry(play.source.index);
  const auto kind = static_cast<LayerKind>(state.rig.layer(play.layer).kind);
  if (source.kind == SourceKind::Clip && source.clip->track_count() == 0U &&
      kind != LayerKind::Additive) {
    return {RequestError::NoBoneTrack, {}};
  }
  if (!finite(play.start.value) || !finite(play.blend_seconds) || !finite(play.rate) ||
      !finite(play.blend_out_seconds) || play.blend_seconds < 0.0F ||
      play.blend_out_seconds < 0.0F) {
    return {RequestError::ValueInvalid, {}};
  }
  // Layers.hpp, contract 2: an outgoing blend time is read on an Additive
  // layer only.
  const float outgoing = play.outgoing_blend_seconds.value_or(0.0F);
  if (play.outgoing_blend_seconds.has_value() &&
      (!finite(outgoing) || outgoing < 0.0F || kind != LayerKind::Additive)) {
    return {RequestError::ValueInvalid, {}};
  }
  LayerState& layer = state.requested[play.layer];
  Live live{};
  live.source = play.source.index;
  live.rate = play.rate;
  live.looping = play.looping;
  live.curve = play.curve;
  live.blend_out_seconds = play.blend_out_seconds;
  live.hold = play.hold;
  if (source.kind == SourceKind::Set) {
    // A set starts at coordinate 0, brought into its axis's range by the
    // lookup, until a coordinate request moves it.
    live.coordinate = 0.0F;
    live.clips = state.clips_of(live.source, lookup_set(*source.set, 0.0F));
  } else {
    live.clips = state.clips_of(live.source, SetWeights{});
  }
  const bool set = source.kind == SourceKind::Set;
  const float length = state.seconds_of(live);
  const float span = set ? 1.0F : source.clip->header().end;
  switch (play.start.kind) {
  case StartKind::Time:
    if (play.start.value < 0.0F || play.start.value > length) {
      return {RequestError::StartPastEnd, {}};
    }
    live.time = length > 0.0F ? play.start.value / length * span : 0.0F;
    break;
  case StartKind::Phase:
    if (play.start.value < 0.0F || play.start.value > 1.0F) {
      return {RequestError::StartPastEnd, {}};
    }
    live.time = play.start.value * span;
    break;
  case StartKind::LayerPhase:
    if (layer.sources.empty()) {
      return {RequestError::StartNeedsSource, {}};
    }
    live.time = state.phase_of(layer.sources.back()) * span;
    break;
  }
  // layers.hpp, contract 6: the n-th accepted play is id n.
  ++state.accepted;
  live.play = PlayId{state.accepted};
  // Contract 3f: the play this one replaces on its layer is interrupted.
  state.interrupt(layer);
  if (play.outgoing_blend_seconds.has_value() && !layer.sources.empty()) {
    // Layers.hpp, contract 2: what the play replaces leaves on its own, from
    // its share of the layer's output.
    set_effective(layer.sources);
    for (Live& left : layer.sources) {
      left.leave_from = left.effective * layer.weight;
      left.leave_seconds = outgoing;
      left.leave_elapsed = 0.0F;
      if (left.leave_from <= kWeightThreshold || outgoing <= 0.0F) {
        if (!left.raised_ended) {
          left.raised_ended = true;
          state.pending_ended.push_back({left.play, PlayEventKind::Ended, left.interrupted});
        }
        continue;
      }
      layer.leaving.push_back(left);
    }
    layer.sources.clear();
  }
  if (layer.sources.empty()) {
    // Contract 3a: taken whole; above the base the layer's weight fades it
    // in.
    layer.sources.push_back(live);
  } else {
    // Contract 3b: the weight the requested source still has shortens the
    // blend.
    set_effective(layer.sources);
    float held = 0.0F;
    for (const Live& existing : layer.sources) {
      if (existing.source == live.source) {
        held += existing.effective;
      }
    }
    const float seconds = play.blend_seconds * (1.0F - std::min(held, 1.0F));
    if (seconds <= 0.0F) {
      // Contract 3f: what the new source replaces at once leaves the layer
      // in the advance that takes it.
      for (Live& left : layer.sources) {
        if (!left.raised_ended) {
          left.raised_ended = true;
          state.pending_ended.push_back({left.play, PlayEventKind::Ended, left.interrupted});
        }
      }
      layer.sources.clear();
      layer.sources.push_back(live);
    } else {
      live.fade_seconds = seconds;
      live.weight = 0.0F;
      layer.sources.push_back(live);
    }
  }
  if (play.layer != 0U) {
    layer.fade = WeightFade{layer.weight, 1.0F, play.blend_seconds, 0.0F, play.curve};
    layer.blending_out = false;
  }
  // Contract 3d: the group's other layers that hold a source; 3e: on a
  // root-weighted layer, every other root-weighted layer in a group.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2784-2797, 2811-2815
  // Omitted: a play that leaves the other montages of its group playing
  // (bStopAllMontages false, AnimInstance.h:626-634); no caller asks for
  // two ability clips in one group.
  const std::uint32_t group = state.rig.layer(play.layer).group;
  if (group != kNoGroup) {
    const bool root = state.root_weighted(play.layer);
    for (std::uint32_t l = 1; l < state.rig.layer_count(); ++l) {
      const std::uint32_t other = state.rig.layer(l).group;
      const bool stops = other == group || (root && other != kNoGroup && state.root_weighted(l));
      if (l != play.layer && stops && !state.requested[l].sources.empty()) {
        state.stop_by_play(state.requested[l], play.blend_seconds, play.curve);
      }
    }
  }
  state.reserve_for(play.layer);
  state.reserve_events();
  return {RequestError::None, live.play};
}

RequestError Player::request(const RateRequest& rate) {
  State& state = *state_;
  if (rate.layer >= state.rig.layer_count()) {
    return RequestError::LayerUnknown;
  }
  if (!finite(rate.rate)) {
    return RequestError::ValueInvalid;
  }
  LayerState& layer = state.requested[rate.layer];
  if (layer.sources.empty()) {
    return RequestError::RateNeedsSource;
  }
  layer.sources.back().rate = rate.rate;
  return RequestError::None;
}

RequestError Player::request(const CoordinateRequest& coordinate) {
  State& state = *state_;
  if (coordinate.layer >= state.rig.layer_count()) {
    return RequestError::LayerUnknown;
  }
  if (!finite(coordinate.coordinate)) {
    return RequestError::ValueInvalid;
  }
  LayerState& layer = state.requested[coordinate.layer];
  if (layer.sources.empty() || state.entry(layer.sources.back().source).kind != SourceKind::Set) {
    return RequestError::CoordinateNeedsSet;
  }
  Live& live = layer.sources.back();
  live.coordinate = coordinate.coordinate;
  live.clips =
      state.clips_of(live.source, lookup_set(*state.entry(live.source).set, live.coordinate));
  return RequestError::None;
}

RequestError Player::request(const StopRequest& stop) {
  State& state = *state_;
  if (stop.layer >= state.rig.layer_count()) {
    return RequestError::LayerUnknown;
  }
  if (stop.layer == 0U) {
    return RequestError::StopOfBase;
  }
  if (!finite(stop.blend_seconds) || stop.blend_seconds < 0.0F) {
    return RequestError::ValueInvalid;
  }
  LayerState& layer = state.requested[stop.layer];
  // Contract 3c: on a layer already stopping, by a stop request, by a
  // play's stop (3d, 3e) or by its own blend-out stop, the request changes
  // nothing: the stop under way keeps its time and its play's `interrupted`
  // stays as it is (3f).
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2870-2884, 4451-4455,
  // 3701-3710, 2946-2955, 2666-2689
  if (layer.sources.empty() || layer.blending_out) {
    return RequestError::None;
  }
  // Contract 3f: its play is interrupted and raises its BlendingOut.
  state.interrupt(layer);
  state.reserve_events();
  layer.fade = WeightFade{layer.weight, 0.0F, stop.blend_seconds, 0.0F, stop.curve};
  // From here the layer is stopping: its current source's blend-out stop
  // does not begin, and it gives no root motion (contract 4).
  layer.blending_out = true;
  return RequestError::None;
}

RequestError Player::set_aim(std::uint32_t aim, const std::optional<AimPoint>& point) {
  if (aim >= state_->rig.aim_count()) {
    return RequestError::ControlUnknown;
  }
  if (!point.has_value()) {
    // The last point is kept for the weight's fade out.
    state_->aims[aim].has_point = false;
    return RequestError::None;
  }
  if (!finite(point->point[0]) || !finite(point->point[1]) || !finite(point->point[2])) {
    return RequestError::ValueInvalid;
  }
  state_->aims[aim].point = *point;
  state_->aims[aim].has_point = true;
  return RequestError::None;
}

namespace {

// One stretch of a source's time within one cycle: from `from` to `to` in
// the source's units, falling when `to` is below `from`; `include` when the
// event at `from` is the stretch's; `before` the units the advance moved
// the source before this stretch.
struct Stretch {
  float from{};
  float to{};
  bool include{};
  float before{};
};

// The stretches of a move by `delta` from `time` on a timeline of `span`
// units, split at a loop; `time` and the end notes are updated. A looping
// source wraps; one that does not stops at its end (0 going backward).
template <typename Visit>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void move_time(float& time, float delta, float span, bool looping, bool include, bool& ended,
               bool& finished, Visit&& visit) {
  float from = time;
  float before = 0.0F;
  if (looping && span > 0.0F) {
    float to = from + delta;
    while (to > span) {
      visit(Stretch{from, span, include, before});
      before += span - from;
      include = true;
      from = 0.0F;
      to -= span;
    }
    while (to < 0.0F) {
      visit(Stretch{from, 0.0F, include, before});
      before += from;
      include = true;
      from = span;
      to += span;
    }
    visit(Stretch{from, to, include, before});
    time = to;
    return;
  }
  const float to = std::clamp(from + delta, 0.0F, span);
  visit(Stretch{from, to, include, before});
  time = to;
  const bool at_end = delta >= 0.0F ? to >= span : to <= 0.0F;
  if (!ended && delta != 0.0F && at_end) {
    ended = true;
    finished = true;
  }
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:1562-1596
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:809-906
// Omitted: the weight filter on collected events (AnimNotifyQueue.cpp:53-78)
// beyond the layer's weight above kWeightThreshold.
void Player::State::move_source(Live& live, float step, bool collect) {
  const SourceEntry& e = entry(live.source);
  const bool set = e.kind == SourceKind::Set;
  const float span = set ? 1.0F : clip(live.source).header().end;
  float delta = 0.0F;
  if (set) {
    const float length = seconds_of(live);
    delta = length > 0.0F ? step * live.rate / length : 0.0F;
  } else {
    delta = step * live.rate * clip(live.source).header().rate;
  }
  const float total = std::abs(delta);
  // A set's root difference is each of its clips' over the clip's own
  // frames, blended by the lookup's weights; its events are those of its
  // heaviest clip.
  std::array<LocalTransform, kMaxSetWeights> roots{identity_transform(), identity_transform()};
  const std::uint32_t heaviest = live.clips.clips[0];
  const auto visit = [&](const Stretch& s) {
    for (std::uint32_t k = 0; k < live.clips.count; ++k) {
      const std::uint32_t c = live.clips.clips[k];
      const ClipAssetView& view = clip(c);
      const float scale = set ? view.header().end : 1.0F;
      const float from = s.from * scale;
      const float to = s.to * scale;
      const bool forward = to >= from;
      const float low = forward ? from : to;
      const float high = forward ? to : from;
      const LocalTransform moved = animation::root_motion(view, root_bone, low, high);
      roots[k] = compose_root_motion(roots[k], forward ? moved : inverse(moved));
      if (!collect || c != heaviest) {
        continue;
      }
      // Forward: low < start <= high, or low <= start at a source's first
      // advance. Backward: the same run from low to high, the event at
      // high (where the stretch starts) left out unless it is the
      // stretch's, handed out last to first.
      const EventRun run = events_between(view, low, high, forward ? s.include : true);
      std::uint32_t first = run.first;
      std::uint32_t last = run.first + run.count;
      if (!forward && !s.include) {
        while (last > first && static_cast<float>(view.event(last - 1U).start) >= high) {
          --last;
        }
      }
      for (std::uint32_t i = 0; i < last - first; ++i) {
        const std::uint32_t at = forward ? first + i : last - 1U - i;
        const ClipEventRecord record = view.event(at);
        const float frame = static_cast<float>(record.start);
        const float moved_by = s.before + (std::abs(frame - from) / scale);
        events.push_back(PublishedEvent{static_cast<ClipEventKind>(record.kind), record.start,
                                        record.end, record.word_count, record.words});
        event_at.push_back(total > 0.0F ? std::min(moved_by / total, 1.0F) : 0.0F);
      }
    }
  };
  move_time(live.time, delta, span, live.looping, !live.started, live.ended, live.finished_now,
            visit);
  live.started = true;
  live.root = roots[0];
  if (live.clips.count == 2U) {
    blend_one(live.root, roots[1], live.clips.weights[1]);
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimNode_StateMachine.cpp:56-76, 603-612, 994-1052
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:76-79, 2619-2637
// Layers.hpp, contract 2: each source leaving on its own moves its weight
// toward 0 on its own clock and plays on at its own rate; at 0 it leaves.
void Player::State::advance_leaving(LayerState& layer, float step) {
  std::size_t kept = 0;
  for (Live& live : layer.leaving) {
    live.finished_now = false;
    live.leave_elapsed += step;
    const float t = live.leave_elapsed / live.leave_seconds;
    if (t >= 1.0F) {
      raise_ended(live);
      continue;
    }
    live.weight = live.leave_from * (1.0F - t);
    live.effective = live.weight;
    move_source(live, step, live.weight > kWeightThreshold);
    layer.leaving[kept++] = live;
  }
  layer.leaving.resize(kept);
}

void Player::State::advance_layer(std::uint32_t index, LayerState& layer, float step) {
  advance_leaving(layer, step);
  for (Live& live : layer.sources) {
    live.finished_now = false;
  }
  // Fades within the layer: when the newest ends, every older source
  // leaves.
  for (std::size_t i = 1; i < layer.sources.size(); ++i) {
    Live& live = layer.sources[i];
    live.fade_elapsed += step;
    live.weight = live.fade_seconds > 0.0F
                      ? fade_weight(live.curve, live.fade_elapsed / live.fade_seconds)
                      : 1.0F;
  }
  if (layer.sources.size() > 1U && layer.sources.back().weight >= 1.0F) {
    for (auto older = layer.sources.begin(); older != layer.sources.end() - 1; ++older) {
      raise_ended(*older);
    }
    layer.sources.erase(layer.sources.begin(), layer.sources.end() - 1);
  }
  if (!layer.sources.empty()) {
    layer.sources.front().weight = 1.0F;
  }
  // The layer's weight. Contract 3c: a stop moves it to 0, and at 0 the
  // layer holds no source from this advance, whichever stop it is (a stop
  // request, a play's stop of 3d or 3e, or its current source's own
  // blend-out stop) and whatever the source's clock says, so a source
  // slowed or held by a rate request after its blend-out stop began leaves
  // with the rest. The sources are moved first, so a current source that
  // reaches its end in this advance is recorded as finished (layers.hpp,
  // contract 5).
  bool at_zero = false;
  if (index != 0U && !layer.sources.empty()) {
    WeightFade& fade = layer.fade;
    fade.elapsed += step;
    const float t = fade.seconds > 0.0F ? fade.elapsed / fade.seconds : 1.0F;
    layer.weight = fade.from + ((fade.to - fade.from) * fade_weight(fade.curve, t));
    if (fade.to == 0.0F && t >= 1.0F) {
      layer.weight = 0.0F;
      at_zero = true;
      // Contract 3f: at weight 0 its sources have left it, and each raises
      // its Ended once.
      for (Live& live : layer.sources) {
        raise_ended(live);
      }
    }
  }
  if (layer.sources.empty()) {
    layer.root = identity_transform();
    return;
  }
  set_effective(layer.sources);
  const bool collect = index == 0U || layer.weight > kWeightThreshold;
  for (Live& live : layer.sources) {
    move_source(live, step, collect);
  }
  // At weight 0 the layer empties; layers.hpp, contract 5: a current source
  // that finished in this advance is this advance's report.
  if (at_zero) {
    const Live& current = layer.sources.back();
    if (current.finished_now) {
      record_finish(index, current);
    }
    layer.sources.clear();
    layer.blending_out = false;
    layer.root = identity_transform();
    return;
  }
  // Within a layer the root differences blend along the fades.
  layer.root = layer.sources.front().root;
  for (std::size_t i = 1; i < layer.sources.size(); ++i) {
    blend_one(layer.root, layer.sources[i].root, layer.sources[i].weight);
  }
}

void Player::advance(float step) {
  State& state = *state_;
  for (std::size_t l = 0; l < state.layers.size(); ++l) {
    copy_layer(state.layers[l], state.requested[l]);
  }
  state.pose_changed = false;
  state.events.clear();
  state.event_at.clear();
  // Contract 3f: the requests' events first, each kind in the order they
  // were made.
  state.play_events.assign(state.pending_out.begin(), state.pending_out.end());
  state.ended_events.assign(state.pending_ended.begin(), state.pending_ended.end());
  state.in_events.clear();
  state.pending_out.clear();
  state.pending_ended.clear();
  std::fill(state.recorded.begin(), state.recorded.end(), std::uint8_t{0});
  for (std::uint32_t l = 0; l < state.layers.size(); ++l) {
    LayerState& layer = state.layers[l];
    state.advance_layer(l, layer, step);
    // Contract 3f: BlendedIn once the play's fade in the layer and the
    // layer's move to 1 have both ended, unless it is blending out.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:2038-2058
    if (layer.sources.empty()) {
      continue;
    }
    Live& current = layer.sources.back();
    const WeightFade& fade = layer.fade;
    const bool layer_in =
        l == 0U || (fade.to == 1.0F && (fade.seconds <= 0.0F || fade.elapsed >= fade.seconds));
    if (!current.raised_in && !current.raised_out && current.weight >= 1.0F && layer_in) {
      current.raised_in = true;
      state.in_events.push_back({current.play, PlayEventKind::BlendedIn, false});
    }
  }
  // Events in time order: by where in the step each falls, the order of
  // collection kept among equals (an insertion sort, which allocates
  // nothing).
  for (std::size_t i = 1; i < state.events.size(); ++i) {
    std::size_t j = i;
    while (j > 0 && state.event_at[j - 1] > state.event_at[j]) {
      std::swap(state.event_at[j - 1], state.event_at[j]);
      std::swap(state.events[j - 1], state.events[j]);
      --j;
    }
  }
  // Contract 4: root motion is the base layer's, unless an override layer's
  // mask gives the root bone weight: then the topmost such layer's that
  // holds a source and is not stopping. It is chosen before this advance's
  // own blend-out stops begin. A stop request (3c) or a play's stop (3d,
  // 3e) is made before the advance that takes it, so its layer gives none
  // from that advance; a layer whose own blend-out stop begins in this
  // advance still gives this advance's root motion and none from the next.
  // A play taken on it again (3b) clears its stop.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:756-768, 2293-2309
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1574-1599, 2619
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:3696-3726, 2299
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:2561, 2633-2636, 2651-2662
  // Omitted: root motion from every playing montage blended by slot weight
  // (AnimMontage.cpp:2655-2668; AnimInstance.cpp:904-925); a character's
  // root motion is one layer's (animation.md, invariant 13).
  state.root_motion = state.layers[0].root;
  for (std::size_t l = state.layers.size(); l-- > 1;) {
    const LayerState& layer = state.layers[l];
    if (state.root_weighted(static_cast<std::uint32_t>(l)) && !layer.sources.empty() &&
        !layer.blending_out) {
      state.root_motion = layer.root;
      break;
    }
  }
  // Layers.hpp, contract 2: a layer above the base whose current source
  // does not loop is stopped, once, in the advance in which its time left
  // comes to its blend-out time or under, unless it holds: over the time
  // left, so its weight reaches 0 about as the source ends, when the layer
  // empties (advance_layer; contract 3c). With no time left it is stopped
  // at the end: its weight is 0 and it holds no source from this advance,
  // whose report is the record of the source as it finished (layers.hpp,
  // contract 5). Root motion was chosen above, so this advance still gives
  // the layer's (contract 4).
  for (std::uint32_t l = 1; l < state.layers.size(); ++l) {
    LayerState& layer = state.layers[l];
    if (layer.sources.empty() || layer.blending_out) {
      continue;
    }
    const Live& current = layer.sources.back();
    if (current.looping || current.hold ||
        state.seconds_left(current) > current.blend_out_seconds) {
      continue;
    }
    const float left = state.seconds_left(current);
    layer.blending_out = true;
    layer.fade = WeightFade{layer.weight, 0.0F, left, 0.0F, current.curve};
    // Contract 3f: its own blend-out begins, not interrupted.
    Live& own = layer.sources.back();
    if (!own.raised_out) {
      own.raised_out = true;
      state.play_events.push_back({own.play, PlayEventKind::BlendingOut, own.interrupted});
    }
    if (left <= 0.0F) {
      layer.weight = 0.0F;
      layer.fade.from = 0.0F;
      for (Live& live : layer.sources) {
        state.raise_ended(live);
      }
      // Layers.hpp, contract 2: this stop is made only with the source at
      // its end, so its record is the finishing one whether or not the
      // source's time moved in this advance (a step of 0, a rate of 0).
      state.record_finish(l, own);
      layer.sources.clear();
      layer.blending_out = false;
      layer.root = identity_transform();
    }
  }
  // Layers.hpp, contract 5: every layer's report for this advance.
  for (std::uint32_t l = 0; l < state.layers.size(); ++l) {
    if (state.recorded[l] == 0U) {
      state.reports[l] = state.report_of(l);
    }
  }
  // Contract 3f: every BlendingOut, then every Ended, then BlendedIn.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2581
  state.play_events.insert(state.play_events.end(), state.ended_events.begin(),
                           state.ended_events.end());
  state.play_events.insert(state.play_events.end(), state.in_events.begin(), state.in_events.end());
  for (std::size_t l = 0; l < state.layers.size(); ++l) {
    copy_layer(state.requested[l], state.layers[l]);
  }
  // Contract 4: the aims' weights.
  for (std::uint32_t a = 0; a < state.aims.size(); ++a) {
    State::AimState& aim = state.aims[a];
    aim.weight =
        advance_aim_weight(aim.weight, aim.has_point, step, state.rig.aim(a).blend_seconds);
  }
  dispatch_face_events();
}

// Contract 9. set_face_sources checked every slot's layer and source, so
// the requests made here are accepted.
// Source: recovered face controller,
// research/recovered-b8ec8c2/src/game/actors/animation/facial_animation.cpp:56-101
void Player::dispatch_face_events() {
  State& state = *state_;
  constexpr std::uint32_t kExpressionScale = 10000000U;
  constexpr std::uint32_t kDurationScale = 10000U;
  // The events are copied: a request below may grow the event storage.
  std::vector<std::uint32_t> values;
  for (const PublishedEvent& event : state.events) {
    if (event.kind == ClipEventKind::Fac && event.word_count != 0U) {
      values.push_back(event.words[0]);
    }
  }
  for (const std::uint32_t value : values) {
    const std::uint32_t expression = (value / kExpressionScale) - 1U;
    const std::uint32_t weight = (value % kExpressionScale) / kDurationScale;
    const std::uint32_t duration = value % kDurationScale;
    if (expression >= state.face_sources.size() || duration == 0U) {
      continue;
    }
    const std::optional<SourceId> slot_source = state.face_sources[expression];
    if (!slot_source) {
      continue;
    }
    const SourceId source = slot_source.value_or(SourceId{});
    const std::uint32_t layer = state.rig.face_slot(expression).layer;
    const float frames = static_cast<float>(duration);
    // The retirement's d frames are the retiring expression's: d over its
    // own clip's rate. A layer with no clip to retire takes the slot clip's.
    float retiring_rate = state.entry(source.index).clip->header().rate;
    if (const LayerState& current = state.requested[layer]; !current.sources.empty()) {
      const SourceEntry& retiring = state.entry(current.sources.back().source);
      if (retiring.kind == SourceKind::Clip) {
        retiring_rate = retiring.clip->header().rate;
      }
    }
    const float seconds = frames / retiring_rate;
    // The retiring expression plays on at rate 1; on an empty layer there is
    // none, and the request is refused and changes nothing.
    static_cast<void>(request(RateRequest{layer, 1.0F}));
    if (weight == 0U) {
      static_cast<void>(request(StopRequest{layer, seconds, FadeCurve::Linear}));
      continue;
    }
    PlayRequest play{};
    play.layer = layer;
    play.source = source;
    play.start = Start{StartKind::Time, 0.0F};
    play.looping = false;
    play.blend_seconds = 0.0F;
    play.curve = FadeCurve::Linear;
    play.rate = 1.0F / frames;
    play.hold = true;
    play.outgoing_blend_seconds = seconds;
    static_cast<void>(request(play));
  }
}

PlayerError Player::set_face_sources(std::span<const std::optional<SourceId>> by_slot) {
  State& state = *state_;
  if (by_slot.size() != state.rig.face_slot_count()) {
    return PlayerError::FaceSourcesInvalid;
  }
  for (std::uint32_t s = 0; s < by_slot.size(); ++s) {
    const BoundFaceSlotRecord slot = state.rig.face_slot(s);
    const std::optional<SourceId> given = by_slot[s];
    if (!given) {
      continue;
    }
    const std::uint32_t index = given.value_or(SourceId{}).index;
    if (slot.layer == kNoFaceLayer || slot.layer >= state.layers.size() ||
        index >= state.sources.size() || state.sources[index].kind != SourceKind::Clip) {
      return PlayerError::FaceSourcesInvalid;
    }
  }
  state.face_sources.assign(by_slot.begin(), by_slot.end());
  return PlayerError::None;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void Player::State::sample_clip_source(std::uint32_t source, float time, bool additive,
                                       std::span<LocalTransform> out, std::span<float> values) {
  const SourceEntry& e = entry(source);
  const ClipAssetView& view = *e.clip;
  sample_clip(view, time,
              additive ? std::span<const LocalTransform>(identity)
                       : std::span<const LocalTransform>(skeleton->rest),
              out);
  // The root is held at the clip's first frame (animation.md, invariant
  // 13); its motion is the advance's root motion.
  if (e.root_track.has_value()) {
    out[root_bone] = sample_track(view, *e.root_track, 0.0F);
  }
  std::fill(values.begin(), values.end(), 0.0F);
  for (std::uint32_t w = 0; w < view.weight_track_count(); ++w) {
    values[e.track_names[w]] = sample_weight_track(view, view.weight_track(w), time);
  }
}

void Player::State::sample_source(const Live& live, bool additive, std::span<LocalTransform> out,
                                  std::span<float> values) {
  if (entry(live.source).kind == SourceKind::Clip) {
    sample_clip_source(live.source, live.time, additive, out, values);
    return;
  }
  // A set's clips, each at the set's normalized time times its own length,
  // blended by the lookup's weights.
  const std::uint32_t a = live.clips.clips[0];
  sample_clip_source(a, live.time * clip(a).header().end, additive, out, values);
  if (live.clips.count < 2U) {
    return;
  }
  const std::uint32_t b = live.clips.clips[1];
  sample_clip_source(b, live.time * clip(b).header().end, additive, clip_pose, clip_values);
  const std::array<std::span<const LocalTransform>, 2> poses{out, clip_pose};
  const std::array<float, 2> weights{live.clips.weights[0], live.clips.weights[1]};
  blend_poses(poses, weights, out);
  for (std::size_t n = 0; n < values.size(); ++n) {
    values[n] = (values[n] * weights[0]) + (clip_values[n] * weights[1]);
  }
}

// A layer's output and its weight tracks into layer_pose and layer_values:
// its sources folded oldest to newest, each over the output so far by its
// fade weight, a track a source lacks counting as 0 there.
void Player::State::evaluate_layer(const LayerState& layer, bool additive) {
  sample_source(layer.sources.front(), additive, layer_pose, layer_values);
  for (std::size_t i = 1; i < layer.sources.size(); ++i) {
    const Live& live = layer.sources[i];
    sample_source(live, additive, source_pose, source_values);
    const float w = live.weight;
    const std::array<std::span<const LocalTransform>, 2> poses{layer_pose, source_pose};
    const std::array<float, 2> weights{1.0F - w, w};
    blend_poses(poses, weights, layer_pose);
    for (std::size_t n = 0; n < layer_values.size(); ++n) {
      layer_values[n] = (layer_values[n] * (1.0F - w)) + (source_values[n] * w);
    }
  }
}

// The names a live source carries, appended in first-carried order.
void Player::State::note_carried(const Live& live) {
  for (std::uint32_t k = 0; k < live.clips.count; ++k) {
    for (const std::uint32_t name : entry(live.clips.clips[k]).track_names) {
      if (carried[name] == 0U) {
        carried[name] = 1U;
        carried_order.push_back(name);
      }
    }
  }
}

// The names a layer's live sources carry, appended in first-carried order.
void Player::State::note_carried(const LayerState& layer) {
  for (const Live& live : layer.sources) {
    note_carried(live);
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/SkeletalMeshComponent.cpp:2536, 3061-3097
// Omitted: the task dispatch and its completion fence
// (SkeletalMeshComponent.cpp:332-385, 3094, 4995-5041); one character is
// evaluated here, by its caller.
// Omitted: the pose option and the drawn note (SkinnedMeshComponent.cpp:
// 283-370, 6066-6117); nothing in the tree reports what was drawn.
void Player::evaluate(std::span<const float, kTransformFloats> character_to_world) {
  State& state = *state_;
  const Skeleton& skeleton = *state.skeleton;
  std::fill(state.stack_values.begin(), state.stack_values.end(), 0.0F);
  std::fill(state.carried.begin(), state.carried.end(), std::uint8_t{0});
  state.carried_order.clear();
  // Contract 5c: the base layer, or the rest pose and no track.
  const LayerState& base = state.layers[0];
  if (base.sources.empty()) {
    std::copy(skeleton.rest.begin(), skeleton.rest.end(), state.pose.begin());
  } else {
    state.evaluate_layer(base, false);
    std::copy(state.layer_pose.begin(), state.layer_pose.end(), state.pose.begin());
    std::copy(state.layer_values.begin(), state.layer_values.end(), state.stack_values.begin());
    state.note_carried(base);
  }
  for (std::uint32_t l = 1; l < state.layers.size(); ++l) {
    const LayerState& layer = state.layers[l];
    // Layers.hpp, contract 2: a source leaving on its own is added at its own
    // weight, whatever the layer's.
    for (const Live& live : layer.leaving) {
      state.sample_source(live, true, state.source_pose, state.source_values);
      apply_additive(state.source_pose, live.weight, state.pose);
      for (std::size_t n = 0; n < state.stack_values.size(); ++n) {
        state.stack_values[n] += state.source_values[n] * live.weight;
      }
      state.note_carried(live);
    }
    if (layer.sources.empty() || layer.weight <= kWeightThreshold) {
      continue;
    }
    const float w = layer.weight;
    const auto kind = static_cast<LayerKind>(state.rig.layer(l).kind);
    if (kind == LayerKind::Additive) {
      state.evaluate_layer(layer, true);
      apply_additive(state.layer_pose, w, state.pose);
      for (std::size_t n = 0; n < state.stack_values.size(); ++n) {
        state.stack_values[n] += state.layer_values[n] * w;
      }
    } else {
      state.evaluate_layer(layer, false);
      apply_override(state.layer_pose, state.masks[l], w, state.pose);
      for (std::size_t n = 0; n < state.stack_values.size(); ++n) {
        state.stack_values[n] = (state.stack_values[n] * (1.0F - w)) + (state.layer_values[n] * w);
      }
    }
    state.note_carried(layer);
  }
  state.track_names.clear();
  state.track_values.clear();
  for (const std::uint32_t name : state.carried_order) {
    state.track_names.push_back(state.names[name]);
    state.track_values.push_back(state.stack_values[name]);
  }
  // Contract 5d: the aims.
  // Contract 5's precondition: the character's transform is rigid, so it
  // has an inverse.
  math::Rows to_model{};
  [[maybe_unused]] const bool invertible = math::invert(character_to_world, to_model);
  assert(invertible);
  for (std::uint32_t a = 0; a < state.aims.size(); ++a) {
    const State::AimState& aim = state.aims[a];
    if (aim.weight <= kWeightThreshold) {
      continue;
    }
    math::Vec3 point = aim.point.point;
    if (aim.point.space == AimSpace::World) {
      point = math::transform_point(to_model, point);
    }
    apply_aim(skeleton, state.rig, a, point, aim.weight, state.pose);
  }
  // Contract 5e.
  local_to_model(skeleton, state.pose, state.model);
  skinning_transforms(skeleton, state.model, state.skinning);
  state.pose_changed = true;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/SkinnedMeshComponent.cpp:1496-1580, 4883-4900
Publication Player::publication() const noexcept {
  const State& state = *state_;
  Publication out{};
  out.skinning = state.skinning;
  out.pose_changed = state.pose_changed;
  out.track_names = state.track_names;
  out.track_values = state.track_values;
  out.model = state.model;
  out.events = state.events;
  return out;
}

void Player::State::record_finish(std::uint32_t layer, const Live& current) noexcept {
  LayerReport report{};
  report.play = current.play;
  report.phase = phase_of(current);
  report.seconds_left = seconds_left(current);
  report.finished = true;
  reports[layer] = report;
  recorded[layer] = 1U;
}

LayerReport Player::State::report_of(std::uint32_t layer) const noexcept {
  const LayerState& l = layers[layer];
  LayerReport report{};
  if (l.sources.empty()) {
    return report;
  }
  report.weight = layer == 0U ? 1.0F : l.weight;
  const Live& current = l.sources.back();
  report.source_count = static_cast<std::uint32_t>(l.sources.size());
  report.play = current.play;
  report.phase = phase_of(current);
  report.seconds_left = seconds_left(current);
  report.finished = current.finished_now;
  return report;
}

// Contract 10: the named bones' model transforms, their descendants'
// recomposed from the evaluated local pose, parents first, then the
// palette again.
void Player::apply_secondary(std::span<const std::uint32_t> bones, std::span<const float> model) {
  State& state = *state_;
  const Skeleton& skeleton = *state.skeleton;
  std::fill(state.moved.begin(), state.moved.end(), std::uint8_t{0});
  for (std::size_t k = 0; k < bones.size(); ++k) {
    std::copy_n(model.begin() + static_cast<std::ptrdiff_t>(k * kTransformFloats), kTransformFloats,
                state.model.begin() +
                    (static_cast<std::ptrdiff_t>(bones[k]) * std::ptrdiff_t{kTransformFloats}));
    state.moved[bones[k]] = 2U;
  }
  for (std::size_t b = 0; b < skeleton.parents.size(); ++b) {
    const std::int32_t parent = skeleton.parents[b];
    if (state.moved[b] == 2U || parent == kNoParent ||
        state.moved[static_cast<std::size_t>(parent)] == 0U) {
      continue;
    }
    const LocalTransform& local = state.pose[b];
    const math::Rows rows = math::compose(
        std::span<const float, kTransformFloats>(
            state.model.data() + (static_cast<std::size_t>(parent) * kTransformFloats),
            kTransformFloats),
        math::rows_of(local.rotation, local.translation, local.scale));
    std::copy(rows.begin(), rows.end(),
              state.model.begin() + static_cast<std::ptrdiff_t>(b * kTransformFloats));
    state.moved[b] = 1U;
  }
  skinning_transforms(skeleton, state.model, state.skinning);
  state.pose_changed = true;
}

LayerReport Player::layer_report(std::uint32_t layer) const noexcept {
  return state_->reports[layer];
}

std::uint32_t Player::live_source_count(std::uint32_t layer) const noexcept {
  const LayerState& l = state_->layers[layer];
  return static_cast<std::uint32_t>(l.sources.size() + l.leaving.size());
}

// Layers.hpp, contract 8: the layer's sources, then those leaving on their
// own; a source's share within the layer as set_effective made it.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
LiveSource Player::live_source(std::uint32_t layer, std::uint32_t k) const noexcept {
  const State& state = *state_;
  const LayerState& l = state.layers[layer];
  const bool leaving = k >= l.sources.size();
  const Live& live = leaving ? l.leaving[k - l.sources.size()] : l.sources[k];
  LiveSource out{};
  out.source = SourceId{live.source};
  out.play = live.play;
  out.seconds = state.phase_of(live) * state.seconds_of(live);
  const float layer_weight = layer == 0U ? 1.0F : l.weight;
  out.weight = leaving ? live.weight : live.effective * layer_weight;
  out.leaving = leaving;
  return out;
}

LocalTransform Player::root_motion() const noexcept { return state_->root_motion; }

std::span<const PlayEvent> Player::play_events() const noexcept { return state_->play_events; }

float Player::aim_weight(std::uint32_t aim) const noexcept { return state_->aims[aim].weight; }

} // namespace bw::animation
