#ifndef BW_ANIMATION_PLAYER_HPP
#define BW_ANIMATION_PLAYER_HPP

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/controls.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

// Responsibility: one character's animation (docs/architecture/
// animation.md, invariants 1 to 3, 6 to 21 and "An update"): the sources
// it can play, its layers, their groups and their fades, its aims, the
// three phases of an update, the root motion advance takes
// and what is published at the fence. A player is a mechanism: it plays
// what requests name and holds no rule about which source follows which;
// an animation controller's requests and an ability's are the same calls,
// and the player does not know which caller made one. It reads no clock:
// time enters through advance's step alone, so the same requests, points,
// transforms and steps in the same order give the same play ids,
// root motion and publication, float for float.
//
// Contract.
//   1. create_player(skeleton, rig, out) makes a player for a character of
//      that skeleton with the layer stack, groups and aims of a rig bound
//      to it (bound_rig.hpp, bind_rig). The rig was bound to another
//      skeleton when its bone_count differs (RigSkeletonMismatch); an aim whose listed bones are
//      not ancestors of its end bone, each an ancestor of the next, is AimNotAChain, index the aim.
//      The skeleton, the rig and every clip and set added are observed and outlive the player. A
//      new player's layers hold no source and its aims have no point and weight 0.
//   2. Sources. add_clip(clip, id) gives a clip an id. A clip with bone
//      tracks is played by bone position, so it is a clip of this
//      skeleton only when its bone count and the bone names hash it
//      states are the skeleton's (ClipSkeletonMismatch otherwise): any
//      model whose skeleton has the same bones in the same order plays
//      it, whatever its proportions, and a bone the clip has no track for
//      keeps that model's own rest transform.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Classes/Animation/AnimationAsset.h:991-997 (an animation
//      points at a skeleton, not a mesh).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/Skeleton.cpp:648-721, 776-791 (a mesh is
//      compatible by its bones' names and parents).
//      Omitted: the name linkup that plays an animation on a skeleton
//      whose bones differ or are ordered differently (Skeleton.h:44-66,
//      639), and the per-bone translation retargeting modes
//      (Skeleton.h:69-127); the game plays one character's clips on
//      models that share her skeleton bone for bone. add_set(set, clips, id) gives a weighted set
//      one: `clips` names a clip source for each sample of the set, in
//      sample order (SetClipsInvalid when the count differs or an id is
//      not a clip source this player holds with a bone track). Samples
//      given one clip source are the "samples naming one clip" the lookup
//      merges.
//   3. Requests (layers.hpp) are checked when made and refused by name
//      with nothing changed; an accepted one takes effect in the next
//      advance. On a layer:
//      a. A play on a layer that holds no source is taken whole. On a
//         layer above the base the layer's weight alone fades it in:
//         from where it is to 1 over the request's blend time on its
//         curve.
//      b. A play on a layer that holds a source starts a fade from the
//         layer's blended output so far to the new source over the blend
//         time on the curve; fades already running run on beneath it, and
//         every older source leaves when the newest fade ends. When the
//         requested source still has weight in the layer, the blend time
//         is shortened by that weight: multiplied by one minus it. On a
//         layer above the base the layer's weight also moves to 1 as in
//         a. A blend time of 0 leaves the new source alone at once.
//      c. A stop moves the layer's weight to 0; at 0 the layer holds no
//         source. A stop request on a layer that is already stopping does
//         nothing: the stop under way keeps its time. The base layer's
//         weight is 1 always.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2870-2884, 4451-4455,
//      3701-3710, 2946-2955, 2666-2689 (a stop of one montage, of a group
//      or of a slot reaches only a montage that is not already blending
//      out).
//      Omitted: the stop of every montage at once, which also shortens a
//      blend-out under way (AnimInstance.cpp:3650-3661); no caller stops
//      every layer of a character with one request.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimNode_StateMachine.cpp:56-76, 603-612,
//      994-1052 (a newer transition fades from the output so far; older ones end when it ends; the
//      time is shortened by the weight the requested state still has).
//      Omitted: the cubic that shortens the time under the cubic curve
//      (AnimNode_StateMachine.cpp:78-96); the shortening here is by one
//      minus the weight under either curve, as animation.md invariant 9
//      states it.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstanceProxy.cpp:1885-2100
//      Omitted: the state machine's rules, priorities and automatic
//      transitions; which source follows which is an animation controller's
//      and no controller is built here.
//      d. A play on a layer that is in a group of the rig also stops, as
//         c does, every other layer of that group that holds a source,
//         over the play's blend time as requested, not as b shortens it,
//         on its curve. A layer of the group that is already stopping
//         keeps the shorter of the time its stop has left and the new
//         one. A play's group is its layer's. The stops are part of the
//         play: they are made in the advance that takes it. Requests are
//         taken in the order they were made, so of two plays in one group
//         between two advances the later one stands and the earlier one's
//         layer is stopped.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:978-987, 989-1028
//      (a montage's group is its slot's, and its slots are in one group).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Classes/Animation/AnimInstance.h:827-830 (one montage is
//      primarily active per group; the others are blending out).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2765-2770, 3671-3694,
//      2835-2865 (a play stops every montage of its group with the new
//      montage's blend-in time, mode and profile).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1630-1647 (a montage already
//      fading out takes a new blend time only when it is shorter).
//      Omitted: a play that leaves the other montages of its group playing
//      (bStopAllMontages false, AnimInstance.h:626-634); one ability clip
//      plays per group (animation.md, invariant 3) and no caller asks for
//      two.
//      e. A play on a layer that is in a group and whose mask gives the
//         root bone weight also stops, as d does, every other layer in a
//         group whose mask gives the root bone weight and that holds a
//         source, whatever its group. Such a layer is one contract 4 can
//         take root motion from; from the advance that takes the play, a
//         layer it stopped gives none (4), so the new play's layer is the
//         one root motion comes from when it is the topmost such layer
//         holding a source that is not stopping.
//      Difference: the reference stops on the new montage's root-motion
//      enable flags (AnimInstance.cpp:2785); here a play has root motion
//      when its layer's mask gives the root bone weight, which is what
//      contract 4 takes root motion by.
//      Difference: the reference stops the one montage that holds the root
//      motion in whatever slot; here a layer in no group is not stopped. A
//      layer no group names carries the animation controller's continuous
//      motion (rig_asset.hpp, rule 9), which the reference keeps in its
//      graph, where no montage stop reaches it.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2784-2797, 2811-2815 (a play
//      with root motion stops the montage that holds the root motion,
//      whatever its group, and becomes the one that holds it).
//      f. Play events. Each accepted play (layers.hpp, contract 6), on a
//         layer in a group or not, raises at most one of each kind:
//           BlendedIn    in the advance in which its fade in the layer and
//                        the layer's move to weight 1 (a, b) have both
//                        ended, if its blend-out had not begun before
//                        that advance moved the weights (a play whose
//                        fades end in the advance in which its own
//                        blend-out stop begins raises BlendedIn, then
//                        BlendingOut); in the
//                        advance that takes it when both times are 0;
//           BlendingOut  in the advance that takes the play that replaces
//                        it on its layer (b), a stop of its layer (c) or
//                        the stop of d or e, or in the advance in which its
//                        own blend-out stop begins (layers.hpp, contract
//                        2); not raised again for a play already blending
//                        out;
//           Ended        in the advance in which it has left its layer:
//                        the layer's weight reached 0, or the fade that
//                        carried it out ended.
//         Both BlendingOut and Ended carry `interrupted`, which a play
//         takes when b, c, d or e stops it, and which never goes back to
//         false. So: stopped by a newer play on its layer or in its group,
//         or by e: BlendingOut true, Ended true. Stopped by a stop request:
//         true, true. Reached its end and blended out on its own: false,
//         false. Blending out on its own and then stopped by a newer play
//         (b, d or e): no second BlendingOut, Ended true. Blending out on
//         its own and then given a stop request: the request does nothing
//         (c), so Ended false. A source that finished and holds (on the
//         base layer, or under `hold`) has not blended out on its own, so
//         whatever stops it raises true, true. play_events() lists the
//         events the last advance raised, valid until the next advance:
//         every BlendingOut before every Ended, each kind in the order the
//         advance met them; where a BlendedIn falls among them is not
//         promised. A play taken and replaced in one advance raises its
//         BlendingOut in that advance, and its Ended by Ended's rule
//         above: in that same advance only when it has left its layer by
//         then, which is a blend time of 0.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1566-1571, 1574-1600, 1630
//      (interrupted is set only from false to true; blending out is raised
//      by a stop, once).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1743-1782, 2784-2790 (ended
//      is raised when the montage terminates, at weight zero with its blend complete).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:2038-2058 (blended in is
//      raised when the blend-in completes and the montage is not stopped
//      then).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:573-578 (weights update,
//      and blended in is raised, before the advance that begins a montage's own blend-out).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:2581 (queued blending-out
//      events are delivered before ended events).
//   4. advance(step) runs for every character every tick: each live
//      source's time moves by step times its rate, a looping source
//      wrapping and one that does not loop stopping at its end and
//      reporting finished once; a weighted set's normalized time moves
//      against its length for its present weights; fades and layer
//      weights move by step over their blend times; an aim's weight moves
//      (controls.hpp, contract 1); a layer above the base whose
//      non-looping current source's time left has reached its blend-out
//      time is stopped (layers.hpp, contract 2). It collects, in time
//      order, the events of every live source of every layer whose weight
//      is above kWeightThreshold between the source's time before and
//      after, split at a loop, a weighted set giving those of its
//      heaviest clip, and takes the root difference: for each layer the
//      root bone's motion of each live source over the same times,
//      blended by the sources' weights in the layer; the base layer's,
//      unless an override layer's mask gives the root bone weight, and
//      then the topmost such layer's that holds a source and is not
//      stopping: a layer gives none from the advance in which a stop
//      request (3c) or the stop of 3d or 3e begins to stop it, and none
//      from the advance after the one in which its own blend-out stop
//      (layers.hpp, contract 2) begins, which still gives that advance's;
//      it gives again once a play is taken on it (3b). The root bone is
//      the skeleton's one bone with no parent. step is finite and at least 0.
//      root_motion() is that difference, in the character's model space,
//      the mesh's own axes: the caller turns it to the world when it uses
//      it. It is made by this advance, valid from its end until the next
//      advance, identity before the first. Movement reads it when advance
//      returns and before evaluate, in the same tick (animation.md,
//      invariant 20); evaluate does not change it.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:756-768, 2293-2309 (the
//      update that advances what plays extracts the root motion).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:1574-1599, 2619 (every stop,
//      the montage's own blend-out included, tells the instance when it begins).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:3696-3726, 2299 (that clears
//      the montage root motion is taken from).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:2561, 2633-2636, 2651-2662
//      (whether a montage's root motion is taken is settled before its
//      advance; its own blend-out begins inside that advance and the
//      advance's root motion is still taken).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:12027-12066,
//      2955-2963 (movement runs that update and takes the root motion in its own tick; the root
//      motion is local and is turned to the world just before use).
//      Omitted: root motion from every playing montage blended by slot
//      weight (AnimMontage.cpp:2655-2668; AnimInstance.cpp:904-925); a
//      character's root motion here is one layer's, as animation.md
//      invariant 13 states.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:1562-1596
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:809-906
//      Omitted: the weight filter on collected events
//      (AnimNotifyQueue.cpp:53-78) beyond the threshold above; a clip's
//      events here carry no trigger weight of their own
//      (clip_asset.hpp, ClipEventRecord), so there is nothing to filter by.
//   5. evaluate(character_to_world) builds the pose from the advanced
//      state, in this order. Precondition: character_to_world is rigid (a
//      rotation and a translation), so it has an inverse:
//      a. each live source of each layer is sampled (sampling.hpp): a
//         clip at its time, a set's clips each at the set's normalized
//         time times its own length and blended by the lookup's weights;
//         the root bone of every sampled pose is replaced by its clip's
//         root track at the clip's first frame; a base or override
//         source's untracked bones take the skeleton's rest, an additive
//         source's take no delta;
//      b. within a layer the sources are blended along its fades
//         (blend_poses), their weight tracks by the same weights, a track
//         a source lacks counting as 0 there;
//      c. the stack is applied from the base up: the base layer's pose
//         and tracks, or the skeleton's rest pose and no track when it
//         holds no source; an additive layer by apply_additive at its
//         weight, its tracks added times its weight; an override layer by
//         apply_override with its mask at its weight, the tracks beneath
//         times one minus its weight plus its own times its weight,
//         whatever its mask. A layer whose weight is at or under
//         kWeightThreshold or that holds no source is skipped;
//      d. the aims, in the rig's order, each by apply_aim at its weight
//         with its point in model space, a world point brought in by the
//         inverse of character_to_world;
//      e. local_to_model and skinning_transforms.
//      Evaluation reads the advanced state and immutable skeleton, rig,
//      clip and set data and writes this player's own pose and control
//      state: two players may be evaluated at once on two threads.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/SkeletalMeshComponent.cpp:2536, 3061-3097
//      Omitted: the task dispatch and its completion fence
//      (SkeletalMeshComponent.cpp:332-385, 3094, 4995-5041). One character
//      is evaluated here, by its caller; evaluate shares nothing writable,
//      which is what a dispatch would need of it.
//      Omitted: the pose option and the drawn note (animation.md, invariant
//      18; SkinnedMeshComponent.cpp:283-370, 6066-6117). Nothing in the tree
//      reports what was drawn, so every character is evaluated every tick.
//   6. publication() is what the last evaluate and the advance before it
//      made, valid until the next advance: skinning transforms,
//      kTransformFloats floats a bone in skeleton order, with
//      pose_changed set (a player evaluated in a tick states its pose as
//      changed); the weight tracks, a name and a value for each track a
//      live source of a layer applied in 5c carries, names unique, in
//      first-carried order, and nothing else; the model-space bone
//      transforms; then the advance's events. A track named by two layers
//      is one entry. The root motion is not published here: advance makes
//      it and root_motion() gives it (4).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/SkinnedMeshComponent.cpp:1496-1580,
//      4883-4900
//   7. layer_report(layer) is layers.hpp's report of that layer after the
//      last advance, valid until the next advance, so a caller may read it
//      after the events published at the fence. Precondition: layer is
//      below the rig's layer count. live_source_count(layer) and
//      live_source(layer, k), k below the count, are the sources the layer
//      holds after the last advance (layers.hpp, contract 8), with the
//      same validity and precondition.
//   8. set_aim(aim, point) gives an aim a point, in world or model space,
//      or none; aim_weight(aim) is its weight.
//   9. Face events. set_face_sources(by_slot) gives each face slot of the
//      rig (bound_rig.hpp, rule 5) the clip source of its clip, none for a
//      slot with no clip or whose clip the model lacks; FaceSourcesInvalid
//      when the count is not the rig's, a slot with no clip is given one,
//      or a source is not a clip this player holds. Then each advance,
//      after its events are collected, reads every Fac event's first word
//      v: expression e = v / 10^7 - 1, weight (v mod 10^7) / 10^4 per
//      cent, duration d = v mod 10^4 frames. For slot e with a source and
//      d above 0, the expression on the slot's layer is retired first: it
//      keeps its curve position and its weight and plays on at rate 1 (a
//      RateRequest), and a fade of its own runs over the new command's d,
//      counted in the retiring expression's frames (d over its clip's rate
//      in seconds; the slot clip's rate when the layer holds no clip). Then
//      a weight of 0 stops the slot's layer over that time, linearly; any
//      other weight plays the slot's clip on its layer from its start at
//      the requested weight at once (blend 0, no fade in), holding its end,
//      its curve advancing at the clip's rate F over d (rate 1 / d), with
//      an outgoing blend time of that retirement time (layers.hpp, contract
//      2): the retired expression fades out on its own beside the new one,
//      and the published weight is the curve times that fade. An event
//      naming a slot with no source, an expression beyond the slots, or d
//      of 0 changes nothing. The requests take effect at the next advance.
//      Source: recovered face controller,
//      research/recovered-b8ec8c2/src/game/actors/animation/facial_animation.cpp:25-38, 56-101,
//      145-163 Omitted: a weight between 0 and 100 per cent; every FAC record of the game's clips
//      holds 0 or 100, and a play here is at full weight. Omitted: the bank's four controllers and
//      their newest-first order; a layer holds the current expression and those leaving on their
//      own, which is what the four controllers hold for the game's records.
//      Omitted: retiring a bank for an event whose slot has no clip, and
//      restarting the fade of an expression already retiring; the bound
//      rig names no layer for an empty slot, and no FAC record of the
//      game's clips retires an expression that is already retiring.
//      Omitted: d of 0, which the source plays at its end at once; no FAC
//      record of the game's PW clips holds it.
//  10. apply_secondary(bones, model) is the secondary motion's write into
//      the last evaluate's pose (bw/animation/secondary_motion.hpp): each
//      named bone takes the model-space transform given for it
//      (kTransformFloats floats a bone, in the order named); every bone
//      below one of them that is not named takes its local pose of that
//      evaluate under its parent's new model transform, parents first;
//      every other bone keeps its model transform. The skinning transforms
//      are then made again from the model transforms, and publication (6)
//      states the result, the one palette of the tick, with pose_changed
//      set. Preconditions: an evaluate since the last advance; each bone
//      below the skeleton's count and named once; model holds
//      kTransformFloats floats a named bone.
//
// Core guidelines read: I.1, E.27, C.21 (move only), R.3 (the skeleton,
// rig, clips and sets are observers), CP.3 (evaluate writes its own
// player only), F.20. Performance guidelines read: MEM.9 (a request may
// allocate, and a play grows the play events' storage; evaluate and
// publication do not, and advance does not but to
// grow the event list in a step that carries a looping source through
// more than two of its cycles), CACHE.1 (a
// player's pose and state are its own allocation, so two evaluated at
// once share no written line), CDSA.26.
namespace bw::animation {
enum class PlayerError : std::uint8_t {
  None,
  RigSkeletonMismatch,
  AimNotAChain,
  ClipSkeletonMismatch,
  SetClipsInvalid,
  FaceSourcesInvalid,
};

struct PlayerFailure {
  PlayerError error{PlayerError::None};
  // The aim concerned, or 0.
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == PlayerError::None; }
};

enum class AimSpace : std::uint8_t { World, Model };

struct AimPoint {
  std::array<float, 3> point{};
  AimSpace space{AimSpace::World};
};

struct PublishedEvent {
  ClipEventKind kind{};
  std::int32_t start{};
  std::int32_t end{-1};
  std::uint32_t word_count{};
  std::array<std::uint32_t, kClipEventWords> words{};
};

struct Publication {
  std::span<const float> skinning{};
  bool pose_changed{};
  std::span<const std::string_view> track_names{};
  std::span<const float> track_values{};
  std::span<const float> model{};
  std::span<const PublishedEvent> events{};
};

class Player {
public:
  Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;
  Player(Player&&) noexcept;
  Player& operator=(Player&&) noexcept;
  ~Player();

  [[nodiscard]] PlayerError add_clip(const ClipAssetView& clip, SourceId& id);
  [[nodiscard]] PlayerError add_set(const ClipSetAssetView& set, std::span<const SourceId> clips,
                                    SourceId& id);

  [[nodiscard]] PlayResult request(const PlayRequest& play);
  [[nodiscard]] RequestError request(const RateRequest& rate);
  [[nodiscard]] RequestError request(const CoordinateRequest& coordinate);
  [[nodiscard]] RequestError request(const StopRequest& stop);
  [[nodiscard]] RequestError set_aim(std::uint32_t aim, const std::optional<AimPoint>& point);
  [[nodiscard]] PlayerError set_face_sources(std::span<const std::optional<SourceId>> by_slot);

