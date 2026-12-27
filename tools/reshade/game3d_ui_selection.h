// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// The selection side of the UI decision framework (docs/reshade-sbs.md, UI
// decision framework): candidate kinds, per-frame validity (V1 opacity, V2
// change sets), the S1 selection predicate, the one-way judgment counts and
// judges the acceptance ledger reads (A2), the T1 grace of a real frame
// without a decision of its own, the named no-mask reason and refused
// candidate (F1), pair comparability (V2) and the acceptance signature key
// (A1), and the H1 override of a full-frame UI over a hidden scene (its CPU
// hold lives in game3d_scene_guard.h). decide() is the whole decision of
// SunshineUIDetectionReduceCS thread 0, the hold store included, which
// game3d_native.hlsl ports line for line with the same uint32 arithmetic:
// test_game3d_ui_selection_contract runs the real reduce against it,
// ui_detection_replay checks every replay case
// (mirror=match), and the shader's SUNSHINE_UI_SELECTION_REVISION must equal
// revision. Counts stay within the 3840 x 3840 detection domain, so no
// product below overflows 32 bits. No ReShade dependency.
#include "game3d_ui_counters.h"
#include "game3d_ui_detection_contract.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

namespace sunshine_game3d::ui_selection {
  // 2 (S2a): the T1 grace with the hold store, the one-way judgment counts
  // (texels 8-9), the refused candidate and the frame reason word. 3 (S2b):
  // H1 replaces the hidden-scene routes 8 and 9, with the informative claims,
  // the opaque Backbuffer and current counts and the h1 word (texel 10) and
  // the pre-UI scene image's evidence in texel 6. 4 (fix 1): the layer's claim
  // (d) needs a layer without alpha whose signature the ledger proved the
  // pre-UI scene image by pixels (per_frame_pre_ui_proven) instead of a
  // V1-invalid layer, with the layer-against-presented pixel counts of texel
  // 11 that prove it (b2 word 4, the layer's pair threshold). 5 to 9 added
  // and removed fix 2's rule H2, fix 3, fix 4 and S3's frame identity
  // (docs/reshade-sbs.md, UI detection flags and decision texels), so 9
  // decides as 8, which made a lit HUD-less pair without any changed pixel a
  // valid empty change set (change_set_empty), decided by an accepted pair as
  // an empty mask of its own. Their candidate bit 0x100, sources 11 and 12
  // and the h1 word's bit 0x200 stay reserved. 10:
  // T1 keeps the held decision across HUD-less re-offers
  // (per_frame_reoffer); the one-way test (A2) judges the declared alphas too,
  // those captured in the exact pair's tag batch only
  // (per_frame_unaligned_shift), and no longer counts the never-judged layer
  // copy, only on sample frames
  // (per_frame_sample); the layer's pixels beyond its premultiplied bound
  // are uncovered (statistics rows of their own) and invalidate it only when
  // they lie on more than 1% of the frame and on more than 5% of it or more
  // than its opaque pixels; H1 overrides every S1 winner; and the shader no
  // longer counts S1's invariants. 11 decides as 10 in 12 decision texels:
  // the declared alphas' one-way counts moved from texel 16 into the words
  // no count used (texels 8 and 9 .x, texel 11 .z and .w), and the layer's
  // bound rows from 208 to 144.
  inline constexpr std::uint32_t revision = 11;
  inline constexpr std::string_view revision_marker = "SUNSHINE_UI_SELECTION_REVISION";

  // Candidate kinds. Declared sources are the game's own UI contract (the
  // UIAlpha and UIColorAndAlpha tags, a HUD-less pair); inferred sources are
  // guesses (the offscreen UI layer, Backbuffer and current color alpha).
  // pre_ui is a ledger-only kind, never a candidate: the acceptance ledger's
  // proof that a layer signature holds the pre-UI scene image (H1 d, key
  // pre_ui:<layer format>:<space>, game3d_alpha_auto.h). It has no candidate
  // bit, source, slot or draw rank.
  enum class kind : std::uint8_t { ui_alpha, ui_color, ui_layer, backbuffer, current, hudless, pre_ui };
  // S1 draw order: opacity before change sets, declared before inferred.
  inline constexpr std::array<kind, 6> draw_order{kind::ui_alpha, kind::ui_color, kind::ui_layer, kind::backbuffer,
    kind::current, kind::hudless};

  namespace candidate = ui_detection::candidate;
  // The one trait table of the kinds, in kind order: the name (the acceptance
  // key's kind), the candidate bit, the decision source the kind decides as
  // (a full change set from an exact HUD-less pair decides the full-frame
  // source 6 instead), whether it is declared (the game's own UI contract),
  // and its slots in the per-kind count arrays: alpha in counts::covered,
  // invalid and opaque (alpha kinds only), judged in judged_kinds order (A2's
  // counts::strong and contradicted, and the decision words of the four
  // presented-frame alphas). pre_ui has no bit, source or slot.
  inline constexpr std::size_t no_slot = ~std::size_t{};
  struct kind_traits {
    std::string_view name;
    std::uint32_t bit, source;
    bool declared;
    std::size_t alpha, judged;
  };
  inline constexpr std::array<kind_traits, 7> kinds{{
    {"ui_alpha", candidate::ui_alpha, 1u, true, 0, 0},
    {"ui_color", candidate::ui_color, 2u, true, 1, 1},
    {"ui_layer", candidate::layer, ui_detection::source_layer, false, 2, no_slot},
    {"backbuffer", candidate::backbuffer, 3u, false, 3, 2},
    {"current", candidate::current, 4u, false, 4, 3},
    {"hudless", candidate::hudless, 5u, true, no_slot, no_slot},
    {"pre_ui", 0u, 0u, false, no_slot, no_slot},
  }};
  constexpr const kind_traits &traits(kind k) { return kinds[std::size_t(k)]; }
  constexpr std::uint32_t bit(kind k) { return traits(k).bit; }
  constexpr std::uint32_t source_id(kind k) { return traits(k).source; }
  constexpr bool declared(kind k) { return traits(k).declared; }
  constexpr bool alpha_kind(kind k) { return traits(k).alpha != no_slot; }
  // Index in counts::covered, invalid and opaque (alpha kinds only).
  constexpr std::size_t alpha_index(kind k) { return traits(k).alpha; }
  constexpr std::string_view name(kind k) { return traits(k).name; }
  constexpr std::optional<kind> kind_named(std::string_view text) {
    for (std::size_t i = 0; i != kinds.size(); ++i)
      if (kinds[i].name == text) return kind(i);
    return std::nullopt;
  }
  // The kind that decides as source, none for 0, 6, 8 and unknown sources.
  constexpr std::optional<kind> kind_of_source(std::uint32_t source) {
    for (std::size_t i = 0; source && i != kinds.size(); ++i)
      if (kinds[i].source == source) return kind(i);
    return std::nullopt;
  }
  // Candidate bits of the kinds that pass pred.
  template <class Pred> constexpr std::uint32_t bits_where(Pred pred) {
    std::uint32_t bits = 0u;
    for (std::size_t i = 0; i != kinds.size(); ++i)
      if (pred(kind(i))) bits |= kinds[i].bit;
    return bits;
  }
  inline constexpr std::uint32_t alpha_bits = bits_where(alpha_kind);
  inline constexpr std::uint32_t declared_alpha_bits = bits_where([](kind k) { return alpha_kind(k) && declared(k); });
  inline constexpr std::uint32_t inferred_alpha_bits = alpha_bits & ~declared_alpha_bits;
  // Every candidate bit; candidate::exact marks the HUD-less pair, not a candidate.
  inline constexpr std::uint32_t candidate_bits = alpha_bits | candidate::hudless;
  static_assert(alpha_bits == 0x4fu && declared_alpha_bits == (candidate::ui_alpha | candidate::ui_color) &&
    inferred_alpha_bits == 0x4cu && candidate_bits == 0x5fu);
  static_assert(bit(kind::ui_layer) == 0x40u && source_id(kind::ui_layer) == 10u && declared(kind::hudless) &&
    !declared(kind::ui_layer) && alpha_index(kind::current) == 4 && kind_named("ui_color") == kind::ui_color);
  static_assert(bit(kind::hudless) == 0x10u && source_id(kind::hudless) == 5u && !bit(kind::pre_ui) && !source_id(kind::pre_ui) &&
    !alpha_kind(kind::pre_ui) && !alpha_kind(kind::hudless) && !declared(kind::pre_ui) && kind_named("pre_ui") == kind::pre_ui &&
    std::size_t(kind::pre_ui) == draw_order.size() && kinds.size() == draw_order.size() + 1);
  static_assert(kind_of_source(3u) == kind::backbuffer && kind_of_source(10u) == kind::ui_layer && !kind_of_source(0u) &&
    !kind_of_source(6u) && !kind_of_source(8u));
  static_assert([] {
    // Every candidate kind is drawn once; the alpha slots are 0-4 once each.
    std::uint32_t drawn = 0u, slots = 0u;
    for (const auto k : draw_order) drawn |= bit(k);
    for (const auto &t : kinds)
      if (t.alpha != no_slot) slots |= 1u << t.alpha;
    return drawn == candidate_bits && slots == 0x1fu;
  }());

  // The first candidate of a bit set in draw order, zero when none.
  constexpr std::uint32_t first_in_draw_order(std::uint32_t bits) {
    for (const auto k : draw_order)
      if (bits & bit(k)) return bit(k);
    return 0u;
  }
  // The kind name of one candidate bit (a refused candidate), "none" for zero
  // or anything else.
  constexpr std::string_view candidate_name(std::uint32_t candidate_bit) {
    for (const auto k : draw_order)
      if (candidate_bit == bit(k)) return name(k);
    return "none";
  }
  static_assert(first_in_draw_order(0x5cu) == 0x40u && first_in_draw_order(0x1cu) == 0x4u && !first_in_draw_order(0x20u) &&
    candidate_name(0x40u) == "ui_layer" && candidate_name(0u) == "none" && candidate_name(0x3u) == "none");

