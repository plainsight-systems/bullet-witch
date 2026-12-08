// Integration test: public contracts of bw/animation/player.hpp and
// bw/animation/layers.hpp on fixture A (bw/testing/player_fixture.hpp),
// whose payloads the converter's encoders write. Each scenario names the
// contracts it asserts.
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/animation/secondary_motion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/testing/harness.hpp"
#include "bw/testing/player_fixture.hpp"
#include "bw/testing/secondary_fixture.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace {

namespace anim = bw::animation;
namespace fx = bw::testing::player;
using bw::testing::require;
using fx::kAdditive;
using fx::kBase;
using fx::kGa;
using fx::kGb;
using fx::kRa;
using fx::kRb;
using fx::kStep;
using fx::kUpper;
using fx::local;

constexpr std::array<float, anim::kTransformFloats> kWorld{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
// Sources in the order make() adds them: the clips of fx::Clip, then the
// set.
constexpr std::uint32_t kSet = 6;

struct Rig {
  anim::Player player;
  std::array<anim::SourceId, 7> id{};
};

void make(Rig& r, const anim::BoundRigView& rig = fx::fixture().rig) {
  const fx::Fixture& f = fx::fixture();
  require(anim::create_player(f.skeleton, rig, r.player).ok(), "the player is made");
  for (std::size_t c = 0; c < fx::Wide; ++c) {
    require(r.player.add_clip(f.clips[c], r.id[c]) == anim::PlayerError::None, "a clip is added");
  }
  const std::array<anim::SourceId, 2> samples{r.id[fx::A], r.id[fx::B]};
  require(r.player.add_set(f.set, samples, r.id[kSet]) == anim::PlayerError::None, "the set");
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
anim::PlayRequest play(const Rig& r, std::uint32_t layer, std::uint32_t source, float blend = 0.0F,
                       anim::FadeCurve curve = anim::FadeCurve::Linear) {
  anim::PlayRequest p{};
  p.layer = layer;
  p.source = r.id[source];
  p.looping = true;
  p.blend_seconds = blend;
  p.curve = curve;
  return p;
}

void ask(Rig& r, const auto& request) {
  require(r.player.request(request) == anim::RequestError::None, "the request is accepted");
}

anim::PlayId ask(Rig& r, const anim::PlayRequest& request) {
  const anim::PlayResult result = r.player.request(request);
  require(result.ok() && result.id.valid(), "the play is accepted");
  return result.id;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
anim::Publication tick(Rig& r, float step = kStep, int count = 1) {
  for (int i = 0; i < count; ++i) {
    r.player.advance(step);
    r.player.evaluate(kWorld);
  }
  return r.player.publication();
}

bool near(float a, float b) { return std::abs(a - b) < 1e-4F; }

std::optional<float> track(const anim::Publication& p, std::string_view name) {
  std::optional<float> found;
  for (std::size_t i = 0; i < p.track_names.size(); ++i) {
    if (p.track_names[i] == name) {
      require(!found.has_value(), "a published name is unique");
      found = p.track_values[i];
    }
  }
  return found;
}

bool same_floats(std::span<const float> a, std::span<const float> b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
}

bool same_tracks_and_events(const anim::Publication& a, const anim::Publication& b) {
  if (!std::equal(a.track_names.begin(), a.track_names.end(), b.track_names.begin(),
                  b.track_names.end()) ||
      !same_floats(a.track_values, b.track_values) || a.events.size() != b.events.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.events.size(); ++i) {
    const anim::PublishedEvent& x = a.events[i];
    const anim::PublishedEvent& y = b.events[i];
    if (x.kind != y.kind || x.start != y.start || x.end != y.end || x.word_count != y.word_count ||
        x.words != y.words) {
      return false;
    }
  }
  return true;
}

bool same_reports(const anim::Player& a, const anim::Player& b) {
  for (std::uint32_t l = 0; l < 3; ++l) {
    const anim::LayerReport x = a.layer_report(l);
    const anim::LayerReport y = b.layer_report(l);
    if (std::bit_cast<std::uint32_t>(x.weight) != std::bit_cast<std::uint32_t>(y.weight) ||
        x.source_count != y.source_count || x.phase != y.phase ||
        x.seconds_left != y.seconds_left || x.finished != y.finished) {
      return false;
    }
  }
  return true;
}

// (player.hpp, contracts 1 and 2; layers.hpp, contract 4): one row per
// PlayerError and per RequestError, each breaking one rule; a refused
// request leaves the next advance's publication and reports as they would
// have been without it.
void requests_refused() {
  const fx::Fixture& f = fx::fixture();
  anim::Player refused;
  require(anim::create_player(f.skeleton, f.wide_rig, refused).error ==
              anim::PlayerError::RigSkeletonMismatch,
          "RigSkeletonMismatch");
  require(anim::create_player(f.skeleton, f.bad_aim, refused).error ==
              anim::PlayerError::AimNotAChain,
          "AimNotAChain");
  Rig r;
  make(r);
  anim::SourceId id{};
  require(r.player.add_clip(f.clips[fx::Wide], id) == anim::PlayerError::ClipSkeletonMismatch,
          "ClipSkeletonMismatch: a bone count that differs");
  require(r.player.add_clip(f.clips[fx::Renamed], id) == anim::PlayerError::ClipSkeletonMismatch,
          "ClipSkeletonMismatch: a names hash that differs");
  const std::array<anim::SourceId, 2> with_none{r.id[fx::A], r.id[fx::None]};
  require(r.player.add_set(f.set, std::span(with_none).first(1), id) ==
              anim::PlayerError::SetClipsInvalid,
          "SetClipsInvalid: a count that differs");
  require(r.player.add_set(f.set, with_none, id) == anim::PlayerError::SetClipsInvalid,
          "SetClipsInvalid: a clip with no bone track");

  using E = anim::RequestError;
  struct Row {
    E error;
    E (*request)(Rig&);
  };
  constexpr std::array rows{
      Row{E::LayerUnknown, [](Rig& x) { return x.player.request(play(x, 3, fx::B)).error; }},
      Row{E::SourceUnknown,
          [](Rig& x) {
            anim::PlayRequest p = play(x, kBase, fx::B);
            p.source = anim::SourceId{99};
            return x.player.request(p).error;
          }},
      Row{E::NoBoneTrack, [](Rig& x) { return x.player.request(play(x, kUpper, fx::None)).error; }},
      Row{E::StartPastEnd,
          [](Rig& x) {
            anim::PlayRequest p = play(x, kBase, fx::B);
            p.start = {anim::StartKind::Time, 2.5F};
            return x.player.request(p).error;
          }},
      Row{E::StartNeedsSource,
          [](Rig& x) {
            anim::PlayRequest p = play(x, kUpper, fx::Up);
            p.start = {anim::StartKind::LayerPhase, 0.0F};
            return x.player.request(p).error;
          }},
      Row{E::StopOfBase, [](Rig& x) { return x.player.request(anim::StopRequest{kBase, 0.1F}); }},
      Row{E::RateNeedsSource,
          [](Rig& x) { return x.player.request(anim::RateRequest{kUpper, 2.0F}); }},
      Row{E::CoordinateNeedsSet,
          [](Rig& x) { return x.player.request(anim::CoordinateRequest{kBase, 5.0F}); }},
      Row{E::ControlUnknown, [](Rig& x) { return x.player.set_aim(1, std::nullopt); }},
      Row{E::ValueInvalid,
          [](Rig& x) { return x.player.request(play(x, kBase, fx::B, -1.0F)).error; }},
  };
  // On the controls rig, whose one aim is fading in; the compared advance
  // carries clip a's event at frame 3.
  const anim::AimPoint point{{1, 1, 2}, anim::AimSpace::Model};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    Rig subject;
    Rig twin;
    for (Rig* x : {&subject, &twin}) {
      make(*x, f.controls);
      ask(*x, play(*x, kBase, fx::A));
      require(x->player.set_aim(0, point) == E::None, "the aim takes a point");
      tick(*x, kStep, 2);
    }
    require(rows[i].request(subject) == rows[i].error, i, "the named error");
    require(i != 0U || !subject.player.request(play(subject, 3, fx::B)).id.valid(),
            "(layers.hpp, 6) a refused play gets no id");
    const anim::Publication a = tick(subject);
    const anim::Publication b = tick(twin);
    require(same_floats(a.skinning, b.skinning) && same_tracks_and_events(a, b) &&
                !a.events.empty() && same_reports(subject.player, twin.player) &&
                subject.player.aim_weight(0) == twin.player.aim_weight(0),
            i, "nothing changed");
  }
}

// (player.hpp, contracts 3 and 4; layers.hpp, contracts 2 and 5): a fade's
// weight on its curve; the shortened blend and the older sources leaving
// when the newest fade ends; the three starts; a source that does not loop
// held on the base and blended out above it unless it holds; a rate below
// 0 wrapping a looping source from 0 to its end and stopping one that does
// not loop at 0; two equal runs equal float for float.
void fades_and_starts() {
  struct Curve {
    anim::FadeCurve curve;
    float bone1;
  };
  // One tick into a 0.5 s fade: A at frame 2, B at frame 1, w 0.25 or its
  // smoothstep 0.15625.
  constexpr std::array curves{
      Curve{anim::FadeCurve::Linear, (0.75F * 2.0F) + (0.25F * 101.0F)},
      Curve{anim::FadeCurve::Smoothstep, (0.84375F * 2.0F) + (0.15625F * 101.0F)}};
  for (std::size_t i = 0; i < curves.size(); ++i) {
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    tick(r);
    ask(r, play(r, kBase, fx::B, 0.5F, curves[i].curve));
    require(near(local(tick(r).model, 1, 0), curves[i].bone1), i, "the fade's weight");
  }
  {
    // A at 0.75 under B's fade asks again: 0.5 s times 0.25 is one tick,
    // after which A alone, from its start, remains.
    // (layers.hpp, 5 and 6): the accepted plays are ids 1, 2 and 3, a
    // refused one between them counting none; the report names the current.
    Rig r;
    make(r);
    const anim::PlayId first = ask(r, play(r, kBase, fx::A));
    tick(r);
    require(!r.player.request(play(r, kBase, fx::B, -1.0F)).ok(), "a refused play");
    const anim::PlayId second = ask(r, play(r, kBase, fx::B, 0.5F));
    tick(r);
    const anim::PlayId third = ask(r, play(r, kBase, fx::A, 0.5F));
    const anim::Publication p = tick(r);
    require(r.player.layer_report(kBase).source_count == 1U && near(local(p.model, 1, 0), 1.0F),
            "the shortened fade ended and every older source left");
    require(first.value == 1U && second.value == 2U && third.value == 3U &&
                r.player.layer_report(kBase).play == third,
            "ids from 1 in accepted order; the report names the current play");
  }
  struct Start {
    anim::StartKind kind;
    float value;
    float phase;
    float bone1;
  };
  constexpr std::array starts{Start{anim::StartKind::Time, 1.0F, 0.5F, 108.0F},
                              Start{anim::StartKind::Phase, 0.25F, 0.25F, 104.0F},
                              Start{anim::StartKind::LayerPhase, 0.0F, 0.75F, 112.0F}};
  for (std::size_t i = 0; i < starts.size(); ++i) {
    Rig r;
    make(r);
    anim::PlayRequest a = play(r, kBase, fx::A);
    a.start = {anim::StartKind::Phase, 0.75F};
    ask(r, a);
    tick(r, 0.0F);
    anim::PlayRequest b = play(r, kBase, fx::B);
    b.start = {starts[i].kind, starts[i].value};
    ask(r, b);
    const anim::Publication p = tick(r, 0.0F);
    require(near(r.player.layer_report(kBase).phase, starts[i].phase) &&
                near(local(p.model, 1, 0), starts[i].bone1),
            i, "the start");
  }
  {
    Rig r;
    make(r);
    anim::PlayRequest once = play(r, kBase, fx::A);
    once.looping = false;
    ask(r, once);
    int finished = 0;
    for (int t = 0; t < 10; ++t) {
      tick(r);
      finished += r.player.layer_report(kBase).finished ? 1 : 0;
    }
    require(finished == 1 && near(local(r.player.publication().model, 1, 0), 8.0F) &&
                near(r.player.layer_report(kBase).phase, 1.0F),
            "a source that does not loop finishes once and holds its last key on the base");
  }
  for (const bool hold : {false, true}) {
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    anim::PlayRequest once = play(r, kUpper, fx::Up);
    once.looping = false;
    once.blend_out_seconds = 2.0F * kStep;
    once.hold = hold;
    ask(r, once);
    tick(r, kStep, 7);
    const float weight = r.player.layer_report(kUpper).weight;
    tick(r, kStep, 3);
    const anim::LayerReport after = r.player.layer_report(kUpper);
    require(hold ? weight == 1.0F && after.weight == 1.0F && after.source_count == 1U &&
                       near(after.phase, 1.0F) &&
                       near(local(r.player.publication().model, 2, 0), 5.0F)
                 : near(weight, 0.5F) && after.weight == 0.0F && after.source_count == 0U,
            hold ? "a holding source stays on its last key" : "the blend-out stop");
  }
  for (const bool looping : {true, false}) {
    // From frame 2, three frames backward.
    Rig r;
    make(r);
    anim::PlayRequest back = play(r, kBase, fx::A);
    back.looping = looping;
    back.rate = -1.0F;
    back.start = {anim::StartKind::Phase, 0.25F};
    ask(r, back);
    int finished = 0;
    for (int t = 0; t < 3; ++t) {
      tick(r);
      finished += r.player.layer_report(kBase).finished ? 1 : 0;
    }
    const float bone1 = local(r.player.publication().model, 1, 0);
    require(looping ? near(bone1, 7.0F) && finished == 0
                    : near(bone1, 0.0F) && finished == 1 &&
                          near(r.player.layer_report(kBase).phase, 0.0F),
            looping ? "under a rate below 0 a looping source wraps from 0 to its end"
                    : "under a rate below 0 a source that does not loop stops at 0, finished");
  }
  std::array<Rig, 2> runs;
  for (Rig& r : runs) {
    make(r);
    ask(r, play(r, kBase, kSet, 0.0F));
    ask(r, anim::CoordinateRequest{kBase, 3.0F});
    ask(r, play(r, kUpper, fx::Up, 0.3F, anim::FadeCurve::Smoothstep));
    tick(r, 0.0173F, 11);
    ask(r, play(r, kBase, fx::B, 0.4F, anim::FadeCurve::Smoothstep));
    tick(r, 0.0291F, 9);
  }
  const anim::Publication x = runs[0].player.publication();
  const anim::Publication y = runs[1].player.publication();
  const anim::LocalTransform rx = runs[0].player.root_motion();
  const anim::LocalTransform ry = runs[1].player.root_motion();
  require(same_floats(x.skinning, y.skinning) && same_floats(x.track_values, y.track_values) &&
              same_floats(rx.rotation, ry.rotation) && same_floats(rx.translation, ry.translation),
          "equal runs give equal floats");
}

// (player.hpp, contracts 5 and 6): an override reaches its masked bones
// alone at its weight; an additive is scaled by its weight; tracks blend in
// a fade, add under an additive and blend under an override; a track no
// live source carries is not published; the root is held at the clip's
// first frame.
void stack_and_tracks() {
  {
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    ask(r, play(r, kUpper, fx::Up, 0.5F));
    const anim::Publication p = tick(r, kStep, 2);
    require(near(r.player.layer_report(kUpper).weight, 0.5F), "the layer's weight fades in");
    require(near(local(p.model, 2, 0), 3.0F) && near(local(p.model, 1, 0), 2.0F),
            "the override moves the masked bone halfway and leaves the others");
    require(track(p, "ta") == 4.0F && track(p, "pa") == 2.0F, "tracks under an override");
  }
  {
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    ask(r, play(r, kAdditive, fx::Add, 0.5F));
    const anim::Publication p = tick(r, kStep, 2);
    require(near(local(p.model, 2, 1), 1.5F) && near(local(p.model, 2, 0), 1.0F) &&
                near(local(p.model, 1, 0), 2.0F),
            "the additive at its weight, no delta where it has no track");
    require(track(p, "ta") == 1.0F && track(p, "tadd") == 1.0F, "tracks under an additive");
  }
  {
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    tick(r, kStep, 3);
    require(near(local(r.player.publication().model, 0, 2), 0.0F),
            "the root is held at the clip's first frame");
    ask(r, play(r, kBase, fx::B, 0.5F));
    const anim::Publication mid = tick(r, kStep, 2);
    require(track(mid, "ta") == 2.0F && track(mid, "tb") == 0.5F && track(mid, "pa") == 2.0F,
            "tracks in a fade, a lacking source counting 0");
    const anim::Publication end = tick(r, kStep, 2);
    require(end.track_names.size() == 2U && !track(end, "pa").has_value() &&
                track(end, "ta") == 3.0F,
            "a track no live source carries is not published");
  }
}

// (player.hpp, contracts 4 and 5a): a set's clips at one phase; a
// coordinate effective in the same update; root motion blended by weight
// and split at a loop; events in time order.
void sets_root_events() {
  {
    // Coordinate 5: a and b at 0.5 each; the set's length is 4/3 s, so a
    // third of a second is a quarter: a at frame 2, b at frame 4.
    Rig r;
    make(r);
    ask(r, play(r, kBase, kSet));
    ask(r, anim::CoordinateRequest{kBase, 5.0F});
    const anim::Publication p = tick(r, 1.0F / 3.0F);
    require(near(local(p.model, 1, 0), 53.0F) && near(r.player.layer_report(kBase).phase, 0.25F) &&
                near(r.player.layer_report(kBase).seconds_left, 1.0F),
            "the set's clips at one phase, its length from its weights");
    ask(r, anim::CoordinateRequest{kBase, 10.0F});
    require(near(local(tick(r, 0.0F).model, 1, 0), 104.0F), "the coordinate in the same update");
  }
  {
    // (player.hpp, 4, root_motion): made by advance and read before
    // evaluate, which leaves it as it was.
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    tick(r);
    ask(r, play(r, kBase, fx::B, 0.5F));
    tick(r);
    r.player.advance(kStep);
    const anim::LocalTransform taken = r.player.root_motion();
    r.player.evaluate(kWorld);
    require(near(taken.translation[2], 1.5F) &&
                same_floats(r.player.root_motion().translation, taken.translation),
            "root motion blended by weight, taken at advance, unchanged by evaluate");
  }
  {
    Rig r;
    make(r);
    anim::PlayRequest late = play(r, kBase, fx::A);
    late.start = {anim::StartKind::Time, 0.75F};
    ask(r, late);
    tick(r, 3.0F * kStep);
    require(near(r.player.root_motion().translation[2], 3.0F), "root motion split at a loop");
  }
  {
    Rig r;
    make(r);
    ask(r, play(r, kBase, fx::A));
    ask(r, play(r, kAdditive, fx::Add));
    const anim::Publication p = tick(r, 4.0F * kStep);
    require(p.events.size() == 2U && p.events[0].kind == anim::ClipEventKind::Vo &&
                p.events[1].kind == anim::ClipEventKind::Se,
            "events in time order across layers");
  }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
anim::PlayRequest once(const Rig& r, std::uint32_t layer, std::uint32_t source, float out) {
  anim::PlayRequest p = play(r, layer, source);
  p.looping = false;
  p.blend_out_seconds = out;
  return p;
}

// (player.hpp, 3d, 3e and 4) on the groups rig: a play on a grouped layer
// stops the group's other layer over its blend time as requested, not as
// a source it still holds shortens it, on its curve; a layer already
// stopping keeps the shorter time; a play on a root-weighted grouped layer
// stops the root-weighted layer of another group, and root motion comes
// from the new play's layer from that advance.
void groups() {
  const anim::BoundRigView& rig = fx::fixture().groups;
  {
    Rig r;
    make(r, rig);
    ask(r, play(r, kGa, fx::Up));
    tick(r);
    ask(r, play(r, kGb, fx::A, 0.5F));
    tick(r);
    const float stopping = r.player.layer_report(kGa).weight;
    // Up still has weight 1 on ga, so ga's own blend is 0; gb, at 0.25,
    // stops over the 0.5 s asked for, on the smoothstep.
    ask(r, play(r, kGa, fx::Up, 0.5F, anim::FadeCurve::Smoothstep));
    tick(r);
    const float shortened = r.player.layer_report(kGb).weight;
    require(near(stopping, 0.75F) && near(shortened, 0.25F * (1.0F - 0.15625F)),
            "the group's other layer stops over the requested time on the play's curve");
  }
  struct Shorter {
    float first;
    float second;
    float weight;
  };
  // ga stops over `first`; after one tick gb's next play asks `second`.
  constexpr std::array shorter{Shorter{0.25F, 1.0F, 0.0F}, Shorter{1.0F, 0.25F, 0.4375F}};
  for (std::size_t i = 0; i < shorter.size(); ++i) {
    Rig r;
    make(r, rig);
    ask(r, play(r, kGa, fx::Up));
    tick(r);
    ask(r, play(r, kGb, fx::A, shorter[i].first));
    tick(r);
    ask(r, play(r, kGb, fx::B, shorter[i].second));
    tick(r);
    require(near(r.player.layer_report(kGa).weight, shorter[i].weight), i,
            "a layer already stopping keeps the shorter of its time left and the new one");
  }
  {
    // rb (above ra) plays a, root z 1 a frame; ra's b, 2 a frame, stops it.
    Rig r;
    make(r, rig);
    ask(r, play(r, kRb, fx::A));
    tick(r);
    ask(r, play(r, kRa, fx::B, 0.5F));
    tick(r);
    require(near(r.player.layer_report(kRb).weight, 0.75F) &&
                near(r.player.root_motion().translation[2], 2.0F),
            "a root-weighted play stops another group's; root motion is the new play's");
  }
}

using K = anim::PlayEventKind;
struct Ev {
  std::uint64_t play;
  K kind;
  bool interrupted;
};

// The last advance's BlendingOut and Ended events are `want`, in order, and
// its BlendedIn events are `in`, in any place among them.
bool events_are(const Rig& r, std::initializer_list<Ev> want,
                std::initializer_list<std::uint64_t> in = {}) {
  std::size_t at = 0;
  std::size_t blended = 0;
  bool in_listed = true;
  for (const anim::PlayEvent& e : r.player.play_events()) {
    if (e.kind == K::BlendedIn) {
      in_listed =
          in_listed && !e.interrupted && std::find(in.begin(), in.end(), e.play.value) != in.end();
      ++blended;
      continue;
    }
    const Ev* w = at < want.size() ? want.begin() + at : nullptr;
    if (w == nullptr || e.play.value != w->play || e.kind != w->kind ||
        e.interrupted != w->interrupted) {
      return false;
    }
    ++at;
  }
  return in_listed && at == want.size() && blended == in.size();
}

// (player.hpp, 3f, play_events; layers.hpp, 7) on the groups rig, one row
// per path of the case table, the order and a play replaced as it is taken.
void play_events() {
  const anim::BoundRigView& rig = fx::fixture().groups;
  for (const std::size_t path : {0U, 1U, 2U}) {
    // (a) a newer play on its layer, (b) in its group, (c) a stop request.
    Rig r;
    make(r, rig);
    ask(r, play(r, kGa, fx::A));
    tick(r);
    if (path == 2U) {
      ask(r, anim::StopRequest{kGa, 0.25F});
    } else {
      ask(r, play(r, path == 0U ? kGa : kGb, fx::B, 0.25F));
    }
    tick(r);
    const bool out = events_are(r, {{1, K::BlendingOut, true}});
    tick(r);
    const bool ended = path == 2U ? events_are(r, {{1, K::Ended, true}})
                                  : events_are(r, {{1, K::Ended, true}}, {2});
    require(out && ended, path, "a stopped play: BlendingOut true, then Ended true");
  }
  {
    // (d) its own blend-out of 0 at its end: false, false; the report still
    // names the play, finished.
    Rig r;
    make(r, rig);
    const anim::PlayId id = ask(r, once(r, kGa, fx::Up, 0.0F));
    tick(r, kStep, 8);
    const anim::LayerReport report = r.player.layer_report(kGa);
    require(events_are(r, {{1, K::BlendingOut, false}, {1, K::Ended, false}}) &&
                report.play == id && report.finished,
            "its own blend-out: false, false; the report names the finished play");
  }
  {
    // (e) its own blend-out begins at frame 6, then a play on gb stops it.
    Rig r;
    make(r, rig);
    ask(r, once(r, kGa, fx::Up, 2.0F * kStep));
    tick(r, kStep, 6);
    const bool out = events_are(r, {{1, K::BlendingOut, false}});
    ask(r, play(r, kGb, fx::A));
    tick(r);
    require(out && events_are(r, {{1, K::Ended, true}}, {2}),
            "blending out on its own, then stopped by a newer play: no second BlendingOut, "
            "Ended true");
  }
  {
    // (f) ga's fade in over 0.25 s: BlendedIn at the second tick, once.
    Rig r;
    make(r, rig);
    ask(r, play(r, kGa, fx::A, 0.25F));
    tick(r);
    const bool before = events_are(r, {});
    tick(r);
    const bool at = events_are(r, {}, {1});
    tick(r);
    require(before && at && events_are(r, {}), "BlendedIn once, when both fades end");
  }
  {
    // (g) base a (1) is replaced by b (3) over one tick while up (2) on ga
    // begins its own blend-out: every BlendingOut before every Ended.
    Rig r;
    make(r, rig);
    ask(r, play(r, kBase, fx::A));
    ask(r, once(r, kGa, fx::Up, 6.0F * kStep));
    tick(r);
    ask(r, play(r, kBase, fx::B, kStep));
    tick(r);
    require(events_are(r,
                       {{1, K::BlendingOut, true}, {2, K::BlendingOut, false}, {1, K::Ended, true}},
                       {3}),
            "BlendingOut events before Ended events");
  }
  {
    // (h) a taken and replaced by b at once before an advance.
    Rig r;
    make(r, rig);
    ask(r, play(r, kGa, fx::A));
    ask(r, play(r, kGa, fx::B));
    tick(r);
    require(events_are(r, {{1, K::BlendingOut, true}, {1, K::Ended, true}}, {2}),
            "a play taken and replaced in one advance raises both events");
  }
  {
    // (i) finished and held, then stopped.
    Rig r;
    make(r, rig);
    anim::PlayRequest held = once(r, kGa, fx::Up, 0.0F);
    held.hold = true;
    ask(r, held);
    tick(r, kStep, 10);
    ask(r, anim::StopRequest{kGa, 0.0F});
    tick(r);
    require(events_are(r, {{1, K::BlendingOut, true}, {1, K::Ended, true}}),
            "a held source stopped: true, true");
  }
}

// (secondary_motion.hpp, contracts 1, 3, 4 and 5; player.hpp, contract
// 10): a body the rig moves writes its bone into the published palette; a
// bone no body drives keeps its transform; the space push opposes the
// character's velocity and acceleration, scaled per axis of the character's
// space and clamped per axis: no move gives no push and no carry, a
// constant velocity v gives -V v on every drive, an acceleration a also
// -A a; the drive states the space's last and present places.
void secondary_pose_publication() {
  const fx::Fixture& f = fx::fixture();
  bw::testing::SecondaryFixture s = bw::testing::secondary_fixture(1);
  s.header.skeleton_names_hash = f.skeleton.names_hash;
  s.strings = "bone7";
  s.bodies[0].name_length = s.bodies[1].name_length = s.collider.name_length = 5;
  s.bodies[1].flags = bw::physics::kSecondaryRenderBone | bw::physics::kSecondaryOutputBone;
  const std::vector<std::byte> bytes = s.bytes();
  bw::physics::SecondaryAssetView asset;
  anim::SecondaryMotion motion;
  Rig r;
  make(r);
  constexpr std::array<float, 12> kWorld{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  r.player.evaluate(kWorld);
  const std::vector<float> before(r.player.publication().skinning.begin(),
                                  r.player.publication().skinning.end());
  require(bw::physics::decode_secondary_asset(bytes, asset).ok() &&
              anim::SecondaryMotion::bind(f.skeleton, asset, motion).ok(),
          "the rig binds");
  const bw::physics::SecondaryDrive drive =
      motion.reset(r.player.publication().model, before, kWorld);
  std::vector<bw::physics::SecondaryBodyState> states(drive.bodies.size());
  for (std::size_t k = 0; k < states.size(); ++k) {
    states[k].place = drive.bodies[k];
  }
  states[1].place.position.x += 0.05F;
  motion.output(states, r.player.publication().model, kWorld);
  r.player.apply_secondary(motion.output_bones(), motion.output_model());
  const std::span<const float> after = r.player.publication().skinning;
  require(std::abs(after[(7 * 12) + 3] - before[(7 * 12) + 3] - 0.05F) <= 1.0e-5F, "bone7 moves");
  require(std::equal(after.begin(), after.begin() + 12, before.begin()), "bone0 keeps its place");
  // The character, tilted a quarter turn about x (its z along world -y),
  // moves 0.25 m along world y in the last of three half-second steps after
  // the reset: 1 m/s^2 along world y. Only the space's z is scaled.
  s.header.linear_acceleration_scale = {0.0F, 0.0F, 1.0F};
  s.header.applied_acceleration_clamp = {100.0F, 100.0F, 100.0F};
  const std::vector<std::byte> carried = s.bytes();
  require(bw::physics::decode_secondary_asset(carried, asset).ok() &&
              anim::SecondaryMotion::bind(f.skeleton, asset, motion).ok(),
          "the carried rig binds");
  std::array<float, 12> tilted{1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0};
  static_cast<void>(motion.reset(r.player.publication().model, before, tilted));
  bw::physics::SecondaryDrive moved{};
  for (const float y : {0.0F, 0.0F, 0.25F}) {
    tilted[7] = y;
    moved = motion.drive(r.player.publication().model, before, tilted, 0.5F, {});
  }
  const bw::math::Vector3f push = moved.accelerations[1];
  require(std::abs(push.x) <= 1.0e-4F && std::abs(push.y + 1.0F) <= 1.0e-3F &&
              std::abs(push.z) <= 1.0e-4F,
          "the push opposes the acceleration on the space's scaled axis");
  require(moved.space_from.position.y == 0.0F && moved.space_to.position.y == 0.25F,
          "the space's last and present places");
  // A fourth step reaches 250 m/s^2 along world y: the push is held at the
  // clamp, 100 m/s^2.
  tilted[7] = 63.0F;
  moved = motion.drive(r.player.publication().model, before, tilted, 0.5F, {});
  require(std::abs(moved.accelerations[1].y + 100.0F) <= 1.0e-3F &&
              std::abs(moved.accelerations[1].x) <= 1.0e-4F &&
              std::abs(moved.accelerations[1].z) <= 1.0e-4F,
          "the push is clamped per axis");
  // Upright, V = (2, 2, 4) and A = (0.5, 0.5, 0.25): no move, then 0.5 m a
  // half second along x (1 m/s, reached from rest: 2 m/s^2), then the same
  // speed twice more.
  s.header.linear_velocity_scale = {2.0F, 2.0F, 4.0F};
  s.header.linear_acceleration_scale = {0.5F, 0.5F, 0.25F};
  const std::vector<std::byte> steady = s.bytes();
  require(bw::physics::decode_secondary_asset(steady, asset).ok() &&
              anim::SecondaryMotion::bind(f.skeleton, asset, motion).ok(),
          "the steady rig binds");
  std::array<float, 12> upright = kWorld;
  static_cast<void>(motion.reset(r.player.publication().model, before, upright));
  moved = motion.drive(r.player.publication().model, before, upright, 0.5F, {});
  const bw::physics::SecondaryPlace& from = moved.space_from;
  const bw::physics::SecondaryPlace& to = moved.space_to;
  require(moved.accelerations[1].length_squared() == 0.0F && from.position == to.position &&
              from.rotation.x == to.rotation.x && from.rotation.y == to.rotation.y &&
              from.rotation.z == to.rotation.z && from.rotation.w == to.rotation.w,
          "no move: no push and equal space places");
  const std::array<float, 3> expected{-3.0F, -2.0F, -2.0F};
  for (std::size_t step = 0; step < 3U; ++step) {
    upright[3] = 0.5F * static_cast<float>(step + 1U);
    moved = motion.drive(r.player.publication().model, before, upright, 0.5F, {});
    require(std::abs(moved.accelerations[1].x - expected.at(step)) <= 1.0e-5F &&
                std::abs(moved.accelerations[1].y) <= 1.0e-6F &&
                std::abs(moved.accelerations[1].z) <= 1.0e-6F,
            step, "-V v - A a, then -V v at constant speed");
  }
}

using Scenario = bw::testing::Scenario<void>;

constexpr std::array kScenarios{
    Scenario{"requests_refused", &requests_refused},
    Scenario{"fades_and_starts", &fades_and_starts},
    Scenario{"stack_and_tracks", &stack_and_tracks},
    Scenario{"sets_root_events", &sets_root_events},
    Scenario{"groups", &groups},
    Scenario{"play_events", &play_events},
    Scenario{"secondary_pose_publication", &secondary_pose_publication},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }
