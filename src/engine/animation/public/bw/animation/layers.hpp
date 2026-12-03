#ifndef BW_ANIMATION_LAYERS_HPP
#define BW_ANIMATION_LAYERS_HPP

#include <array>
#include <cstdint>
#include <optional>

// Responsibility: what an animation controller or an ability says to
// animation and what it hears back (docs/architecture/animation.md, the
// Request, Start and Group terms, invariants 2, 3, 6, 8, 9 and 21, "The
// controller boundary"): the requests, the start of a requested source,
// the fade curve, the named failures of a request, the id of an accepted
// play, and a layer's report. Both callers make the same requests: nothing
// here or in the player knows which caller made one. The player that
// takes them is player.hpp's; this header holds no state.
//
// Times are seconds. A source's length is its clip's end over its rate,
// or, for a weighted set, the set's length (weighted_set.hpp); its phase
// is its time over its length.
//
// Contract.
//   1. fade_weight(curve, t), t from 0 to 1 and clamped to it: Linear is
//      t; Smoothstep is t * t * (3 - 2 * t). A request's curve is
//      Smoothstep unless it names Linear.
//      Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Public/AlphaBlend.h:12-33
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/AlphaBlend.cpp:239-270
//      Omitted: the thirteen other curves of that enumeration; the game's
//      fades are linear and no caller names another.
//   2. A PlayRequest plays `source` on `layer` from `start`:
//        Time        at start.value seconds;
//        Phase       at start.value, from 0 to 1, of the source's length;
//        LayerPhase  at the phase of the layer's current source, which
//                    keeps two sources of different lengths in step
//                    across a fade.
//      On a layer that is in a group of the rig (bound_rig.hpp), it also
//      stops the group's other layers (player.hpp, contract 3d).
//      `looping` is the request's: a looping source's time wraps; one
//      that does not loop reports finished at its end. `rate` scales the
//      tick's step for this source; under a rate below 0 the source plays
//      backward, a looping one wrapping from 0 to its end and one that
//      does not loop stopping at 0 and reporting finished there.
//      blend_out_seconds and hold are read on
//      a layer above the base, for a source that does not loop: in the
//      advance in which its time left comes to blend_out_seconds or
//      under, the layer is stopped over the time left, on the request's
//      curve, so its weight reaches 0 about as the source ends: the fade
//      and the source's time are separate sums and may meet an advance
//      apart (contract 5); with a blend_out_seconds of 0 it is stopped at
//      the end, and that advance still reports it finished (contract 5). With hold set it is not
//      stopped and stays on its last key.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:76-79, 2619-2637 (a one-shot
//      blends out when its time left reaches its blend-out time).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:601-605, 797-806 (a source
//      joining takes the position ratio of what plays).
//      Omitted: sync groups with a leader chosen by weight and marker
//      matching (BlendSpace.cpp:573-729); a start names the layer's current
//      source and no clip of the game carries a marker.
//      outgoing_blend_seconds, when set, is read on an Additive layer: the
//      sources the play replaces there are not faded under it. Each leaves
//      on its own: it plays on at its own rate (a rate request made before
//      the play sets the current one's), its weight moves linearly from its
//      share of the layer's output at the request (its share within the
//      layer times the layer's weight) to 0 over outgoing_blend_seconds,
//      and its pose and tracks are added to the stack at that weight,
//      whatever the layer's own weight; at 0 it leaves (its Ended,
//      player.hpp, contract 3f). A source already leaving keeps its fade.
//      The play itself enters by blend_seconds as any other.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1513-1520, 1570-1599 (a
//      montage's rate is set apart from its blend in; a stopping instance blends out on its own
//      settings).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstanceProxy.cpp:1828-1853, 1874-1880
//      (each additive slot pose, and its curves, is accumulated at its own weight).
//   3. A RateRequest sets the rate of the layer's current source, which
//      plays on from where it is. A CoordinateRequest sets the coordinate
//      of the layer's current source, which must be a weighted set; the
//      change takes effect in the same update; a set that has had no
//      coordinate request is at coordinate 0, brought into its axis's
//      range. A StopRequest moves a
//      layer above the base to weight zero over blend_seconds on its
//      curve; at zero the layer holds no source. On a layer that is
//      already stopping it does nothing (player.hpp, contract 3c).
//   4. Each request is refused whole, by one name, and changes nothing
//      (animation.md, invariant 21); nothing plays the rest pose in a
//      refused source's place:
//        LayerUnknown        the character has no such layer;
//        SourceUnknown       the id names no source the player holds;
//        NoBoneTrack         the source's clip has no bone track and the
//                            layer is not Additive;
//        StartPastEnd        a Time start below 0 or past the source's
//                            length, or a Phase start outside 0 to 1;
//        StartNeedsSource    a LayerPhase start on a layer that holds no
//                            source;
//        StopOfBase          a StopRequest of layer 0;
//        RateNeedsSource     a RateRequest on a layer that holds no
//                            source;
//        CoordinateNeedsSet  a CoordinateRequest on a layer whose current
//                            source is not a weighted set;
//        ControlUnknown      an aim or chain request names one the
//                            character's rig does not have;
//        ValueInvalid        a time, rate, blend time, coordinate, point
//                            or direction that is not finite, a blend time
//                            below 0, an outgoing blend time on a layer
//                            that is not Additive, or a gust whose strength
//                            or duration is not above 0 or whose direction
//                            is zero.
//      With several broken, which is named is not promised.
//   5. A LayerReport is what a layer states after an advance: its weight;
//      how many sources it holds; and of its current source, the newest,
//      the play that put it there (contract 6), its phase, the seconds it
//      has left at its rate (for a looping source, to the end of its
//      present cycle), and whether it finished in this advance. In the
//      advance in which a source finishes and its layer's weight reaches
//      0, whatever stopped the layer (contract 2: stopped at its end under
//      a blend_out_seconds of 0, or a blend-out reaching weight 0 as the
//      source ends), the layer holds no source from that advance (requests
//      made after it meet an empty layer), and that advance's report is
//      the record of the source as it finished: its play, phase and
//      seconds left, finished set, a weight of 0 and a source count of 0.
//      The next advance's reports zeros and no play. A layer whose
//      weight reaches 0 before its source's end, and a layer that holds
//      none, report zeros and no play: such a play never reports
//      finished. finished is a statement about the source's clock, so a
//      caller takes a play's end from its Ended event (player.hpp,
//      contract 3f), which every play raises once.
//   6. Each play a player accepts gets a PlayId: the n-th play request a
//      player accepts is id n, counting from 1, so the same requests in the
//      same order give the same ids. A refused play gets none. An id names
//      that one play for the player's life: the layer's report says
//      whether its source is still current (contract 5), and the player's
//      play events (player.hpp, contract 3f) when it blended in, began to
//      blend out and ended, and whether it was interrupted. A caller that
//      holds a play's id and wants it stopped checks that the layer's
//      report names that id before it requests the stop; a stop names a
//      layer, not a play. The id is this engine's handle for what the
//      reference does by binding delegates to the played instance after
//      the play call.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Classes/Animation/AnimMontage.h:182-197, 353-355 (blended in,
//      blending out and ended, each a delegate of the played instance).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:3192-3260 (the delegates
//      are bound to the played instance after the play call).
//      The reference's instance id comes from one counter for the whole
//      process (AnimMontage.cpp:1684-1687); here each player counts its
//      own, so its ids follow from its requests alone.
//   7. A PlayEvent is one event of a play (player.hpp, contract 3f): the
//      play, its kind, and for BlendingOut and Ended whether the play was
//      interrupted; a BlendedIn event's `interrupted` is false.
//   8. A LiveSource is one source a layer holds after an advance (player.hpp,
//      contract 7), oldest first, the sources leaving on their own
//      (contract 2) after the rest: its source, its play, its time in
//      seconds, its weight in the stack (its share within the layer times
//      the layer's weight, or a leaving source's own weight) and whether it
//      is leaving.
//
// Core guidelines read: I.1 (a request carries every value it needs),
// E.27 (one named error per refusal, nothing changed on one), Enum.3,
// C.131 (requests are plain data).
namespace bw::animation {

enum class FadeCurve : std::uint8_t { Smoothstep, Linear };

[[nodiscard]] constexpr float fade_weight(FadeCurve curve, float t) noexcept {
  const float c = t < 0.0F ? 0.0F : (t > 1.0F ? 1.0F : t);
  return curve == FadeCurve::Linear ? c : c * c * (3.0F - 2.0F * c);
}

enum class StartKind : std::uint8_t { Time, Phase, LayerPhase };

struct Start {
  StartKind kind{StartKind::Time};
  float value{};
};

// A source a player holds: a clip or a weighted set (player.hpp).
struct SourceId {
  std::uint32_t index{0xFFFFFFFFU};
  [[nodiscard]] constexpr bool valid() const noexcept { return index != 0xFFFFFFFFU; }
  [[nodiscard]] friend constexpr bool operator==(SourceId, SourceId) noexcept = default;
};

struct PlayRequest {
  std::uint32_t layer{};
  SourceId source{};
  Start start{};
  bool looping{};
  float blend_seconds{};
  FadeCurve curve{FadeCurve::Smoothstep};
  float rate{1.0F};
  float blend_out_seconds{};
  bool hold{};
  std::optional<float> outgoing_blend_seconds{};
};

struct RateRequest {
  std::uint32_t layer{};
  float rate{1.0F};
};

struct CoordinateRequest {
  std::uint32_t layer{};
  float coordinate{};
};

struct StopRequest {
  std::uint32_t layer{};
  float blend_seconds{};
  FadeCurve curve{FadeCurve::Smoothstep};
};

enum class RequestError : std::uint8_t {
  None,
  LayerUnknown,
  SourceUnknown,
  NoBoneTrack,
  StartPastEnd,
  StartNeedsSource,
  StopOfBase,
  RateNeedsSource,
  CoordinateNeedsSet,
  ControlUnknown,
  ValueInvalid,
};

// An accepted play (contract 6); 0 is none.
struct PlayId {
  std::uint64_t value{};
  [[nodiscard]] constexpr bool valid() const noexcept { return value != 0U; }
  [[nodiscard]] friend constexpr bool operator==(PlayId, PlayId) noexcept = default;
};

// What a play request returns: its error, and its id when it is accepted.
struct PlayResult {
  RequestError error{RequestError::None};
  PlayId id{};
  [[nodiscard]] bool ok() const noexcept { return error == RequestError::None; }
};

enum class PlayEventKind : std::uint8_t { BlendedIn, BlendingOut, Ended };

struct PlayEvent {
  PlayId play{};
  PlayEventKind kind{PlayEventKind::BlendedIn};
  bool interrupted{};
};

struct LiveSource {
  SourceId source{};
  PlayId play{};
  float seconds{};
  float weight{};
  bool leaving{};
};

struct LayerReport {
  float weight{};
  std::uint32_t source_count{};
  // The play of the current source; none when the layer holds none.
  PlayId play{};
  float phase{};
  float seconds_left{};
  bool finished{};
};

} // namespace bw::animation

#endif