  // A2: the kinds the one-way test judges, every alpha kind but the
  // one-frame-late layer copy (E2), in the order of counts::strong and
  // counts::contradicted (decision texels 8 and 9 .x, texel 11 .z and .w,
  // then texels 8 and 9 .y and .z). A declared tag captured in another tag batch than the
  // exact pair (per_frame_unaligned_shift) counts no strong pixel on that
  // frame, so it is not judged there.
  inline constexpr std::array<kind, 4> judged_kinds{kind::ui_alpha, kind::ui_color, kind::backbuffer, kind::current};
  constexpr bool judged(kind k) { return traits(k).judged != no_slot; }
  // Index in judged_kinds order (judged kinds only).
  constexpr std::size_t judged_index(kind k) { return traits(k).judged; }
  static_assert([] {
    std::size_t count = 0;
    for (std::size_t i = 0; i != kinds.size(); ++i) count += judged(kind(i));
    for (std::size_t i = 0; i != judged_kinds.size(); ++i)
      if (judged_index(judged_kinds[i]) != i || !alpha_kind(judged_kinds[i])) return false;
    return count == judged_kinds.size() && !judged(kind::ui_layer);
  }());
  // A2 judge (a): an exact change set, valid this frame (V2), partial or full;
  // acceptance is not required. offered and valid_bits in candidate bits.
  constexpr bool exact_judge(std::uint32_t offered, std::uint32_t valid_bits) {
    return (offered & (candidate::hudless | candidate::exact)) == (candidate::hudless | candidate::exact) &&
      (valid_bits & candidate::hudless) != 0u;
  }
  // A2, the one-way lit-pixel disagreement: at least a tenth of a judged
  // source's strong pixels (alpha of at least 1/2) lie where the exact
  // HUD-less image is lit and unchanged against both the pair's colour and
  // the presented frame. Dims and tints over dark or changed pixels never
  // meet it, nor does real UI, which changes the pixels it covers (UI
  // composited after the tagged Backbuffer changes the presented frame); an
  // opaque final image read as UI alpha does.
  constexpr bool one_way_contradicted(std::uint32_t strong, std::uint32_t contradicted) {
    return strong && std::uint64_t(contradicted) * 10u >= strong;
  }
  // A2 judge (b): a declared alpha's coverage and an inferred alpha's differ
  // by at least a tenth of the frame.
  constexpr bool coverage_disagrees(std::uint32_t declared_covered, std::uint32_t inferred_covered, std::uint32_t pixels) {
    const std::uint64_t difference = declared_covered > inferred_covered ? declared_covered - inferred_covered :
      inferred_covered - declared_covered;
    return pixels && difference * 10u >= pixels;
  }
  static_assert(exact_judge(0x34u, 0x14u) && !exact_judge(0x14u, 0x14u) && !exact_judge(0x34u, 0x4u) &&
    one_way_contradicted(1000u, 100u) && !one_way_contradicted(1000u, 99u) && !one_way_contradicted(0u, 0u) &&
    coverage_disagrees(0u, 100u, 1000u) && !coverage_disagrees(150u, 51u, 1000u) && !coverage_disagrees(0u, 0u, 0u));

  // One detection's counts as the reduce sums them (decision texels 0-4 and
  // 7-11).
  struct counts {
    std::uint32_t pixels{};
    // Alpha kinds in alpha_index order: UIAlpha, UI color tag, UI layer,
    // Backbuffer, current.
    std::array<std::uint32_t, 5> covered{}, invalid{};
    // Pixels with alpha of at least 254/255, in alpha_index order too.
    std::array<std::uint32_t, 5> opaque{};
    // The HUD-less pair: changed, unchanged (within half the threshold) and
    // non-finite pixels, lit HUD-less pixels, tiles at least 99% matching.
    std::uint32_t changed{}, unchanged{}, nonfinite{}, lit{}, matching_tiles{};
    // A2, in judged_kinds order: pixels with alpha of at least 1/2, and those
    // of them where an offered exact pair's HUD-less image is lit and
    // unchanged against both the pair's colour and the presented colour.
    // The tiles pass counts them on sample frames with an exact
    // pair only (per_frame_sample); they are zero otherwise.
    std::array<std::uint32_t, 4> strong{}, contradicted{};
    // Texel 11 (revision 4): the offscreen UI layer against the presented
    // frame at 8 times their pair threshold: matching pixels and lit layer
    // pixels. No decision reads them; the acceptance ledger proves the layer
    // from them.
    std::uint32_t pre_ui_match{}, pre_ui_lit{};
  };
  // The one decoder of the current revision's decision words (texel t,
  // component c is word 4 t + c): the shipped ui_temporal decode and the CPU
  // oracle both read through it. Fewer than 4 decision_texels words give no counts.
  inline counts counts_from_words(const std::uint32_t *words, std::size_t n) {
    namespace word = ui_detection::decision_word;
    counts c;
    if (n < 4u * ui_detection::decision_texels) return c;
    c.pixels = words[word::pixels];
    c.matching_tiles = words[word::matching_tiles];
    c.changed = words[word::hudless_changed];
    c.unchanged = words[word::hudless_unchanged];
    c.nonfinite = words[word::hudless_invalid];
    c.lit = words[word::hudless_lit];
    c.covered = {words[word::alpha_covered], words[word::alpha_covered + 1], words[word::layer_covered],
      words[word::alpha_covered + 2], words[word::alpha_covered + 3]};
    c.invalid = {words[word::alpha_invalid], words[word::alpha_invalid + 1], words[word::layer_invalid],
      words[word::alpha_invalid + 2], words[word::alpha_invalid + 3]};
    c.opaque = {words[word::alpha_opaque], words[word::alpha_opaque + 1], words[word::layer_opaque],
      words[word::opaque_backbuffer], words[word::opaque_current]};
    c.strong = {words[word::strong_ui_alpha], words[word::strong_ui_color], words[word::strong_backbuffer],
      words[word::strong_current]};
    c.contradicted = {words[word::contradicted_ui_alpha], words[word::contradicted_ui_color],
      words[word::contradicted_backbuffer], words[word::contradicted_current]};
    c.pre_ui_match = words[word::pre_ui_match];
    c.pre_ui_lit = words[word::pre_ui_image_lit];
    return c;
  }
  // H1: opaque-full, alpha of at least 254/255 on at least
  // scene::opaque_percent (99%) of the pixels.
  constexpr bool opaque_full(std::uint32_t opaque, std::uint32_t pixels) {
    return pixels && opaque * 100u >= pixels * ui_detection::scene::opaque_percent;
  }
  // H1 (d): the pre-UI scene image of an offer, whose claim the reduce
  // computes: the HUD-less image when one is offered, else the offscreen UI
  // layer's colour (ui_detection::pre_ui_image).
  constexpr std::uint32_t pre_ui_image_of(std::uint32_t offered) {
    return (offered & candidate::hudless) ? ui_detection::pre_ui_image::hudless :
      (offered & candidate::layer) ? ui_detection::pre_ui_image::layer : ui_detection::pre_ui_image::none;
  }
  static_assert(opaque_full(99u, 100u) && !opaque_full(98u, 100u) && !opaque_full(0u, 0u) && pre_ui_image_of(0x50u) == 1u &&
    pre_ui_image_of(0x48u) == 2u && pre_ui_image_of(0x2fu) == 0u);