  void advance(float step);
  void evaluate(std::span<const float, kTransformFloats> character_to_world);

  // Contract 10.
  void apply_secondary(std::span<const std::uint32_t> bones, std::span<const float> model);
  // Contract 4: the root motion of the last advance.
  [[nodiscard]] LocalTransform root_motion() const noexcept;
  [[nodiscard]] Publication publication() const noexcept;
  [[nodiscard]] LayerReport layer_report(std::uint32_t layer) const noexcept;
  [[nodiscard]] std::uint32_t live_source_count(std::uint32_t layer) const noexcept;
  [[nodiscard]] LiveSource live_source(std::uint32_t layer, std::uint32_t k) const noexcept;
  // Contract 3f: the play events the last advance raised.
  [[nodiscard]] std::span<const PlayEvent> play_events() const noexcept;
  // Precondition: aim is below the rig's aim count.
  [[nodiscard]] float aim_weight(std::uint32_t aim) const noexcept;

private:
  friend PlayerFailure create_player(const Skeleton&, const BoundRigView&, Player&);
  // Contract 9, at the end of advance.
  void dispatch_face_events();
  struct State;
  std::unique_ptr<State> state_;
};

[[nodiscard]] PlayerFailure create_player(const Skeleton& skeleton, const BoundRigView& rig,
                                          Player& out);

} // namespace bw::animation

#endif