  // V1: at most 1% invalid pixels (non-finite, outside [0, 1], or, for the
  // layer, beyond the premultiplied bound), whether or not accepted.
  constexpr bool alpha_valid(std::uint32_t invalid, std::uint32_t pixels) { return invalid * 100u <= pixels; }
  // Some coverage but less than 90% of the frame; full is 90% or more.
  constexpr bool selective(std::uint32_t covered, std::uint32_t pixels) { return covered && covered * 10u < pixels * 9u; }
  constexpr bool full(std::uint32_t covered, std::uint32_t pixels) { return covered * 10u >= pixels * 9u; }
  // H1 (d), fix 1: a sample proving an offscreen layer without alpha the
  // pre-UI scene image. Its colour equals the presented frame (8 times the
  // pair threshold) on a full share of the pixels (full: 90%) while it is lit
  // on at least half of them, as change_set_full requires of a HUD-less image
  // (a black image is no scene: a transparent black UI layer equals a black
  // presented frame everywhere). The caller also requires a layer without
  // coverage.
  constexpr bool pre_ui_match(std::uint32_t matched, std::uint32_t lit, std::uint32_t pixels) {
    return pixels && full(matched, pixels) && lit * 2u >= pixels;
  }
  static_assert(pre_ui_match(90u, 50u, 100u) && !pre_ui_match(89u, 100u, 100u) && !pre_ui_match(100u, 49u, 100u) &&
    !pre_ui_match(0u, 0u, 0u));
  // A scene image in an offscreen layer (A1: it earns nothing; A2: it does not
  // bring back a layer that was set aside): its colour without coverage
  // outnumbers its opaque pixels. That is V1's comparison of the pixels beyond
  // the premultiplied bound with the opaque ones, without V1's allowance of 1%
  // of the frame (which keeps a decision through an additive glow beside the
  // UI). lit is the layer's lit pixels (texel 11: colour above 8 times its
  // own encoding's step, .005 for a float layer, else 2/255, more than the
  // 4/255 the bound allows at zero alpha), so a lit pixel within the bound is
  // covered, and at least lit - covered pixels lie beyond it (or, in a float
  // layer, carry negative colour or alpha out of range: no UI either). A
  // sample that passes V1's comparison passes this one, which refuses only
  // what the allowance admitted, such as near-black frames of a scene image
  // in the cleared target (Battlefield 6: 5 covered pixels, 538 lit, none
  // opaque). lit is the layer's own, so this holds for a layer that is not
  // comparable with the presented colour too (an *_SRGB view over a UNORM
  // swap chain, a float layer under PQ); it was zero there before 10-23.
  constexpr bool layer_uncovered_color(std::uint32_t lit, std::uint32_t covered, std::uint32_t opaque) {
    return lit > covered && lit - covered > opaque;
  }
  static_assert(layer_uncovered_color(538u, 5u, 0u) && !layer_uncovered_color(6220800u, 6220800u, 6220800u) &&
    !layer_uncovered_color(258050u, 418673u, 70995u) && !layer_uncovered_color(0u, 5u, 0u) &&
    !layer_uncovered_color(47u, 27u, 20u) && layer_uncovered_color(48u, 27u, 20u));
  // V2, a partial change set: changed pixels within broad unchanged scene
  // evidence in clean tiles (decides as source 5).
  constexpr bool change_set_selective(const counts &c) {
    return !c.nonfinite && c.changed && c.changed * 4u < c.pixels && c.unchanged * 100u >= c.pixels * 75u &&
      c.matching_tiles >= 128u;
  }
  // V2, a full change set: an exact pair changed nearly everywhere while the
  // HUD-less image is lit (decides as source 6).
  constexpr bool change_set_full(const counts &c, bool exact) {
    return exact && !c.nonfinite && c.changed * 100u >= c.pixels * 98u && c.lit * 2u >= c.pixels;
  }
  // V2, an empty change set (revision 8): a lit HUD-less image (as for a full
  // set) that no pixel of the pair changed, in clean tiles, exact or not: the
  // change-set analogue of alpha coverage 0, no UI on screen. It is valid, so
  // an accepted pair decides it as an empty mask of its own (source 5,
  // covered 0) instead of reusing the previous decision under T1, it runs a
  // restored pair's reconfirm clock (A3), and an exact one judges (A2). It
  // is not selective, so it earns nothing (A1). A black HUD-less image is no
  // scene, as for a full set.
  constexpr bool change_set_empty(const counts &c) {
    return c.pixels && !c.nonfinite && !c.changed && c.lit * 2u >= c.pixels && c.matching_tiles >= 128u;
  }
  static_assert([] {
    counts c;
    c.pixels = 100u; c.lit = 50u; c.matching_tiles = 128u;
    const bool empty = change_set_empty(c) && !change_set_selective(c) && !change_set_full(c, true);
    c.lit = 49u;
    const bool dark = !change_set_empty(c);
    c.lit = 50u; c.matching_tiles = 127u;
    const bool noisy = !change_set_empty(c);
    c.matching_tiles = 128u; c.changed = 1u;
    const bool changed = !change_set_empty(c);
    return empty && dark && noisy && changed;
  }());

  // T1: the GPU hold store of the last real detection (ui_detection::hold):
  // whether it decided on its own (own) or not (spent), and the decision it
  // applied. Default: none, as with nothing bound at u5.
  struct hold_state {
    std::uint32_t state{}, source{}, covered{};
  };

  struct decision {
    // The applied decision: the frame's own, or under the T1 grace (reused)
    // the previous real frame's from the hold store.
    std::uint32_t source{}, covered{};
    // The frame's own decision (S1).
    std::uint32_t own_source{}, own_covered{};
    // Offered candidates that passed V1/V2 this frame, in candidate-bit positions.
    std::uint32_t valid_bits{};
    // The own decision's reason when it decided no source (F1).
    std::size_t none_reason = ui_no_mask::other;
    // The own decision's refused candidate bit (F1): the first candidate in
    // draw order matching none_reason; zero when it decided or none matches.
    std::uint32_t refused{};
    // Decision word frame_reason: none_reason, or frame_reason_decided when
    // the own decision decided a source.
    std::uint32_t frame_reason{};
    // Judged kinds (UIAlpha, UI color tag, Backbuffer, current; offered and
    // V1-valid) that a valid exact pair contradicts in the one-way test this
    // frame (A2).
    std::uint32_t contradicted_bits{};
    // T1: the frame had no decision of its own and applied the held decision
    // (the previous real frame's own, or across HUD-less re-offers the one
    // they hold).
    bool reused{};
    // The hold store this detection leaves: what it writes, or, for a
    // re-offer without a decision of its own, the previous store unchanged.
    hold_state next{};
    // Counter words (game3d_ui_counters.h). full_alpha is of the applied
    // decision, the others of the own decision.
    bool inexact_difference{}, contradicted{}, full_alpha{};
    // H1: the raw informative full claims before refutation (candidate bits |
    // ui_detection::claim_pre_ui), the S1 winner's source, and whether H1
    // overrode it with source 8.
    std::uint32_t claims{}, s1_source{};
    bool h1{};
  };
  // Decision word h1 of a decision (texel 10 .w).
  constexpr std::uint32_t h1_word(const decision &d) { return d.s1_source | (d.h1 ? ui_detection::h1_applied : 0u); }
  // Decision word frame_reason of a decision (texel 9 .w).
  constexpr std::uint32_t frame_reason_word(const decision &d) {
    return d.frame_reason | (d.reused ? ui_detection::frame_reason_reused : 0u);
  }
  // The frame reason's name: a ui_no_mask name, or "decided".
  inline std::string_view frame_reason_name(std::uint32_t word) {
    const auto reason = word & ui_detection::frame_reason_reason_mask;
    if (reason == ui_detection::frame_reason_decided) return "decided";
    return reason < ui_no_mask::count ? ui_no_mask::names[reason] : std::string_view("other");
  }

  // S1: among offered, accepted and valid candidates the first in draw order
  // decides, at any coverage (P1). An unaccepted or invalid candidate never
  // blocks another, except that an offered, accepted declared alpha (UIAlpha
  // or the UI color tag) keeps inferred alpha from deciding even while it is
  // invalid itself. A change set decides as source 5 when partial or empty
  // (covered 0) and as 6 when full from an exact pair.
  // H1 (M5): some valid candidate makes an informative full claim: (a) an
  // alpha S1 may select (eligible: accepted, and not an inferred alpha the
  // declared-alpha block keeps out) that is opaque-full, (b) the offscreen
  // UI layer, a target
  // proven cleared to transparent, V1-valid and opaque-full whether accepted
  // or not, (c) an exact full change set whether accepted or not, or (d) a
  // pre-UI scene image (claim_pre_ui): the HUD-less image changed on at least
  // 90% of pixels, or else an offered layer without coverage (alpha zero on
  // every pixel) whose signature the acceptance ledger proved the pre-UI
  // scene image by pixels (per_frame_pre_ui_proven, fix 1). An unaccepted
  // UIAlpha, UI color tag, Backbuffer or current alpha is never informative,
  // nor is an accepted inferred one the block keeps out. A claim acts unless
  // the CPU refuted its signature (per_frame_refuted_mask), and (d) only
  // while the CPU's held samples read the pre-UI image visible
  // (per_frame_pre_ui_visible). While the
  // CPU holds a hidden verdict (per_frame_scene_hidden), whether or not the
  // depth is this frame's, an acting claim shows the frame flat as source 8, whatever
  // S1 selected (selection revision 10: a winner already flat everywhere is
  // relabelled 8 too, since UI pins at weight 1 either way, P1).
  // T1: a real frame that decided no source while an accepted candidate is
  // missing (per_frame_accepted_missing) or offered but invalid has no
  // decision of its own; it applies the previous real frame's own decision
  // once (reused), unless per_frame_hold_reset says there is none, and then
  // no mask. A re-offered HUD-less snapshot without a decision of its own
  // (per_frame_reoffer, revision 10: the same inexact snapshot as the render
  // before, which a generated or mispaired Present fails) leaves the store
  // as it is, so it reuses the held decision for as long as the snapshot is
  // re-offered: the previous own decision, or the one an earlier frame of
  // the same snapshot reused. previous is the hold store as the last
  // detection left it.
  inline decision decide(const counts &c, std::uint32_t offered, std::uint32_t accepted, std::uint32_t flags,
      const hold_state &previous = {}) {
    decision d;
    const std::uint32_t pixels = c.pixels;
    std::uint32_t valid = 0u, selective_bits = 0u;
    for (const auto k : draw_order) {
      if (!alpha_kind(k)) continue;
      const auto i = alpha_index(k);
      if (alpha_valid(c.invalid[i], pixels)) valid |= bit(k);
      if (selective(c.covered[i], pixels)) selective_bits |= bit(k);
    }
    const bool partial_set = change_set_selective(c), full_set = change_set_full(c, (offered & candidate::exact) != 0u);
    const bool empty_set = change_set_empty(c);
    if (partial_set || full_set || empty_set) valid |= candidate::hudless;
    if (partial_set) selective_bits |= candidate::hudless;
    valid &= offered & candidate_bits;
    d.valid_bits = valid;
    const bool block = (offered & accepted & declared_alpha_bits) != 0u;
    const std::uint32_t eligible = offered & accepted & valid & (block ? ~inferred_alpha_bits : ~0u);
    std::uint32_t source = 0u, covered = 0u, winner_bit = 0u;
    for (const auto k : draw_order) {
      if (!alpha_kind(k) || !(eligible & bit(k))) continue;
      source = source_id(k);
      covered = c.covered[alpha_index(k)];
      winner_bit = bit(k);
      break;
    }
    if (!source && (eligible & candidate::hudless)) {
      if (full_set) {
        source = 6u;
        covered = pixels;
      } else {
        // A partial set, or an empty one (covered 0).
        source = 5u;
        covered = c.changed;
      }
    }
    // H1: the informative full claims of this frame, (a)-(d) above.
    const std::uint32_t s1_source = source;
    std::uint32_t claims = 0u;
    for (const auto k : draw_order) {
      if (!alpha_kind(k) || !(valid & bit(k)) || !opaque_full(c.opaque[alpha_index(k)], pixels)) continue;
      if ((eligible & bit(k)) || k == kind::ui_layer) claims |= bit(k);
    }
    if (full_set && (valid & candidate::hudless)) claims |= candidate::hudless;
    const std::uint32_t image = pre_ui_image_of(offered);
    if (pixels && ((image == ui_detection::pre_ui_image::hudless &&
                     c.changed * 100u >= pixels * ui_detection::scene::hudless_changed_percent) ||
                    (image == ui_detection::pre_ui_image::layer && !c.covered[alpha_index(kind::ui_layer)] &&
                      (flags & ui_detection::per_frame_pre_ui_proven))))
      claims |= ui_detection::claim_pre_ui;
    const std::uint32_t refuted = (flags >> ui_detection::per_frame_refuted_shift) & candidate_bits;
    const std::uint32_t acting = (claims & candidate_bits & ~refuted) |
      ((flags & ui_detection::per_frame_pre_ui_visible) ? (claims & ui_detection::claim_pre_ui) : 0u);
    // The held verdict is the guard's, measured only on samples with current
    // depth, so reused depth (a generated Present, a late capture) keeps it.
    const bool h1 = acting && (flags & ui_detection::per_frame_scene_hidden);
    if (h1) {
      source = 8u;
      covered = pixels;
    }
    d.claims = claims;
    d.s1_source = s1_source;
    d.h1 = h1;
    const std::uint32_t unaccepted = offered & ~accepted;
    // F1: the reason, in priority order, and the refused candidate it names.
    // An acting claim that H1 did not apply (no held hidden verdict) refuses
    // its first claimant in draw order, and
    // the pre-UI image alone its image (HUD-less when offered, else the layer).
    if (!source) {
      if (acting) {
        d.none_reason = ui_no_mask::gate_no_hold;
        d.refused = first_in_draw_order(acting & candidate_bits);
        if (!d.refused) d.refused = (offered & candidate::hudless) ? candidate::hudless : candidate::layer;
      } else if (block && (offered & accepted & valid & inferred_alpha_bits)) {
        d.none_reason = ui_no_mask::presented_blocked;
        d.refused = first_in_draw_order(offered & accepted & valid & inferred_alpha_bits);
      } else if (offered & accepted & alpha_bits & ~valid) {
        d.none_reason = ui_no_mask::trusted_invalid;
        d.refused = first_in_draw_order(offered & accepted & alpha_bits & ~valid);
      } else if ((offered & candidate::layer) && !(valid & candidate::layer)) {
        d.none_reason = ui_no_mask::layer_aside;
        d.refused = candidate::layer;
      } else if (unaccepted & valid & selective_bits) {
        d.none_reason = ui_no_mask::unaccepted;
        d.refused = first_in_draw_order(unaccepted & valid & selective_bits);
      } else if (offered & candidate::hudless) {
        d.none_reason = ui_no_mask::difference_failed;
        d.refused = candidate::hudless;
      } else if (unaccepted & valid & alpha_bits & ~selective_bits) {
        d.none_reason = ui_no_mask::ambiguous;
        d.refused = first_in_draw_order(unaccepted & valid & alpha_bits & ~selective_bits);
      } else {
        d.none_reason = !(offered & alpha_bits) ? ui_no_mask::no_candidate : ui_no_mask::other;
      }
    }
    d.frame_reason = source ? ui_detection::frame_reason_decided : std::uint32_t(d.none_reason);
    // A2: the judged kinds a valid exact pair contradicts this frame.
    if (exact_judge(offered, valid))
      for (std::size_t i = 0; i != judged_kinds.size(); ++i)
        if ((valid & bit(judged_kinds[i])) && one_way_contradicted(c.strong[i], c.contradicted[i]))
          d.contradicted_bits |= bit(judged_kinds[i]);
    // T1: no decision of its own, so the held decision: the previous real
    // frame's own once, or, across re-offers of one HUD-less snapshot, the
    // one the store holds; per_frame_hold_reset means there is none in this
    // chain.
    const bool no_own = !source && ((flags & ui_detection::per_frame_accepted_missing) ||
      (offered & accepted & candidate_bits & ~valid));
    const std::uint32_t prior = (flags & ui_detection::per_frame_hold_reset) ? ui_detection::hold::none : previous.state;
    const bool reoffer = (flags & ui_detection::per_frame_reoffer) && prior != ui_detection::hold::none;
    d.reused = no_own && (prior == ui_detection::hold::own || (reoffer && previous.source));
    d.own_source = source;
    d.own_covered = covered;
    d.source = d.reused ? previous.source : source;
    d.covered = d.reused ? previous.covered : covered;
    d.next = no_own && reoffer ? previous :
      hold_state{no_own ? ui_detection::hold::spent : ui_detection::hold::own, d.source, d.covered};
    // Counter words: the own decision's judgments, the applied decision's
    // whole-frame alpha. contradicted: the own decision is the S1 winner (not
    // overridden by H1), an accepted alpha that the one-way test contradicts.
    d.inexact_difference = source == 5u &&
      (offered & (candidate::hudless | candidate::exact)) == candidate::hudless;
    d.contradicted = !h1 && (accepted & d.contradicted_bits & winner_bit) != 0u;
    const bool alpha = (d.source >= 1u && d.source <= 4u) || d.source == ui_detection::source_layer;
    d.full_alpha = alpha && d.covered * 100u >= pixels * 99u;
    return d;
  }

  // The adds one detection frame makes to the GPU counter words: the applied
  // decision (detection frame, decided source, reused, whole-frame alpha,
  // depth), and the own decision's reason without a mask and judgments.
  inline std::array<std::uint32_t, ui_counter_word::count> counter_adds(const decision &d, std::uint32_t flags) {
    std::array<std::uint32_t, ui_counter_word::count> adds{};
    adds[ui_counter_word::detection_frames] = 1;
    if (const auto slot = decided_slot(d.source); slot < ui_counter_word::decided_count) adds[ui_counter_word::decided + slot] = 1;
    if (!d.source) adds[ui_counter_word::none + d.none_reason] = 1;
    adds[ui_counter_word::inexact_difference] = d.inexact_difference;
    adds[ui_counter_word::depth_not_current] = (flags & ui_detection::per_frame_depth_not_current) != 0u;
    adds[ui_counter_word::contradicted] = d.contradicted;
    adds[ui_counter_word::full_alpha] = d.full_alpha;
    adds[ui_counter_word::reused] = d.reused;
    return adds;
  }
  // S1's invariants, zero by construction and asserted by the selection
  // contract and sequence tests: no unaccepted inferred alpha decides, and no
  // inferred alpha decides while an accepted declared alpha is offered.
  // The inferred alpha candidate bit that decides as source, zero for any other source.
  constexpr std::uint32_t inferred_alpha_of(std::uint32_t source) {
    const auto k = kind_of_source(source);
    return k ? bit(*k) & inferred_alpha_bits : 0u;
  }
  constexpr bool untrusted_inferred(const decision &d, std::uint32_t accepted) {
    const std::uint32_t own = inferred_alpha_of(d.own_source);
    return own && !(accepted & own);
  }
  constexpr bool inferred_over_declared(const decision &d, std::uint32_t offered, std::uint32_t accepted) {
    return inferred_alpha_of(d.own_source) && (offered & accepted & declared_alpha_bits);
  }
  static_assert(inferred_alpha_of(3u) == candidate::backbuffer && inferred_alpha_of(10u) == candidate::layer &&
    !inferred_alpha_of(1u) && !inferred_alpha_of(5u) && !inferred_alpha_of(8u));

  // V2 comparability of two snapshots from their own encodings: the typed
  // DXGI format and the swapchain color space (1 sRGB, 2 scRGB, 3 PQ, 4 HLG).
  struct encoding {
    std::uint32_t format{}, color_space{};
  };
  namespace detail {
    enum class family : std::uint8_t { unknown, float_color, unorm, srgb_typed };
    struct format_class {
      family kind = family::unknown;
      std::uint32_t bits{}; // UNORM bits per colour channel; 0 for float.
      bool has_alpha{};
    };
    // The one classifier of UI colour formats: the capture gate
    // (ui_mask::supported_format: a HUD-less image any of them, Backbuffer and
    // UIColorAndAlpha only those with alpha) and pair comparability below.
    // Typed formats only: a typeless allocation resolves first
    // (depth_capture::auxiliary_snapshot_format), and every caller passes a
    // snapshot's or view's typed format.
    constexpr format_class classify(std::uint32_t dxgi) {
      switch (dxgi) {
        case 2: case 10: return {family::float_color, 0u, true}; // R32G32B32A32 and R16G16B16A16 FLOAT
        case 26: return {family::float_color, 0u, false};        // R11G11B10_FLOAT
        case 11: return {family::unorm, 16u, true};              // R16G16B16A16_UNORM
        case 24: return {family::unorm, 10u, true};              // R10G10B10A2_UNORM
        case 28: case 87: return {family::unorm, 8u, true};      // R8G8B8A8, B8G8R8A8 UNORM
        case 88: return {family::unorm, 8u, false};              // B8G8R8X8_UNORM
        case 29: case 91: return {family::srgb_typed, 8u, true}; // R8G8B8A8, B8G8R8A8 UNORM_SRGB
        case 93: return {family::srgb_typed, 8u, false};         // B8G8R8X8_UNORM_SRGB
        default: return {};
      }
    }
    constexpr bool classified(std::uint32_t dxgi) { return classify(dxgi).kind != family::unknown; }
    static_assert([] {
      std::uint32_t known = 0, alpha = 0;
      for (std::uint32_t f = 0; f <= 132; ++f) {
        known += classified(f);
        alpha += classified(f) && classify(f).has_alpha;
      }
      return known == 11 && alpha == 8 && !classified(1) && !classified(9) && !classified(23) && !classified(27) &&
        !classified(90) && !classified(92);
    }());
  }
  // The difference threshold for a pair, or none when the two encodings do
  // not share a transfer: float color is linear and comparable only under
  // scRGB (the shader's relative scRGB tolerance); non-sRGB UNORM carries the
  // swapchain's transfer; *_SRGB views decode and compare only with each
  // other. Two 10-bit UNORM images use 4/1023, any other UNORM pair the
  // coarser 2/255, mixed 8/10-bit included.
  inline std::optional<float> comparable(encoding a, encoding b) {
    const auto x = detail::classify(a.format), y = detail::classify(b.format);
    if (a.color_space != b.color_space || a.color_space < 1u || a.color_space > 4u ||
        x.kind == detail::family::unknown || y.kind == detail::family::unknown || x.kind != y.kind)
      return std::nullopt;
    if (x.kind == detail::family::float_color) return a.color_space == 2u ? std::optional<float>(.005f) : std::nullopt;
    return x.bits == 10u && y.bits == 10u ? 4.f / 1023.f : 2.f / 255.f;
  }

  // A1: the acceptance key of one source, "<kind>:<dxgi decimal>:<space>".
  // FG mode is not part of it. The ledger-only kind pre_ui keys a layer
  // signature's pre-UI proof (pre_ui_key).
  inline constexpr std::array<std::string_view, 5> color_space_names{"unknown", "srgb", "scrgb", "pq", "hlg"};
  struct signature {
    kind source_kind{};
    std::uint32_t format{}, color_space{};

    std::string key() const {
      const auto space = color_space < color_space_names.size() ? color_space_names[color_space] : color_space_names[0];
      return std::string(name(source_kind)) + ':' + std::to_string(format) + ':' + std::string(space);
    }
    // A key as key() writes it, surrounding blanks ignored; anything else, a
    // legacy integer bitmask included, is none.
    static std::optional<signature> parse(std::string_view text) {
      while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
      while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
      const auto first = text.find(':'), second = first == std::string_view::npos ? first : text.find(':', first + 1);
      if (second == std::string_view::npos || text.find(':', second + 1) != std::string_view::npos) return std::nullopt;
      const auto source = kind_named(text.substr(0, first));
      const auto number = text.substr(first + 1, second - first - 1), space = text.substr(second + 1);
      if (!source || number.empty() || number.size() > 9) return std::nullopt;
      signature result{*source, 0u, 0u};
      for (const char digit : number) {
        if (digit < '0' || digit > '9') return std::nullopt;
        result.format = result.format * 10u + std::uint32_t(digit - '0');
      }
      for (std::size_t i = 0; i != color_space_names.size(); ++i)
        if (color_space_names[i] == space) {
          result.color_space = std::uint32_t(i);
          return result;
        }
      return std::nullopt;
    }
    friend bool operator==(const signature &a, const signature &b) {
      return a.source_kind == b.source_kind && a.format == b.format && a.color_space == b.color_space;
    }
    friend bool operator!=(const signature &a, const signature &b) { return !(a == b); }
    friend bool operator<(const signature &a, const signature &b) {
      return std::tie(a.source_kind, a.format, a.color_space) < std::tie(b.source_kind, b.format, b.color_space);
    }
  };
  // H1 (d), fix 1: the ledger key of a layer signature's pre-UI proof,
  // "pre_ui:<layer format>:<space>": another format or colour space is
  // another key.
  constexpr signature pre_ui_key(const signature &layer) { return {kind::pre_ui, layer.format, layer.color_space}; }
  static_assert(pre_ui_key({kind::ui_layer, 87u, 1u}).source_kind == kind::pre_ui &&
    pre_ui_key({kind::ui_layer, 87u, 1u}).format == 87u && pre_ui_key({kind::ui_layer, 87u, 3u}).color_space == 3u);
}

