# SPDX-License-Identifier: GPL-3.0-only
"""Unit tests for game3d_log_report: python -m unittest tools/reshade/test_game3d_log_report.py"""

import contextlib
import io
import json
import os
import re
import sys
import unittest
from datetime import datetime
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game3d_log_report as report  # noqa: E402


def line(t, text, level='INFO'):
    return f'{t}:000 [ 1234] | {level:5} | {text}'


def output(t, published, fg, flat, fresh, missing, runtime='0x1', fading=0):
    return line(t, f'[Sunshine 3D] Sunshine SBS output: published={published} fg={fg} scene_flat={flat} '
                f'scene_fading={fading} published_fresh_depth={fresh} published_reused_depth=0 '
                f'published_depth_missing={missing} (unavailable={missing} reuse_after_gap=0 reuse_other_source=0) '
                f'runtime={runtime} generation=1; cumulative')


def hitch(step, ms, began=5000.0):
    """A 'Game 3D hitch' line's text (game3d_slow_step.h): the step, its length and when it began (QPC ms)."""
    return f'[Sunshine 3D] Sunshine Game 3D hitch: {step} took {ms} ms on the present thread (began {began} ms)'


def ui(t, source, covered, alpha, candidates, accepted, pixels=1000, hudless=(0, 0), layer=(0, 0), invalid=(0, 0, 0, 0),
       strong=(0, 0), contradicted=(0, 0), reason='decided', refused='none', reused=0, tiles=0, lit=0, scene=None,
       claims=0, h1=0, winner=None, pre_ui=('none', 0.0, 0), guard=(0, 0, 0, 0), ran=1, pre_ui_pixels=(0, 0),
       declared=((0, 0), (0, 0)), detection=None, availability=None, mode='auto', rendered=1, fg=0,
       runtime='0000000000000001'):
    """A 'Sunshine UI protection' line as exporter/ui_status.cpp writes it: candidate bits with the layer as 0x40,
    accepted candidates, the layer's (covered, invalid) pixels, the one-way counts of Backbuffer and current alpha
    (strong, contradicted), the own decision's reason, the refused candidate and the T1 reuse, the HUD-less counts with
    matching tiles and lit pixels, the hidden-scene evidence (scene: the presented frame's (d, verdict), or None for no
    measurement; the informative claims, the H1 word, the pre-UI image (image, d, valid), the scene guard (hidden,
    pre-UI, refuted, proven) and texel 11's (match, image lit)) and the declared alphas' one-way counts ((strong...),
    (contradicted...))."""
    detection = detection or ('detected' if source else 'no_usable_mask')
    availability = availability or ('detected' if source else 'quality_rejected')
    winner = source if winner is None else winner

    def joined(values):
        return '/'.join(str(v) for v in values)
    measured = (f'n=463 d={scene[0]:.3f} valid=1 ran={ran} verdict={scene[1]}' if scene else
                'n=0 d=0.000 valid=0 ran=0 verdict=none')
    image, pre_ui_d, pre_ui_valid = pre_ui
    return line(t, f'[Sunshine 3D] Sunshine UI protection: runtime={runtime} mode={mode} rendered={rendered} '
                f'mask_path=1 input=automatic_gpu_mask retained=1 fg={fg} fg_known=1 fg_enabled={fg} '
                f'input_state=input_seen detection={detection} selected=automatic source=automatic '
                f'source_availability={availability} '
                f'sampled_source={source} sampled_covered={covered} sampled_pixels={pixels} '
                f'sampled_candidates=0x{candidates:x} sampled_alpha_covered={joined(alpha)} '
                f'sampled_alpha_invalid={joined(invalid)} '
                f'accepted=0x{accepted:x} sampled_layer={{covered={layer[0]} invalid={layer[1]} opaque=0}} '
                f'sampled_one_way={{strong={joined(strong)} contradicted={joined(contradicted)}}} '
                f'sampled_reason={reason} sampled_refused={refused} sampled_reused={reused} '
                f'sampled_hudless={{changed={hudless[0]} unchanged={hudless[1]} invalid=0 matching_tiles={tiles} '
                f'lit={lit}}} sampled_alpha_opaque=0/0 sampled_inferred_opaque=0/{alpha[3]} '
                f'sampled_claims=0x{claims:x} sampled_h1={{applied={h1} winner={winner}}} '
                f'sampled_scene={{{measured}}} '
                f'sampled_pre_ui_scene={{image={image} n={463 if pre_ui_valid else 0} d={pre_ui_d:.3f} '
                f'valid={pre_ui_valid}}} scene_guard={{hidden={guard[0]} pre_ui={guard[1]} refuted={guard[2]} '
                f'proven={guard[3]}}} '
                f'sampled_pre_ui_pixels={{match={pre_ui_pixels[0]} image_lit={pre_ui_pixels[1]}}} '
                f'sampled_declared_one_way={{strong={joined(declared[0])} contradicted={joined(declared[1])}}} '
                'status_revision=1')


def accepted_now(t, value):
    return line(t, f'[Sunshine 3D] Sunshine UI protection: accepted UI sources are now {value}; remembered for later '
                'sessions of this game')


# The groups and keys of format_ui_counters (game3d_ui_counters.h), in its order.
COUNTER_GROUPS = (
    ('auto_frames', None), ('detection_frames', None),
    ('held', ('generated', 'none')), ('reused', None),
    ('inactive', ('no_candidates', 'size', 'unprepared')),
    ('decided', ('0', '1', '2', '3', '4', '5', '6', '8', '10')),
    ('none', ('layer_aside', 'trusted_invalid', 'presented_blocked', 'ambiguous', 'difference_failed',
              'gate_no_hold', 'no_candidate', 'other', 'unaccepted')),
    ('full', ('6', '8', 'depth_not_current')),
    ('full_d', ('hidden', 'ambiguous', 'visible', 'invalid')),
    ('scene', ('entered', 'released', 'refuted')),
    ('inexact_difference', None), ('contradicted', None), ('full_alpha', None),
    ('trust', ('earned', 'revoked_exact', 'revoked_declared', 'lapsed', 'restored', 'forgotten', 'uncovered_color')),
    ('samples', None), ('through_ms', None),
)


def counters(t, values, runtime='0000000000000001', groups=COUNTER_GROUPS):
    """A 'Sunshine UI counters' line; values maps 'key' or 'group.key' to a count, every other field is 0."""
    fields = []
    for key, inner in groups:
        if inner is None:
            fields.append(f'{key}={values.get(key, 0)}')
        else:
            fields.append(f'{key}={{' + ' '.join(f'{k}={values.get(f"{key}.{k}", 0)}' for k in inner) + '}')
    return line(t, f'[Sunshine 3D] Sunshine UI counters: runtime={runtime} ' + ' '.join(fields))


# 100 Auto frames: 80 detected (60 by the UI layer, 2 of them reused by the T1 grace, and 20 without a mask, all for
# an ambiguous channel), 15 held (12 generated Presents showing a real frame's decision, 3 without one) and 5 without
# a candidate, over 30 committed samples.
CLEAN_COUNTERS = {'auto_frames': 100, 'detection_frames': 80, 'held.generated': 12, 'held.none': 3, 'reused': 2,
                  'inactive.no_candidates': 5, 'decided.10': 60, 'decided.0': 20, 'none.ambiguous': 20,
                  'trust.earned': 1, 'samples': 30, 'through_ms': 3000}


BASE = [
    line('10:00:00', "Initializing crosire's ReShade version '6.8' loaded from 'D:\\G\\dxgi.dll' "
                     "into 'D:\\G\\game.exe' ..."),
    line('10:00:01', 'Registered add-on "Sunshine 3D" v0.0.0.0 using ReShade API version 20.'),
    line('10:00:02', '[Sunshine 3D] Sunshine Game 3D: add-on GPU renderer ready (no FX file required)'),
    line('10:00:02', '[Sunshine 3D] Sunshine SBS: generation 1, 7680x2160 full SBS, DXGI 10, D3D12, scRGB '
                     '(source color 3)'),
    line('10:00:03', '[Sunshine 3D] Sunshine 3D Streamline scale: ready; viewport=0 encoding=device'),
    line('10:00:04', '[Sunshine 3D] Sunshine list lifecycle: admissions covered=900 (states observed=900 declared=0) '
                     'not_open={unknown=0 closed=0 pass=0}'),
    output('10:00:05', 100, 0, 0, 100, 0),
    output('10:00:10', 400, 0, 0, 400, 0),
    output('10:00:15', 700, 0, 0, 700, 0),
]


def run(lines):
    session = report.parse(lines)
    return {c.name: c for c in report.evaluate(session)}


# Real lines of Clair Obscur: Expedition 33 (2026-10-22, generation 2, FG on at 4x): the game stopped tagging depth and
# its UI buffers together (they share one Streamline tag batch) and nearly stalled. Depth readiness was lost from
# 13:47:15.502 (Present 21830) to 17.373 (Present 21899), and the output counter lines around it count those 69
# Presents as published without depth, so they were packed flat; the UI lines read no UI source from 15.633 until
# detection resumed (logged at 18.376, held by the 1 s log gate). The second no-source line, written by the recovering
# Present, differs from the first only in its time and status_revision.
E33_DEPTH_LOSS = [
    '13:45:06:786 [19344] | INFO  | Registered add-on "Sunshine 3D" v0.0.0.0 using ReShade API version 20.',
    '13:47:05:005 [51480] | INFO  | [Sunshine 3D] Sunshine Game 3D: add-on GPU renderer ready (built off the present '
    'thread in 35 ms, longest step adaptive probe resources 9.5 ms; present-thread adoption 0.002 ms; 3840x2160, '
    'colour 1)',
    '13:47:09:062 [40860] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode=1 '
    'generated_frames=3 supported=1 success=1',
    '13:47:09:353 [40860] | INFO  | [Sunshine 3D] Sunshine SBS: generation 2, 7680x2160 full SBS, DXGI 24, D3D12, '
    'sRGB, protocol 4 (source color 1)',
    '13:47:14:412 [40860] | INFO  | [Sunshine 3D] Sunshine SBS output: published=1343 fg=1343 scene_flat=266 '
    'scene_fading=128 published_fresh_depth=336 published_reused_depth=1007 published_depth_missing=0 (unavailable=0 '
    'reuse_after_gap=0 reuse_other_source=0) runtime=0x2df57f5f5a0 generation=2 dropped=0 overwritten_unconsumed=898; '
    'cumulative Game 3D publications; scene_flat had depth but showed the colour frame; reused depth is bounded and '
    'does not advance calibration; unavailable reasons are in Sunshine depth readiness; dropped found no reusable '
    'export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
    '13:47:14:632 [40860] | INFO  | [Sunshine 3D] Sunshine UI protection: runtime=000002df57f5f5a0 mode=auto '
    'rendered=1 mask_path=1 input=automatic_gpu_mask retained=1 fg=1 fg_known=1 fg_enabled=1 input_state=input_seen '
    'detection=detected selected=automatic source=automatic source_availability=detected sampled_source=8 '
    'sampled_covered=8294400 sampled_pixels=8294400 sampled_candidates=0x14 sampled_alpha_covered=0/0/8294400/0 '
    'sampled_alpha_invalid=0/0/0/0 accepted=0x14 sampled_layer={covered=0 invalid=0 opaque=0} '
    'sampled_one_way={strong=0/0 contradicted=0/0} sampled_reason=decided sampled_refused=none sampled_reused=0 '
    'sampled_hudless={changed=7874482 unchanged=144608 invalid=0 matching_tiles=0 lit=1190451} '
    'sampled_alpha_opaque=0/0 sampled_inferred_opaque=8294382/0 sampled_claims=0x84 sampled_h1={applied=1 winner=3} '
    'sampled_scene={n=0 d=0.000 valid=0 ran=0 verdict=none} sampled_pre_ui_scene={image=none n=0 d=0.000 valid=0} '
    'scene_guard={hidden=1 pre_ui=1 refuted=0 proven=0} sampled_pre_ui_pixels={match=0 image_lit=0} '
    'sampled_declared_one_way={strong=0/0 contradicted=0/0} status_revision=4',
    '13:47:15:502 [40860] | INFO  | [Sunshine 3D] Sunshine depth readiness: lost reason=retained_depth_expired '
    'runtime=0x2df57f5f5a0 native_swapchain=0x2df4a8b7bf0 present=21830 unavailable_ms=0 suppressed_episodes=0; '
    'provider=Streamline prior_provider=Streamline selected=0 snapshot_ready=0 copied=0 output_reused=0 '
    'display=not_attempted selection=inactive_views status=stale failure=none capture=994596 sequence=90117 '
    'newest_sequence=90117 epoch=4 source=9223372036854775809 viewport=1 selection_tick_ms=59583578 source_age_ms=250 '
    'newest_view_age_ms=250 active_views=0 finished=1 success=1 submitted=1 invalid=0 capture_pending=0 '
    'capture_repeated=0 fence=30597 completed=30598 completion_valid=1 producer_retired=1; FG_query=3 FG_known=1 '
    'FG_enabled=1 FG_mode=1 FG_generated=3 FG_epoch=4 FG_viewport=1 require_FG=1 policy_epoch=4; prior_output_ready=1 '
    'prior_retained=1 prior_age_ms=250 prior_present=21814 prior_capture=994596 prior_sequence=90117 prior_epoch=4 '
    'prior_source=9223372036854775809 prior_viewport=1 prior_observation=4 current_observation=0 prior_feedback=6 '
    'current_feedback=0 prior_reset=0 current_reset=0 retained_clear=retained_depth_expired; source_action=invalidate '
    'source_reason=retained_depth_expired cache_reason=retained_depth_expired consumer=not_attempted '
    'consumer_loss=none cookie=0 slot_invalid=0',
    '13:47:15:633 [40860] | INFO  | [Sunshine 3D] Sunshine UI protection: runtime=000002df57f5f5a0 mode=auto '
    'rendered=1 mask_path=0 input=none retained=0 fg=1 fg_known=1 fg_enabled=1 input_state=not_observed '
    'detection=searching selected=automatic source=automatic source_availability=source_unavailable sampled_source=0 '
    'sampled_covered=0 sampled_pixels=0 sampled_candidates=0x0 sampled_alpha_covered=0/0/0/0 '
    'sampled_alpha_invalid=0/0/0/0 accepted=0x0 sampled_layer={covered=0 invalid=0 opaque=0} '
    'sampled_one_way={strong=0/0 contradicted=0/0} sampled_reason=decided sampled_refused=none sampled_reused=0 '
    'sampled_hudless={changed=0 unchanged=0 invalid=0 matching_tiles=0 lit=0} sampled_alpha_opaque=0/0 '
    'sampled_inferred_opaque=0/0 sampled_claims=0x0 sampled_h1={applied=0 winner=0} sampled_scene={n=0 d=0.000 '
    'valid=0 ran=0 verdict=none} sampled_pre_ui_scene={image=none n=0 d=0.000 valid=0} scene_guard={hidden=0 pre_ui=0 '
    'refuted=0 proven=0} sampled_pre_ui_pixels={match=0 image_lit=0} sampled_declared_one_way={strong=0/0 '
    'contradicted=0/0} status_revision=5',
    '13:47:17:373 [40860] | INFO  | [Sunshine 3D] Sunshine depth readiness: recovered reason=fresh_copy '
    'runtime=0x2df57f5f5a0 native_swapchain=0x2df4a8b7bf0 present=21899 unavailable_ms=1859 suppressed_episodes=0; '
    'provider=Streamline prior_provider=Streamline selected=1 snapshot_ready=1 copied=1 output_reused=0 display=ready '
    'selection=current_capture status=ready failure=none capture=995532 sequence=90124 newest_sequence=90124 epoch=4 '
    'source=9223372036854775809 viewport=1 selection_tick_ms=59585437 source_age_ms=141 newest_view_age_ms=141 '
    'active_views=1 finished=1 success=1 submitted=1 invalid=0 capture_pending=0 capture_repeated=0 fence=30599 '
    'completed=30599 completion_valid=1 producer_retired=1; FG_query=3 FG_known=1 FG_enabled=1 FG_mode=1 '
    'FG_generated=3 FG_epoch=4 FG_viewport=1 require_FG=1 policy_epoch=4; prior_output_ready=0 prior_retained=0 '
    'prior_age_ms=18446744073709551615 prior_present=0 prior_capture=0 prior_sequence=0 prior_epoch=0 prior_source=0 '
    'prior_viewport=0 prior_observation=0 current_observation=4 prior_feedback=0 current_feedback=6 prior_reset=0 '
    'current_reset=0 retained_clear=none; source_action=copy_fresh source_reason=fresh_copy_candidate '
    'cache_reason=none consumer=ready consumer_loss=none cookie=995421 slot_invalid=0',
    '13:47:18:376 [40860] | INFO  | [Sunshine 3D] Sunshine UI protection: runtime=000002df57f5f5a0 mode=auto '
    'rendered=1 mask_path=1 input=automatic_gpu_mask retained=1 fg=1 fg_known=1 fg_enabled=1 input_state=input_seen '
    'detection=detected selected=automatic source=automatic source_availability=detected sampled_source=3 '
    'sampled_covered=232 sampled_pixels=8294400 sampled_candidates=0x34 sampled_alpha_covered=0/0/232/0 '
    'sampled_alpha_invalid=0/0/0/0 accepted=0x14 sampled_layer={covered=0 invalid=0 opaque=0} '
    'sampled_one_way={strong=232/0 contradicted=0/0} sampled_reason=decided sampled_refused=none sampled_reused=0 '
    'sampled_hudless={changed=245 unchanged=8294138 invalid=0 matching_tiles=256 lit=8137908} '
    'sampled_alpha_opaque=0/0 sampled_inferred_opaque=0/0 sampled_claims=0x0 sampled_h1={applied=0 winner=3} '
    'sampled_scene={n=0 d=0.000 valid=0 ran=0 verdict=none} sampled_pre_ui_scene={image=none n=0 d=0.000 valid=0} '
    'scene_guard={hidden=0 pre_ui=0 refuted=0 proven=0} sampled_pre_ui_pixels={match=0 image_lit=0} '
    'sampled_declared_one_way={strong=0/0 contradicted=0/0} status_revision=7',
    '13:47:19:407 [40860] | INFO  | [Sunshine 3D] Sunshine SBS output: published=1983 fg=1983 scene_flat=270 '
    'scene_fading=197 published_fresh_depth=476 published_reused_depth=1438 published_depth_missing=69 '
    '(unavailable=69 reuse_after_gap=0 reuse_other_source=0) runtime=0x2df57f5f5a0 generation=2 dropped=0 '
    'overwritten_unconsumed=1202; cumulative Game 3D publications; scene_flat had depth but showed the colour frame; '
    'reused depth is bounded and does not advance calibration; unavailable reasons are in Sunshine depth readiness; '
    'dropped found no reusable export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
]
E33_DEPTH_LOSS.insert(-2, E33_DEPTH_LOSS[7].replace('13:47:15:633', '13:47:17:377')
                      .replace('status_revision=5', 'status_revision=6'))


# Real lines of E33 10-22 session B (14:35-14:37): the title screen into the first scene (NGX depth, no frame
# generation), the render-section hitch window, and the host's two upstream stalls.
E33B_TITLE = [
    '14:35:02:546 [44960] | INFO  | Registered add-on "Sunshine 3D" v0.0.0.0 using ReShade API version 20.',
    '14:35:09:015 [42172] | INFO  | [Sunshine 3D] Sunshine Game 3D: add-on GPU renderer ready (built off the present '
    'thread in 22 ms, longest step SunshineApplyUICS 4.5 ms; present-thread adoption 0.002 ms; 3840x2160, colour 1)',
    '14:35:09:246 [41592] | INFO  | [Sunshine 3D] Sunshine SBS: generation 1, 7680x2160 full SBS, DXGI 24, D3D12, '
    'sRGB, protocol 4 (source color 1)',
    '14:35:10:016 [41592] | INFO  | [Sunshine 3D] Sunshine 3D raw automation: calibrating; source=1; samples=0 '
    'stereo_scale=0 target_scale=0 t0=0 target_t0=0 reference_Q=0 normalization_L=7.67999971 reference_valid=0 '
    'plane_state=holding_stereo_controls; uncalibrated relative raw basis; depth_path=NGX feedback_revision=3',
    '14:35:14:233 [53312] | INFO  | [Sunshine 3D] Sunshine SBS output: published=1077 fg=0 scene_flat=1077 '
    'scene_fading=0 published_fresh_depth=964 published_reused_depth=113 published_depth_missing=0 (unavailable=0 '
    'reuse_after_gap=0 reuse_other_source=0) runtime=0x1ca461a32d0 generation=1 dropped=0 overwritten_unconsumed=644; '
    'cumulative Game 3D publications; scene_flat had depth but showed the colour frame; reused depth is bounded and '
    'does not advance calibration; unavailable reasons are in Sunshine depth readiness; dropped found no reusable '
    'export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
    '14:35:19:234 [53312] | INFO  | [Sunshine 3D] Sunshine SBS output: published=2253 fg=0 scene_flat=2253 '
    'scene_fading=0 published_fresh_depth=2056 published_reused_depth=197 published_depth_missing=0 (unavailable=0 '
    'reuse_after_gap=0 reuse_other_source=0) runtime=0x1ca461a32d0 generation=1 dropped=0 overwritten_unconsumed=1370; '
    'cumulative Game 3D publications; scene_flat had depth but showed the colour frame; reused depth is bounded and '
    'does not advance calibration; unavailable reasons are in Sunshine depth readiness; dropped found no reusable '
    'export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
    '14:35:24:236 [53312] | INFO  | [Sunshine 3D] Sunshine SBS output: published=3423 fg=0 scene_flat=3423 '
    'scene_fading=0 published_fresh_depth=3185 published_reused_depth=238 published_depth_missing=0 (unavailable=0 '
    'reuse_after_gap=0 reuse_other_source=0) runtime=0x1ca461a32d0 generation=1 dropped=0 overwritten_unconsumed=2089; '
    'cumulative Game 3D publications; scene_flat had depth but showed the colour frame; reused depth is bounded and '
    'does not advance calibration; unavailable reasons are in Sunshine depth readiness; dropped found no reusable '
    'export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
    '14:35:29:234 [53312] | INFO  | [Sunshine 3D] Sunshine SBS output: published=4579 fg=0 scene_flat=4579 '
    'scene_fading=0 published_fresh_depth=4278 published_reused_depth=301 published_depth_missing=0 (unavailable=0 '
    'reuse_after_gap=0 reuse_other_source=0) runtime=0x1ca461a32d0 generation=1 dropped=0 overwritten_unconsumed=2796; '
    'cumulative Game 3D publications; scene_flat had depth but showed the colour frame; reused depth is bounded and '
    'does not advance calibration; unavailable reasons are in Sunshine depth readiness; dropped found no reusable '
    'export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
    '14:35:30:766 [53312] | INFO  | [Sunshine 3D] Sunshine depth readiness: lost reason=retained_depth_expired '
    'runtime=0x1ca461a32d0 native_swapchain=0x1ca46818980 present=4919 unavailable_ms=0 suppressed_episodes=0; '
    'provider=NGX prior_provider=NGX selected=0 snapshot_ready=0 copied=0 output_reused=0 display=not_attempted '
    'selection=inactive_views status=stale failure=none capture=352847 sequence=4900 newest_sequence=4900 epoch=4 '
    'source=1 viewport=0 selection_tick_ms=62478828 source_age_ms=250 newest_view_age_ms=250 active_views=0 finished=1 '
    'success=1 submitted=1 invalid=0 capture_pending=0 capture_repeated=0 fence=4896 completed=4896 completion_valid=1 '
    'producer_retired=1; FG_query=3 FG_known=1 FG_enabled=0 FG_mode=0 FG_generated=1 FG_epoch=4 FG_viewport=1 '
    'require_FG=0 policy_epoch=0; prior_output_ready=1 prior_retained=1 prior_age_ms=250 prior_present=4901 '
    'prior_capture=352847 prior_sequence=4900 prior_epoch=4 prior_source=1 prior_viewport=0 prior_observation=0 '
    'current_observation=0 prior_feedback=3 current_feedback=0 prior_reset=0 current_reset=0 '
    'retained_clear=retained_depth_expired; source_action=invalidate source_reason=retained_depth_expired '
    'cache_reason=retained_depth_expired consumer=not_attempted consumer_loss=none cookie=0 slot_invalid=0',
    '14:35:30:768 [53312] | INFO  | [Sunshine 3D] Sunshine 3D raw automation: depth_unavailable; source=0; samples=0 '
    'stereo_scale=0 target_scale=0 t0=0 target_t0=0 reference_Q=0 normalization_L=7.67999971 reference_valid=0 '
    'plane_state=holding_stereo_controls; uncalibrated relative raw basis; depth_path=NGX feedback_revision=3',
    '14:35:31:598 [41592] | INFO  | [Sunshine 3D] Sunshine depth readiness: recovered reason=fresh_copy '
    'runtime=0x1ca461a32d0 native_swapchain=0x1ca46818980 present=5131 unavailable_ms=828 suppressed_episodes=0; '
    'provider=NGX prior_provider=NGX selected=1 snapshot_ready=1 copied=1 output_reused=0 display=ready '
    'selection=completed_snapshot status=ready failure=none capture=354848 sequence=4902 newest_sequence=4903 epoch=4 '
    'source=1 viewport=0 selection_tick_ms=62479656 source_age_ms=16 newest_view_age_ms=0 active_views=1 finished=1 '
    'success=1 submitted=1 invalid=0 capture_pending=0 capture_repeated=0 fence=4898 completed=4898 completion_valid=1 '
    'producer_retired=1; FG_query=3 FG_known=1 FG_enabled=0 FG_mode=0 FG_generated=1 FG_epoch=4 FG_viewport=1 '
    'require_FG=0 policy_epoch=0; prior_output_ready=0 prior_retained=0 prior_age_ms=18446744073709551615 '
    'prior_present=0 prior_capture=0 prior_sequence=0 prior_epoch=0 prior_source=0 prior_viewport=0 '
    'prior_observation=0 current_observation=0 prior_feedback=0 current_feedback=5 prior_reset=0 current_reset=1 '
    'retained_clear=none; source_action=copy_fresh source_reason=fresh_copy_candidate cache_reason=none consumer=ready '
    'consumer_loss=none cookie=354872 slot_invalid=0',
    '14:35:31:772 [41592] | INFO  | [Sunshine 3D] Sunshine 3D raw automation: calibrating; source=1; samples=1 '
    'stereo_scale=0 target_scale=0 t0=0 target_t0=0 reference_Q=0 normalization_L=7.67999971 reference_valid=0 '
    'plane_state=holding_stereo_controls; uncalibrated relative raw basis; depth_path=NGX feedback_revision=5',
    '14:35:32:770 [41592] | INFO  | [Sunshine 3D] Sunshine 3D raw automation: ready; source=1; samples=4 '
    'stereo_scale=1760.48376 target_scale=1736.10669 t0=0.00153324299 target_t0=0.0015611807 reference_Q=0.00442369096 '
    'normalization_L=7.67999971 reference_valid=1 plane_state=adjusting_stereo_controls; uncalibrated relative raw '
    'basis; depth_path=NGX feedback_revision=5',
    '14:35:34:238 [41592] | INFO  | [Sunshine 3D] Sunshine SBS output: published=5527 fg=0 scene_flat=5071 '
    'scene_fading=73 published_fresh_depth=4855 published_reused_depth=460 published_depth_missing=212 '
    '(unavailable=212 reuse_after_gap=0 reuse_other_source=0) runtime=0x1ca461a32d0 generation=1 dropped=0 '
    'overwritten_unconsumed=3306; cumulative Game 3D publications; scene_flat had depth but showed the colour frame; '
    'reused depth is bounded and does not advance calibration; unavailable reasons are in Sunshine depth readiness; '
    'dropped found no reusable export slot, overwritten_unconsumed replaced a ready slot the consumer never claimed',
]

E33B_RENDER_HITCH = [
    '14:36:23:771 [53312] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode=0 '
    'generated_frames=3 supported=1 success=1',
    '14:36:27:488 [41592] | INFO  | [Sunshine 3D] Sunshine Game 3D timing: presents=1031 cpu_ms={mean=0.205 '
    'max=47.306} cpu_worst_ms={setup=0.005 depth=0.055 ui=0.025 render=47.097 export=0.124} gpu_frames=0 gpu_ms '
    'mean/max={total=0.000/0.000 inputs=0.000/0.000 source=0.000/0.000 detection=0.000/0.000 linearize=0.000/0.000 '
    'candidate=0.000/0.000 vertical=0.000/0.000 horizontal=0.000/0.000 eyes=0.000/0.000 pack=0.000/0.000} '
    'gpu_profile=disabled dropped_fence_pending=0 dropped_unresolved=0 incomplete=0 ui_layer={copies=0 skipped=0 '
    'offers=0 presents_since_copy={mean=0.00 max=0} skip_gap_ms=0.0} window_ms=10000',
]

E33B_HOST_STALLS = [
    '[2026-10-22 14:35:09.251]: Info: ReShade SBS connected: process 46096, 7680x2160, sRGB SDR, protocol 4, '
    'generation 1.',
    '[2026-10-22 14:35:58.793]: Warning: NvEnc: frame 5931 exceeded the 100 ms completion wait; its input is still '
    "being produced, so the encoder's 250 ms budget starts when the input completes (2000 ms at most); "
    'input_producer=pending_at_99ms (upstream GPU delay)',
    '[2026-10-22 14:35:58.922]: Info: NvEnc: frame 5931 completed after soft timeout in 229 ms; '
    'input_producer=done_at_225ms (upstream GPU delay)',
    '[2026-10-22 14:36:30.622]: Warning: NvEnc: frame 8615 exceeded the 100 ms completion wait; its input is still '
    "being produced, so the encoder's 250 ms budget starts when the input completes (2000 ms at most); "
    'input_producer=pending_at_100ms (upstream GPU delay)',
    '[2026-10-22 14:36:30.863]: Info: NvEnc: frame 8615 completed after soft timeout in 341 ms; '
    'input_producer=done_at_341ms (upstream GPU delay)',
]


class ReadinessReport(unittest.TestCase):
    def test_clean_session_passes(self):
        checks = run(BASE + [ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2), line('10:00:20', 'Finished exiting.')])
        self.assertTrue(all(c.status in ('PASS', 'INFO') for c in checks.values()), checks)

    def test_display_scaling_warns(self):
        # Witcher 3 at 150% scaling on a 3840x2160 virtual display (2026-10-04): the add-on's line, a WARN check.
        text = ('[Sunshine 3D] Sunshine Game 3D: display scaling limits the game: it renders at 2560x1440 on a '
                '3840x2160 display because Windows display scaling is 150%; set scaling to 100% or this '
                "game's high-DPI override to Application")
        scaled = line('10:00:03', text, 'WARN')
        checks = run(BASE + [scaled])
        self.assertEqual(checks['Display scaling'].status, 'WARN')
        self.assertIn('2560x1440 on a 3840x2160 display', checks['Display scaling'].detail)
        self.assertIn('150%', checks['Display scaling'].detail)
        self.assertNotIn('Log warnings', checks)
        self.assertNotIn('Display scaling', run(BASE))

    def test_rejected_selective_ui_channel_warns(self):
        # Stellar Blade before the factor-two headroom: its real UI layer covered
        # 1.8% but pulsing markers made it invalid, so no mask protected the HUD.
        rejected = ui('10:00:12', 0, 0, (0, 0, 0, 1000), 0x48, 0x0, layer=(18, 15))
        checks = run(BASE + [rejected])
        self.assertEqual(checks['UI channel admission'].status, 'WARN')
        self.assertIn('UI layer 1.8% covered', checks['UI channel admission'].times[0])
        # A full-frame channel is ambiguous anyway, and another mask may decide.
        full = ui('10:00:12', 0, 0, (0, 1000, 0, 1000), 0xa, 0x0, invalid=(0, 5, 0, 0))
        decided = ui('10:00:12', 5, 30, (0, 18, 0, 1000), 0x1a, 0x0, invalid=(0, 5, 0, 0))
        self.assertEqual(run(BASE + [full, decided])['UI channel admission'].status, 'PASS')
        # Stellar Blade SDR: the cleared layer target held the scene image, colour without any alpha. That is no UI
        # layer, so admission rejected no UI; 'UI protection gaps' reports the unprotected time.
        colour_only = ui('10:00:12', 0, 0, (0, 0, 0, 1000), 0x48, 0x40, layer=(0, 600))
        self.assertEqual(run(BASE + [colour_only])['UI channel admission'].status, 'PASS')

    def test_ui_lines_read_the_layer_and_accepted_candidates(self):
        # The layer has its own candidate bit (0x40), counts and source (10), beside a tagged UI colour.
        layer = ui('10:00:12', 10, 5, (0, 1000, 0, 0), 0x46, 0x40, layer=(5, 0))
        sample = report.parse(BASE + [layer]).ui[0]
        self.assertEqual((sample.source, sample.alpha, sample.accepted), (10, (0, 1000, 0, 0, 5), 0x40))
        self.assertTrue(all(c.status in ('PASS', 'INFO') for c in run(BASE + [layer]).values()))
        # Inferred alpha beside an accepted declared alpha fails (S1); beside an accepted layer it may decide.
        self.assertEqual(run(BASE + [ui('10:00:12', 10, 5, (0, 2, 0, 0), 0x42, 0x42, layer=(5, 0))])
                         ['UI protection'].status, 'FAIL')
        self.assertEqual(run(BASE + [ui('10:00:12', 3, 2, (0, 0, 2, 0), 0x44, 0x44, layer=(0, 0))])
                         ['UI protection'].status, 'PASS')
        # Stellar Blade SDR: the layer without alpha beside the Backbuffer, not yet accepted.
        sdr = ui('10:00:06', 0, 0, (0, 0, 3, 0), 0x44, 0x0, layer=(0, 996), fg=1)
        self.assertEqual(run(BASE + [sdr, layer])['UI protection gaps'].times,
                         ['10:00:06-10:00:12 (6 s) FG on: UI layer has colour but no alpha (100% of pixels); '
                          'Backbuffer alpha covers 0.30% (not accepted)'])
        # An accepted tag that is invalid keeps the accepted Backbuffer out (S1, the declared-alpha block).
        blocked = ui('10:00:06', 0, 0, (0, 0, 3, 0), 0x6, 0x6, invalid=(0, 50, 0, 0), fg=1)
        self.assertEqual(run(BASE + [blocked, layer])['UI protection gaps'].times,
                         ['10:00:06-10:00:12 (6 s) FG on: UI colour rejected (0% covered, 5.0% invalid); '
                          'Backbuffer alpha kept out beside an accepted UI channel'])

    def test_acceptance_lines_resolve_disputes(self):
        # An accepted Backbuffer disagrees with the accepted tag three times within 2 s (A2, declared coverage); the
        # next acceptance line drops it.
        disputes = [ui(t, 2, 2, (0, 2, 400, 0), 0x6, 0x6) for t in ('10:00:12', '10:00:13', '10:00:14')]
        start = accepted_now('10:00:10', 'backbuffer:24:srgb,ui_color:87:srgb')
        self.assertEqual(run(BASE + [start] + disputes)['UI protection'].status, 'WARN')
        handled = run(BASE + [start] + disputes + [accepted_now('10:00:15', 'ui_color:87:srgb')])
        self.assertEqual(handled['UI protection'].status, 'PASS')
        # Another signature of the same kind leaving is a revocation too; one joining is not.
        self.assertEqual(run(BASE + [accepted_now('10:00:10', 'backbuffer:24:pq,backbuffer:24:srgb,ui_color:87:srgb')]
                             + disputes + [accepted_now('10:00:15', 'backbuffer:24:pq,ui_color:87:srgb')])
                         ['UI protection'].status, 'PASS')
        self.assertEqual(run(BASE + [start] + disputes
                             + [accepted_now('10:00:15', 'backbuffer:24:pq,backbuffer:24:srgb,ui_color:87:srgb')])
                         ['UI protection'].status, 'WARN')
        restored = line('10:00:01', '[Sunshine 3D] Sunshine UI protection: restored accepted UI sources '
                                    'ui_color:87:srgb from an earlier session of this game')
        trust = [c.detail for c in report.evaluate(report.parse(BASE + [restored])) if c.name == 'UI trust']
        self.assertEqual(trust, ['10:00:01 restored accepted UI sources ui_color:87:srgb'])

    def test_unprotected_streamed_time_warns_with_its_reason(self):
        protected = ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2)
        # Stellar Blade SDR with FG off: the layer held the scene image and current alpha was opaque.
        colour_only = ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x48, 0x40, layer=(0, 600))
        checks = run(BASE + [colour_only, protected])
        self.assertEqual(checks['UI protection gaps'].status, 'WARN')
        self.assertEqual(checks['UI protection gaps'].times,
                         ['10:00:06-10:00:12 (6 s) FG off: UI layer has colour but no alpha (60% of pixels); '
                          'current alpha covers 100% (not accepted)'])
        # No candidate offered while rendering.
        searching = ui('10:00:06', 0, 0, (0, 0, 0, 0), 0x0, 0x0, pixels=0, detection='searching',
                       availability='source_unavailable')
        self.assertEqual(run(BASE + [searching, protected])['UI protection gaps'].times,
                         ['10:00:06-10:00:12 (6 s) FG off: no UI source offered'])
        # A rejected UI channel names its coverage and invalid share.
        rejected = ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x48, 0x0, layer=(18, 5))
        self.assertIn('UI layer rejected (1.8% covered, 0.50% invalid)',
                      run(BASE + [rejected, protected])['UI protection gaps'].times[0])

    def test_no_ui_on_screen_is_protected(self):
        protected = ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2)
        # A clean empty UI channel says there is no UI, whether or not it is accepted.
        empty = ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x48, 0x0)
        self.assertEqual(run(BASE + [empty, protected])['UI protection gaps'].status, 'PASS')
        # An accepted channel that decides with no coverage is a mask.
        decided = ui('10:00:06', 10, 0, (0, 0, 0, 1000), 0x48, 0x40)
        self.assertEqual(run(BASE + [decided, protected])['UI protection gaps'].status, 'PASS')
        # A decided mask is protection even where source_availability names a missing source first.
        unavailable = ui('10:00:06', 10, 5, (0, 0, 0, 1000), 0x48, 0x40, layer=(5, 0),
                         availability='source_unavailable')
        self.assertEqual(run(BASE + [unavailable, protected])['UI protection gaps'].status, 'PASS')

    def test_unprotected_time_counts_only_while_streamed_settled_and_long(self):
        protected = ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2)
        bare = ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x8, 0x0)
        # The settle time after an FG switch is not counted.
        fg = line('10:00:06', '[Sunshine 3D] Sunshine Streamline frame generation: viewport=0 mode=1')
        self.assertEqual(run(BASE + [fg, bare, protected])['UI protection gaps'].times,
                         ['10:00:09-10:00:12 (3 s) FG off: no usable UI source: no UI channel or UI layer was offered, '
                          'and current alpha covers 100% (whole frame, no UI shape)'])
        # The export pausing ends it.
        inactive = line('10:00:09', '[Sunshine 3D] Sunshine SBS: export inactive (not_foreground, routine); waiting')
        self.assertEqual(run(BASE + [bare, inactive, protected])['UI protection gaps'].times[0][:23],
                         '10:00:06-10:00:09 (3 s)')
        # Manual modes, unrendered frames and gaps shorter than 2 s do not warn; short gaps are counted.
        for quiet in (ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x8, 0x0, mode='off'),
                      ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x8, 0x0, rendered=0)):
            self.assertEqual(run(BASE + [quiet, protected])['UI protection gaps'].detail,
                             'every streamed Auto frame had a UI mask or a UI channel showing no UI')
        brief = run(BASE + [bare, ui('10:00:07', 2, 5, (0, 5, 0, 0), 0x2, 0x2)])['UI protection gaps']
        self.assertEqual(brief.status, 'PASS')
        self.assertTrue(brief.detail.endswith('except 1 gap shorter than 2 s (1.0 s)'), brief.detail)
        # Each runtime's state holds until that runtime's next line.
        other = ui('10:00:08', 2, 5, (0, 5, 0, 0), 0x2, 0x2, runtime='0000000000000002')
        self.assertEqual(run(BASE + [bare, other, protected])['UI protection gaps'].times[0][:23],
                         '10:00:06-10:00:12 (6 s)')
        manual = ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x8, 0x0, mode='on')
        self.assertEqual(run(BASE + [manual])['UI protection gaps'].status, 'INFO')
        # A pending status sample neither starts nor ends a run, as the overlay's run (next_unprotected_since).
        checking = ui('10:00:07', 0, 0, (0, 0, 0, 0), 0x0, 0x0, pixels=0, detection='checking',
                      availability='checking_quality')
        self.assertEqual(run(BASE + [bare, checking, ui('10:00:08', 0, 0, (0, 0, 0, 1000), 0x8, 0x0), protected])
                         ['UI protection gaps'].times,
                         ['10:00:06-10:00:12 (6 s) FG off: no usable UI source: no UI channel or UI layer was offered, '
                          'and current alpha covers 100% (whole frame, no UI shape)'])
        self.assertEqual(run(BASE + [checking, protected])['UI protection gaps'].detail,
                         'every streamed Auto frame had a UI mask or a UI channel showing no UI')

    def test_unprotected_time_without_depth_is_flat_not_a_gap(self):
        # E33 2026-10-22: no UI source from 13:47:15.633 to 18.376 was a 3 s WARN, but depth was lost until 17.373
        # and the output counters show its 69 Presents all went out without depth, so every frame then was flat. What
        # remains is the log gate's second after the recovery (its 4 Presents were flat too, at the strength ramp's
        # start, but no line shows that), a brief gap.
        gaps = run(E33_DEPTH_LOSS)['UI protection gaps']
        self.assertEqual((gaps.status, gaps.detail), (
            'PASS', 'every streamed Auto frame had a UI mask or a UI channel showing no UI except 1 gap shorter than '
                    '2 s (1.0 s); 1.7 s without a mask while depth was lost (every frame flat by the output counters) '
                    'not counted'))
        # The same UI lines without the depth loss, or without the counters that show it flat, are the 3 s gap.
        for kept in ('Sunshine SBS output', 'depth readiness'):
            shown = run([u for u in E33_DEPTH_LOSS if kept not in u])['UI protection gaps']
            self.assertEqual((shown.status, shown.times),
                             ('WARN', ['13:47:15-13:47:18 (3 s) FG on: no UI source offered']), kept)
        # Counters that show some of its Presents with depth (the generic capture can serve it) excuse nothing.
        served = [u.replace('published_depth_missing=69 (unavailable=69', 'published_depth_missing=68 (unavailable=68')
                  for u in E33_DEPTH_LOSS]
        self.assertEqual(run(served)['UI protection gaps'].status, 'WARN')

        # Time with depth still counts around a loss, and only the runtime that lost depth is excused.
        def readiness(t, kind, present, runtime='0x1', reason='retained_depth_expired'):
            return line(t, f'[Sunshine 3D] Sunshine depth readiness: {kind} reason={reason} runtime={runtime} '
                        f'present={present} unavailable_ms=0; provider=Streamline prior_present=1 '
                        f'selection=inactive_views')
        head = BASE[:-3]  # Without its output counter lines.
        before = output('10:00:05', 100, 0, 0, 100, 0)
        bare = ui('10:00:06', 0, 0, (0, 0, 0, 0), 0x0, 0x0, pixels=0, detection='searching',
                  availability='source_unavailable')
        protected = ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2)
        flat = output('10:00:15', 700, 0, 0, 640, 60)  # The loss's 60 Presents went out without depth.
        loss = [readiness('10:00:10', 'lost', 1000), readiness('10:00:11', 'recovered', 1060)]
        gaps = run(head + [before, bare] + loss + [protected, flat])['UI protection gaps']
        self.assertEqual((gaps.status, gaps.times), ('WARN', ['10:00:06-10:00:10 (4 s) FG off: no UI source offered']))
        self.assertTrue(gaps.detail.endswith('; 1 gap shorter than 2 s (1.0 s) not listed; 1.0 s without a mask '
                                             'while depth was lost (every frame flat by the output counters) not '
                                             'counted'), gaps.detail)
        whole = ['10:00:06-10:00:12 (6 s) FG off: no UI source offered']
        other = run(head + [before, bare, readiness('10:00:07', 'lost', 1000, '0x2'),
                            readiness('10:00:11', 'recovered', 1060, '0x2'), protected, flat])['UI protection gaps']
        self.assertEqual((other.status, other.times), ('WARN', whole))
        # The loss counts as flat only when the counters show it: not when they count fewer Presents without depth
        # than it had (here the generic depth fallback served them), restart in between or do not follow it.
        handoff = [readiness('10:00:10', 'lost', 1000, reason='source_handoff'),
                   line('10:00:10', '[Sunshine 3D] Sunshine API depth: stale; capture=1 cause=none; using generic '
                                    'depth fallback'),
                   readiness('10:00:11', 'recovered', 1060)]
        for counters in ([output('10:00:15', 700, 0, 0, 700, 0)], [flat.replace('generation=1', 'generation=2')],
                         []):
            served = run(head + [before, bare] + handoff + [protected] + counters)['UI protection gaps']
            self.assertEqual((served.status, served.times, 'not counted' in served.detail), ('WARN', whole, False),
                             counters)
        # A loss that never recovers, or a loss line that names no runtime, excuses nothing, even with every later
        # publication without depth: after source_not_associated the generic capture can show depth unlogged.
        searching = ui('10:00:12', 0, 0, (0, 0, 0, 0), 0x0, 0x0, pixels=0, detection='searching',
                       availability='source_unavailable')
        unnamed = line('10:00:07', '[Sunshine 3D] Sunshine depth readiness: lost reason=no_retained_depth '
                                   'present=1000 unavailable_ms=0; provider=Streamline selection=inactive_views')
        for lost in (readiness('10:00:07', 'lost', 1000, reason='source_not_associated'), unnamed):
            held = run(head + [before, bare, lost, searching, output('10:00:15', 700, 0, 0, 0, 600)])
            self.assertEqual(held['UI protection gaps'].status, 'WARN', lost)
            self.assertNotIn('not counted', held['UI protection gaps'].detail)

    def test_raw_placement_with_a_valid_camera_warns(self):
        lines = [x for x in BASE if 'Streamline scale: ready' not in x] + [
            line('10:00:06', '[Sunshine 3D] Sunshine Streamline camera availability: constants_calls=9 cameras=1 '
                             'recent_valid_projection=1; NGX_frame_match=unproven'),
            line('10:00:07', '[Sunshine 3D] Sunshine 3D raw automation: ready; source=1; samples=4 stereo_scale=50 '
                             'target_scale=50'),
            line('10:00:17', '[Sunshine 3D] Sunshine 3D raw automation: ready; source=1; samples=4 stereo_scale=2000 '
                             'target_scale=2000')]
        checks = run(lines)
        self.assertEqual(checks['Placement'].status, 'WARN')
        self.assertIn('40x', checks['Placement'].detail)

    def test_missing_addon_fails_and_depth_gaps_are_named(self):
        self.assertEqual(run(BASE[:1])['Add-on'].status, 'FAIL')
        checks = run(BASE + [output('10:00:20', 1000, 0, 0, 750, 250)])
        self.assertEqual(checks['Depth'].status, 'WARN')
        self.assertEqual(checks['Depth'].times, ['10:00:15-10:00:20'])

    def test_hitches_at_resets_and_overlay_are_expected(self):
        # An add-on whose lines do not say where the export ring and the overlay compositor were built made both on the
        # present thread.
        reset = '[Sunshine 3D] Sunshine SBS: export inactive (runtime_reset, routine); waiting'
        expected = run(BASE + [line('10:00:06', reset), line('10:00:07', hitch('stereo export', '43.7'), 'WARN'),
                               line('10:00:10', '[Sunshine 3D] Sunshine SBS: ReShade overlay opened; composing'),
                               line('10:00:10', hitch('stereo export', '43.7', 8000.0), 'WARN')])
        self.assertEqual(expected['Present hitches'].status, 'PASS')
        self.assertEqual(run(BASE + [line('10:00:12', hitch('stereo export', '43.7'), 'WARN')])['Present hitches']
                         .status, 'WARN')

    def test_an_export_hitch_is_expected_only_where_the_present_thread_built(self):
        # A slow export step beside a ring or an overlay compositor that a pool thread built is a hitch of its own, the
        # step's unlogged repeats too; beside one that the present thread built it is that build.
        def generation(t, number, where):
            return line(t, f'[Sunshine 3D] Sunshine SBS: generation {number}, 7680x2160 full SBS, DXGI 24, D3D12, '
                        f'sRGB, protocol 4 (source color 1), built {where} the present thread in 43.1 ms')

        def overlay(t, where):
            built = f'[Sunshine 3D] Sunshine SBS: stereo overlay built {where} the present thread in 38.0 ms'
            return [line(t, '[Sunshine 3D] Sunshine SBS: ReShade overlay opened; composing'), line(t, built)]
        start = [generation('10:00:16', 1, 'off')]
        reset = line('10:00:20', '[Sunshine 3D] Sunshine SBS: export inactive (runtime_reset, routine); waiting')
        export = line('10:00:21', hitch('stereo export', '45.0'), 'WARN')
        timing = ('[Sunshine 3D] Sunshine Game 3D timing: presents=900 cpu_ms={mean=0.400 max=45.200} '
                  'cpu_worst_ms={setup=0.1 depth=0.1 ui=0.1 render=0.1 export=44.8} gpu_frames=0 gpu_ms mean/max={'
                  'total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled dropped_fence_pending=0 '
                  'dropped_unresolved=0 incomplete=0 window_ms=10000')
        for where, status in (('off', 'WARN'), ('on', 'PASS')):
            ring = start + [reset, generation('10:00:20', 2, where)]
            for name, lines in (('ring', ring + [export]), ('window', ring + [line('10:00:25', timing)]),
                                ('overlay', start + overlay('10:00:20', where) + [export])):
                with self.subTest(name, where=where):
                    self.assertEqual(run(BASE + lines)['Present hitches'].status, status)

    def test_depth_hitches_at_fg_switches_and_overlay_are_listed(self):
        # ACS 10-27b: 2.2 s after the overlay opened and 0.46 s after FG On, both depth display retirements were
        # excused as settling, and the report said 'worst 10.1 ms'. Only the step that builds the export ring and the
        # overlay compositor ('stereo export') can be explained by a switch or the overlay; a depth step never is. Its
        # enclosing steps log after it, as each stall's do: one entry per stall.
        reset = '[Sunshine 3D] Sunshine SBS: export inactive (runtime_reset, routine); waiting'
        checks = run(BASE + [line('10:00:06', '[Sunshine 3D] Sunshine SBS: ReShade overlay opened; composing'),
                             line('10:00:08', hitch('depth display retirement', '17.2', 5000.0), 'WARN'),
                             line('10:00:08', hitch('Streamline depth acquisition', '17.3', 4999.9), 'WARN'),
                             line('10:00:10', reset),
                             line('10:00:10', hitch('depth display retirement', '81.4', 7000.0), 'WARN'),
                             line('10:00:10', hitch('Streamline depth acquisition', '81.4', 7000.0), 'WARN')])
        self.assertEqual(checks['Present hitches'].status, 'WARN')
        self.assertIn('2 not explained by a reset, FG switch or overlay opening, worst 81.4 ms',
                      checks['Present hitches'].detail)
        self.assertEqual(checks['Present hitches'].times,
                         ['10:00:10 depth display retirement 81.4 ms (depth-source flip step)',
                          '10:00:08 depth display retirement 17.3 ms (depth-source flip step)'])

    def test_each_stall_is_listed_once_with_its_length(self):
        # 10-27 review: a stall was listed by its innermost line's ms, so a 9 ms lock wait inside a 40 ms observation
        # read 'worst 9.0 ms'. Each line says when its step began, and only a line whose interval contains the previous
        # one encloses it.
        def stalled(t, step, ms, began):
            return f'{t} [ 1234] | WARN  | {hitch(step, ms, began)}'
        checks = run(BASE + [stalled('10:00:12:000', 'depth present observation lock', '9.0', '5000.0'),
                             stalled('10:00:12:010', 'depth present observation', '40.0', '4990.0')])
        self.assertIn('1 not explained by a reset, FG switch or overlay opening, worst 40.0 ms',
                      checks['Present hitches'].detail)
        self.assertEqual(checks['Present hitches'].times,
                         ['10:00:12 depth present observation lock 9.0 ms within depth present observation 40.0 ms '
                          '(depth-source flip step)'])
        # Two consecutive Presents' stalls in different steps, the second line longer and within 0.1 s: two stalls.
        checks = run(BASE + [stalled('10:00:12:000', 'depth display retirement', '17.2', '5000.0'),
                             stalled('10:00:12:001', 'Streamline depth acquisition', '17.3', '4999.9'),
                             stalled('10:00:12:040', 'depth present observation', '30.0', '5025.0')])
        self.assertIn('2 not explained by a reset, FG switch or overlay opening, worst 30.0 ms',
                      checks['Present hitches'].detail)
        self.assertEqual(checks['Present hitches'].times,
                         ['10:00:12 depth present observation 30.0 ms (depth-source flip step)',
                          '10:00:12 depth display retirement 17.3 ms (depth-source flip step)'])

    def test_a_slow_window_an_excused_step_does_not_account_for_warns(self):
        # 10-27 review: any hitch line within a timing window, an excused 'stereo export' one too, dropped its slowest
        # Present. A 150 ms Present at an FG switch whose export step took 20 ms is not explained by that step.
        timing = ('[Sunshine 3D] Sunshine Game 3D timing: presents=900 cpu_ms={mean=0.400 max=150.000} '
                  'cpu_worst_ms={setup=0.1 depth=0.1 ui=0.1 render=149.5 export=0.2} gpu_frames=0 gpu_ms mean/max={'
                  'total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled dropped_fence_pending=0 '
                  'dropped_unresolved=0 incomplete=0 window_ms=10000')
        switch = ('[Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode=0 generated_frames=3 supported=1 '
                  'success=1')
        export = hitch('stereo export', '20.0')
        checks = run(BASE + [line('10:00:08', switch), line('10:00:09', export, 'WARN'), line('10:00:15', timing)])
        self.assertEqual(checks['Present hitches'].status, 'WARN')
        self.assertEqual(checks['Present hitches'].times,
                         ['10:00:15 render section (no step named; the slowest Present of 10:00:05-10:00:15) 150.0 ms'])
        # Where the excused step accounts for the slowest Present, it is that step's, as expected.
        checks = run(BASE + [line('10:00:08', switch), line('10:00:09', export.replace('20.0', '148.0'), 'WARN'),
                             line('10:00:15', timing)])
        self.assertEqual(checks['Present hitches'].status, 'PASS')
        # A listed stall that accounts for the window's slowest Present is not listed again.
        retire = hitch('depth display retirement', '145.0')
        checks = run(BASE + [line('10:00:12', retire, 'WARN'), line('10:00:15', timing)])
        self.assertEqual(checks['Present hitches'].times,
                         ['10:00:12 depth display retirement 145.0 ms (depth-source flip step)'])

    def test_a_dumps_own_time_is_explained(self):
        # The first run asks for a dump during play and one in a menu, and each makes one slow Present.
        timing = line('10:00:15', '[Sunshine 3D] Sunshine Game 3D timing: presents=900 cpu_ms={mean=0.400 max=31.200} '
                      'cpu_worst_ms={setup=0.1 depth=2.1 ui=2.6 render=0.1 export=26.3} gpu_frames=0 gpu_ms mean/max={'
                      'total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled dropped_fence_pending=0 '
                      'dropped_unresolved=0 incomplete=0 window_ms=10000')
        steps = [line('10:00:12', hitch('Dump 3D capture', '26.0', 5000.0), 'WARN'),
                 line('10:00:12', hitch('stereo frame end', '26.2', 4999.9), 'WARN')]
        checks = run(BASE + steps + [line('10:00:13', hitch('Dump 3D mailbox', '9.0', 5030.0), 'WARN'), timing])
        self.assertEqual((checks['Present hitches'].status, checks['Present hitches'].detail),
                         ('PASS', '1 at a Dump 3D, worst 26.0 ms'))
        # Only the dump's own time: a step around it that took a hitch's time more, and another step's hitch, count.
        longer = line('10:00:12', hitch('stereo frame end', '40.0', 4990.0), 'WARN')
        checks = run(BASE + [steps[0], longer,
                             line('10:00:13', hitch('depth display retirement', '17.2', 5100.0), 'WARN'), timing])
        self.assertEqual(checks['Present hitches'].status, 'WARN')
        self.assertEqual(checks['Present hitches'].detail, '2 not explained by a reset, FG switch or overlay opening, '
                         'worst 40.0 ms; 1 at a Dump 3D, worst 26.0 ms')
        # The same Present without a dump is a hitch.
        self.assertEqual(run(BASE + [steps[1], timing])['Present hitches'].status, 'WARN')
        self.assertEqual(run(BASE + [timing])['Present hitches'].times,
                         ['10:00:15 export section (no step named; the slowest Present of 10:00:05-10:00:15) 31.2 ms'])

    def test_export_pauses_are_judged_by_their_class(self):
        def pause(t, reason, kind):
            return line(t, f'[Sunshine 3D] Sunshine SBS: export inactive ({reason}, {kind}); waiting for a valid '
                        'focused technique')
        # The host's and the game's own pauses are routine: a host that reconnects replaces the ring, an HDR toggle
        # changes the colour space, a host attaching between a render and its export changes the transfer.
        for reason in ('ring_replaced', 'color_space_changed', 'consumer_transfer_changed'):
            self.assertEqual(run(BASE + [pause('10:00:06', reason, 'routine')])['Export'].status, 'PASS', reason)
        # The add-on's class decides, for a reason this report does not know too.
        new = run(BASE + [pause('10:00:06', 'future_reason', 'fault')])['Export']
        self.assertEqual((new.status, new.detail, new.times),
                         ('WARN', 'future_reason 1; faults: future_reason', ['10:00:06 future_reason']))
        self.assertEqual(run(BASE + [pause('10:00:06', 'future_pause', 'routine')])['Export'].status, 'PASS')
        self.assertEqual(run(BASE + [pause('10:00:06', 'device_removed', 'fault')])['Export'].status, 'FAIL')
        # Routine pauses more often than once per 10 s for a minute are a storm: seven within 60 s warn, six do not,
        # and neither do seven spread over 66 s.
        times = ['10:00:20', '10:00:29', '10:00:38', '10:00:47', '10:00:56', '10:01:05', '10:01:14']
        storm = run(BASE + [pause(t, 'ring_replaced', 'routine') for t in times])['Export']
        self.assertEqual((storm.status, storm.times), ('WARN', ['10:00:20-10:01:14 7 routine pauses']))
        self.assertIn('more often than once per 10 s for a minute', storm.detail)
        six = run(BASE + [pause(t, 'not_foreground', 'routine') for t in times[:6]])['Export']
        self.assertEqual(six.status, 'PASS')
        spread = ['10:00:20', '10:00:31', '10:00:42', '10:00:53', '10:01:04', '10:01:15', '10:01:26']
        self.assertEqual(run(BASE + [pause(t, 'no_consumer', 'routine') for t in spread])['Export'].status, 'PASS')

    def test_every_capture_status_but_the_settled_ones_fails(self):
        def status(t, name):
            return line(t, f'[Sunshine 3D] Sunshine Streamline depth: {name}; source_selected=0 provider_held=1')
        # A queue the capture cannot serve, a malformed tag and an exhausted table fail like the state failures, and so
        # do 'unknown' (an out-of-range status) and a status this report does not know; inside the settle time after
        # the export start each is INFO.
        for name in ('unsupported_queue', 'malformed', 'exhausted', 'unknown', 'future_status'):
            later = run(BASE + [status('10:00:12', name)])['Capture status']
            self.assertEqual((later.status, later.times), ('WARN', [f'10:00:12 Streamline {name}']), name)
            self.assertEqual(run(BASE + [status('10:00:03', name)])['Capture status'].status, 'INFO', name)
        for name in report.CAPTURE_OK:
            self.assertNotIn('Capture status', run(BASE + [status('10:00:12', name)]), name)

    def test_refused_streamline_calls_are_named_by_reason(self):
        def status(t, reason, count):
            return line(t, '[Sunshine 3D] Sunshine API depth: unavailable; capture=0; using generic depth fallback; '
                           f'last_refusal={reason} refusals_since_last_line={count}')
        refused = run(BASE + [status('10:00:06', 'untracked_frame', 40), status('10:00:16', 'missing-depth', 3),
                              status('10:00:26', 'untracked_frame', 600), status('10:00:36', 'untracked_frame', 0)])
        refused = refused['Streamline depth refusals']
        self.assertEqual((refused.status, refused.detail.split(': ')[-1]),
                         ('INFO', 'untracked_frame 640, missing-depth 3'))
        self.assertNotIn('Streamline depth refusals', run(BASE + [status('10:00:06', 'none', 0)]))
        # The fields as the add-on writes them.
        lines = Path(__file__).with_name('provider_log_goldens') / 'status_lines.txt'
        self.assertEqual(report.SL_REFUSALS.findall(lines.read_text(encoding='utf-8')),
                         [('none', '0'), ('incomplete_state', '4'), ('untracked_frame', '600'),
                          ('untracked_frame', '0')])

    def test_observation_losses_warn_by_origin_and_rate(self):
        def loss(t, revision, cause):
            return line(t, '[Sunshine 3D] Sunshine depth observation evidence: lost runtime=0x1 loss_present=1 '
                           'loss_tick_ms=0 sampled_tick_ms=0 origin=episode_start; '
                           f'sampled_only={{revision={revision} found=1 cause={cause} site=finish_evaluation line=1 '
                           'tick_ms=0 thread=1 sequence=1 viewport=0 feature=0 sdk_known=0 sdk_result=0 reset=0}')
        end = [line('10:20:00', '[Sunshine 3D] Sunshine SBS: still running')]  # A 20-minute session.
        # One capacity loss (a full bounded table) passes, also in a short session; five within a minute warn.
        self.assertEqual(run(BASE + [loss('10:00:10', 1, 'records_busy')])['Observation losses'].status, 'PASS')
        burst = run(BASE + [loss(f'10:00:{10 + 5 * i}', i + 1, 'records_busy') for i in range(5)] + end)
        self.assertEqual(burst['Observation losses'].status, 'WARN')
        self.assertIn('records_busy more than 3 times within 60 s', burst['Observation losses'].detail)
        # Three of one cause within a minute, or one of each capacity cause, stay below the rate of a long session.
        three = run(BASE + [loss(f'10:00:{10 + 5 * i}', i + 1, 'tokens_busy') for i in range(3)] + end)
        self.assertEqual(three['Observation losses'].status, 'PASS')
        each = run(BASE + [loss(f'10:0{i}:10', i + 1, c) for i, c in enumerate(report.LOSS_CAPACITY)] + end)
        self.assertEqual(each['Observation losses'].status, 'PASS')
        # More than one capacity loss per two minutes over the session warns.
        often = run(BASE + [loss(f'10:{i:02}:10', i + 1, 'tokens_busy') for i in range(11)] + end)
        self.assertEqual(often['Observation losses'].status, 'WARN')
        self.assertIn('11 capacity losses over 20.0 min', often['Observation losses'].detail)
        # The game's own lifecycle and a reused token are routine; a fault and an unknown cause warn at any count.
        routine = run(BASE + [loss('10:00:10', 1, 'lifecycle'), loss('10:00:11', 2, 'token_replaced')])
        self.assertEqual((routine['Observation losses'].status, routine['Observation losses'].times), ('PASS', []))
        for cause in ('sdk_failure', 'invalid_input', 'future_cause'):
            fault = run(BASE + [loss('10:00:10', 1, 'records_busy'), loss('10:00:12', 2, cause)] + end)
            self.assertEqual((fault['Observation losses'].status, fault['Observation losses'].times),
                             ('WARN', [f'10:00:12 {cause} at finish_evaluation',
                                       '10:00:10 records_busy at finish_evaluation']), cause)

    def test_log_warnings_are_judged_by_origin(self):
        compile_error = line('10:00:06', "Failed to compile 'D:\\G\\reshade-shaders\\Shaders\\SMAA.fx':", 'ERROR')
        refcount = line('10:00:07', 'Reference count for ID3D12CommandQueue1 object 0000020B (0000020A) is '
                                    'inconsistent (3).', 'WARN')
        checks = run(BASE + [compile_error, refcount])
        self.assertNotIn('Log warnings', checks)
        other = checks['Other log warnings']
        self.assertEqual((other.status, len(other.times)), ('INFO', 2))
        self.assertTrue(other.times[0].startswith("10:00:06 ERROR Failed to compile 'D:"))
        # The add-on's own lines warn, a known phrase in them included; its hitches belong to Present hitches.
        owned = line('10:00:08', '[Sunshine 3D] Sunshine SBS: the depth state is inconsistent with its tag', 'WARN')
        self.assertEqual(run(BASE + [owned])['Log warnings'].status, 'WARN')
        self.assertNotIn('Log warnings', run(BASE + [line('10:00:08', hitch('stereo export', '9.1'), 'WARN')]))
        # ReShade's lines about the add-on: one naming it, a failed add-on load and a failed effect runtime.
        for text in ('Add-on "Sunshine 3D" was not unregistered!',
                     "Failed to load add-on from 'D:\\G\\Other.addon64' with error code 126!",
                     'Failed to create back buffer render targets!'):
            self.assertEqual(run(BASE + [line('10:00:09', text, 'ERROR')])['Log warnings'].status, 'WARN', text)

    def test_depth_flip_hitches_are_named(self):
        checks = run(BASE + [line('10:00:12', hitch('generic challenger release', '21.5'), 'WARN')])
        self.assertEqual(checks['Present hitches'].status, 'WARN')
        self.assertIn('generic challenger release 21.5 ms (depth-source flip step)', checks['Present hitches'].times[0])

    def test_diagnostics_off_reports_no_gpu_timing_without_a_warning(self):
        timing = ('[Sunshine 3D] Sunshine Game 3D timing: presents=600 cpu_ms={mean=0.400 max=1.200} '
                  'cpu_worst_ms={setup=0.1 depth=0.1 ui=0.1 render=0.1 export=0.1} gpu_frames=0 gpu_ms mean/max={'
                  'total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled dropped_fence_pending=0 '
                  'dropped_unresolved=0 incomplete=0')
        off = run(BASE + [line('10:00:01', '[Sunshine 3D] Sunshine Game 3D: diagnostics off (Diagnostics=0)'),
                          line('10:00:12', timing)])
        self.assertEqual(off['Game 3D cost'].status, 'INFO')
        self.assertIn('GPU timing off (Diagnostics=0)', off['Game 3D cost'].detail)
        self.assertIn('Diagnostics=0', off['Diagnostics'].detail)
        self.assertNotIn('UI identity (S3)', off)
        on = run(BASE + [line('10:00:01', '[Sunshine 3D] Sunshine Game 3D: diagnostics on (Diagnostics=1)'),
                         line('10:00:12', timing.replace('gpu_profile=disabled', 'gpu_profile=ready'))])
        self.assertEqual(on['Game 3D cost'].status, 'WARN')
        self.assertIn('Diagnostics=1', on['Diagnostics'].detail)

    def test_blocked_captures_and_copyless_ngx_are_named(self):
        checks = run(BASE + [
            line('10:00:06', '[Sunshine 3D] Sunshine Streamline depth: incomplete_state; source_selected=1'),
            line('10:00:07', '[Sunshine 3D] Sunshine NGX depth: confirmed_features=1 capture_eligible=1 '
                             'recovered_features=0 evaluations=40 nominations=40 copy_recorded=0 metadata_only=0 '
                             'fg_owned=0 unknown_feature=0')])
        self.assertIn('blocked', checks['Capture status'].detail)
        self.assertEqual(checks['NGX depth'].status, 'WARN')
        # Evaluations while Streamline FG owned depth copy nothing by design.
        owned = run(BASE + [
            line('10:00:07', '[Sunshine 3D] Sunshine NGX depth: confirmed_features=1 capture_eligible=1 '
                             'recovered_features=0 evaluations=40 nominations=0 copy_recorded=0 metadata_only=0 '
                             'fg_owned=40 unknown_feature=0')])
        self.assertNotIn('NGX depth', owned)

    def test_queue_order_names_hooks_poison_and_late_conflicts(self):
        def order(hooks='signal=1 wait=1 fence_signal=1 pending=0', queues=3, late=0, poisoned='cpu=0 second=1',
                  causes=' reset_conflicts=0 evicted_reads=0'):
            return line('10:00:07', f'[Sunshine 3D] Sunshine 3D queue order: hooks={{{hooks}}} queues={queues} fences=4 '
                        'settled=3 signals=900 waits=600 cpu_signals=0 '
                        f'poisoned={{shared=0 foreign=0 {poisoned} monotonic=0 unobserved=0 removed=0 '
                        'unrecorded=0} refused={disabled=0 pending_hooks=2 uncovered=0 untracked=0 overlap=1 '
                        'unresolved=0 baseline=0 unsettled=0 poisoned=0 evicted=0 cross_device=0} ordered=280 '
                        f'proofs={{inflight=270}} evicted_waits=0 resets=1 cpu_unhooked=1 late_conflict={late}'
                        f'{causes} contention=0 own_signals=4')
        clean = run(BASE + [order()])
        self.assertEqual(clean['Queue order'].status, 'PASS')
        self.assertIn('280 ordered verdicts, proofs inflight 270; poisoned second 1; refused pending_hooks 2, overlap 1',
                      clean['Queue order'].detail)
        late = run(BASE + [order(late=2)])
        self.assertEqual(late['Queue order'].status, 'WARN')
        self.assertIn('2 late conflicts: a fence a read relied on was poisoned within the source age (residual R1); ',
                      late['Queue order'].detail)
        self.assertNotIn('without a poison', late['Queue order'].detail)
        # A reset's and an eviction's conflicts are named apart, never as R1 (11-01, F57).
        lapsed = run(BASE + [order(causes=' reset_conflicts=3 evicted_reads=1')])
        self.assertEqual(lapsed['Queue order'].status, 'WARN')
        self.assertIn('relied reads conflicted without a poison (fail-closed bookkeeping, their held copies dropped): '
                      '3 at a model reset, 1 evicted', lapsed['Queue order'].detail)
        self.assertNotIn('R1', lapsed['Queue order'].detail)
        # An add-on before 11-01 counted every cause as a late conflict.
        older = run(BASE + [order(late=2, causes='')])
        self.assertEqual(older['Queue order'].status, 'WARN')
        self.assertIn('2 late conflicts: a fence a read relied on was poisoned within the source age (residual R1), '
                      'or a model reset or an eviction conflicted the read', older['Queue order'].detail)
        unhooked = run(BASE + [order(hooks='signal=0 wait=0 fence_signal=0 pending=0')])
        self.assertEqual(unhooked['Queue order'].status, 'WARN')
        self.assertIn('cross-queue proofs unavailable', unhooked['Queue order'].detail)
        off = run(BASE + [line('10:00:07', '[Sunshine 3D] Sunshine 3D queue order: disabled (QueueFenceOrder=0)')])
        self.assertEqual(off['Queue order'].status, 'INFO')
        self.assertNotIn('Queue order', run(BASE))

    def test_second_signaller_names_both_queues_and_callers(self):
        # The line as the add-on prints it (native_queue_order.inl, report_second_signaller).
        report_line = line('10:00:08', '[Sunshine 3D] Sunshine 3D queue order: second signaller fence=6565265410 '
                                       'value=4 first={queue=72 type=direct} second={queue=73 type=compute '
                                       'callers=sl.dlss_g.dll<sl.interposer.dll<Game.exe} report=1/8')
        checks = run(BASE + [report_line])
        self.assertEqual(checks['Second signaller'].status, 'INFO')
        self.assertIn('1 queues signalled a fence after its first signaller: compute queue 73 after direct queue 72 '
                      '(callers sl.dlss_g.dll<sl.interposer.dll<Game.exe)', checks['Second signaller'].detail)
        # It is no queue order status line.
        self.assertNotIn('Queue order', checks)
        self.assertNotIn('Second signaller', run(BASE))

    def test_capture_lock_applies_the_split_trigger(self):
        def window(at='10:00:10', waits_1ms=0, p99=50, pct=0.01, max_ms=0.42, present_p99=50, holds=True):
            # The line as the add-on prints it (depth_capture/lock_stats.inl, capture_lock_report), a 10 s window.
            return line(at, '[Sunshine 3D] Sunshine depth capture lock: window_ms=10000 game_locks=14208 '
                            f'game_waits=667 game_wait_ms={pct * 100:.3f} game_wait_pct={pct:.3f} game_p50_us=0 '
                            f'game_p99_us={p99} game_max_ms={max_ms:.3f} game_waits_1ms={waits_1ms} '
                            'present_locks=19536 present_waits=120 present_wait_ms=0.900 '
                            f'present_p99_us={present_p99} present_max_ms=0.300'
                            + (' present_hold_p99_us=100 present_hold_max_ms=0.880' if holds else '')
                            + ' holders=p+0x1099e4:400/0.600,g+0xf4926:200/0.300,other:5/0.010')
        parked = run(BASE + [window(), window('10:00:20', holds=False)])
        self.assertEqual(parked['Capture lock'].status, 'PASS')
        self.assertIn('2 windows (20 s): game p99 up to 50 us, largest game wait 0.420 ms, 0 game waits of 1 ms or '
                      'more, present p99 up to 50 us: the split stays parked', parked['Capture lock'].detail)
        between = run(BASE + [window(), window('10:00:20', p99=100, max_ms=0.9)])
        self.assertEqual(between['Capture lock'].status, 'INFO')
        self.assertIn('shortened first: holders p+0x1099e4:400/0.600,g+0xf4926:200/0.300,other:5/0.010 at 10:00:20',
                      between['Capture lock'].detail)
        # Each trigger of ruling Q5 alone, and the window that met the most. A printed p99 is its bucket's exclusive
        # upper bound: 500 is a wait of 0.25 ms or more (the 250 bucket's waits are below 0.25 ms), 1000 one of 0.5 ms
        # or more.
        for kwargs, reason in (({'waits_1ms': 10, 'max_ms': 1.5}, '10 game waits of 1 ms or more in 10.0 s'),
                               ({'p99': 500}, 'game p99 500 us'),
                               ({'present_p99': 1000}, 'present p99 1000 us')):
            met = run(BASE + [window(), window('10:00:20', **kwargs)])
            self.assertEqual(met['Capture lock'].status, 'WARN', reason)
            self.assertIn(f'1 of 2 windows met the capture-lock split trigger (owner ruling Q5): {reason} at 10:00:20, '
                          'holders p+0x1099e4:400/0.600', met['Capture lock'].detail)
            self.assertEqual(met['Capture lock'].times, ['10:00:20'])
        below = run(BASE + [window(waits_1ms=9, max_ms=1.5)])
        self.assertEqual(below['Capture lock'].status, 'INFO')
        # The bucket below each p99 trigger: waits below 0.25 ms (game; above parked, so INFO) and below 0.5 ms
        # (present; the game side parked, so PASS) are no trigger.
        for kwargs, status in (({'p99': 250}, 'INFO'), ({'present_p99': 500}, 'PASS')):
            self.assertEqual(run(BASE + [window(), window('10:00:20', **kwargs)])['Capture lock'].status, status, kwargs)
        self.assertNotIn('Capture lock', run(BASE))
        # The summed wait's share of wall time is read over 60 s of contiguous windows (since 11-25): one window over
        # 1% (E33 11-18: one wait of 155 ms in a 10 s window) is no trigger, six contiguous windows at 1% are.
        ends = [f'10:0{n // 6}:{n % 6}0' for n in range(1, 8)]  # 10:00:10 to 10:01:10, each 10 s after the last.
        self.assertEqual(run(BASE + [window(), window('10:00:20', pct=1.8)])['Capture lock'].status, 'PASS')
        stretch = run(BASE + [window(at, pct=1.0) for at in ends[:6]])['Capture lock']
        self.assertEqual(stretch.status, 'WARN')
        self.assertIn('1 stretch of 60 s of contiguous windows met its wall-time trigger (owner ruling Q5): game waits '
                      '1.00% of wall time over 10:00:00-10:01:00, holders p+0x1099e4:2400/3.600,g+0xf4926:1200/1.800,'
                      'other:30/0.060; the split needs it over a 60 s steady window', stretch.detail)
        self.assertEqual(stretch.times, ['10:00:00-10:01:00'])
        # A stretch is read wherever it starts (sliding): the windows from 10:00:20 on reach 1%.
        sliding = run(BASE + [window(ends[0], pct=0.1)] + [window(at, pct=1.0) for at in ends[1:]])['Capture lock']
        self.assertEqual(sliding.times, ['10:00:10-10:01:10'])
        # Five windows (50 s) are too short, a window that went unlogged (20 s between two lines of 10 s windows)
        # breaks the run, and one window at 3% among five at 0.5% stays below 1% over the 60 s.
        for lines in ([window(at, pct=1.0) for at in ends[:5]],
                      [window(at, pct=1.0) for at in ends[:3] + ends[4:7]],
                      [window(at, pct=3.0 if at == ends[2] else 0.5) for at in ends[:6]]):
            self.assertEqual(run(BASE + lines)['Capture lock'].status, 'PASS')

    def test_capture_lock_longest_wait_names_its_holder(self):
        def window(at='10:00:30', game_max=0.4, present_max=0.3, holders='g+0xf4926:200/5.100,p+0x1099e4:400/0.600'):
            # A 10 s window ending at at (depth_capture/lock_stats.inl, capture_lock_report).
            return line(at, '[Sunshine 3D] Sunshine depth capture lock: window_ms=10000 game_locks=14208 '
                            'game_waits=667 game_wait_ms=6.000 game_wait_pct=0.060 game_p50_us=0 game_p99_us=10 '
                            f'game_max_ms={game_max:.3f} game_waits_1ms=1 present_locks=19536 present_waits=120 '
                            f'present_wait_ms=0.900 present_p99_us=10 present_max_ms={present_max:.3f} '
                            f'holders={holders}')
        self.assertNotIn('Capture lock longest wait', run(BASE + [window(game_max=3.9, present_max=1.9)]))
        # A game wait of 4 ms or more, held by the only printed site whose summed wait can contain it: INFO, the
        # game-role holder to shorten.
        game = run(BASE + [window(game_max=4.5)])['Capture lock longest wait']
        self.assertEqual(game.status, 'INFO')
        self.assertIn('1 long single wait (game 4 ms or more, present 2 ms or more; transitions: export pause or '
                      'start, overlay, FG mode change, present gap of 250 ms or more), no split trigger: 10:00:30 '
                      'game 4.500 ms held by g+0xf4926, no transition; game-role holders to shorten: g+0xf4926 (1)',
                      game.detail)
        self.assertEqual(game.times, ['10:00:30'])
        # Two sites whose sums can each contain it: ambiguous.
        ambiguous = run(BASE + [window(game_max=4.5, holders='g+0xf4926:200/5.100,g+0xe1234:90/4.500')])
        self.assertIn('10:00:30 game 4.500 ms holder ambiguous (g+0xf4926, g+0xe1234), no transition; game-role '
                      'holders to shorten: no single holder named', ambiguous['Capture lock longest wait'].detail)
        # A present wait of 2 ms or more held by a present-thread section in a window without a transition: WARN.
        present = 'p+0x1099e4:400/2.600,g+0xf4926:200/0.300'
        steady = run(BASE + [window(present_max=2.5, holders=present)])['Capture lock longest wait']
        self.assertEqual(steady.status, 'WARN')
        self.assertIn('1 of 1 long single wait (game 4 ms or more', steady.detail)
        self.assertIn('were held by a present-thread section without a transition: 10:00:30 present 2.500 ms held by '
                      'p+0x1099e4, no transition; not a split trigger', steady.detail)
        self.assertEqual(steady.times, ['10:00:30'])
        # A transition in the window, or within 0.5 s of it, excuses it (INFO); the ones outside do not.
        pause = ('[Sunshine 3D] Sunshine SBS: export inactive (no_consumer, routine); waiting for a valid focused '
                 'technique')
        start = '[Sunshine 3D] Sunshine SBS: generation 2, 7680x2160 full SBS, DXGI 10, D3D12, scRGB (source color 3)'
        opened = '[Sunshine 3D] Sunshine SBS: ReShade overlay opened; composing controls over both stereo eyes'
        closed = '[Sunshine 3D] Sunshine SBS: ReShade overlay closed'
        fg = '[Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode=1 generated_frames=1 supported=1'

        def gap(ms):
            return f'[Sunshine 3D] Sunshine Game 3D present gap: {ms} ms since the previous Present; fg=0 foreground=1'
        for before, after, mark in (([line('10:00:25', pause)], [], 'export pause'),
                                    ([line('10:00:25', start)], [], 'export start'),
                                    ([line('10:00:15', opened)], [], 'overlay'),
                                    ([line('10:00:15', opened)], [line('10:00:40', closed)], 'overlay'),
                                    ([line('10:00:25', fg)], [], 'FG mode change'),
                                    ([line('10:00:28', gap(300))], [], 'present gap 300 ms'),
                                    ([], [line('10:00:31', gap(800))], 'present gap 800 ms'),
                                    ([f'10:00:19:600 [ 1234] | INFO  | {pause}'], [], 'export pause')):
            checks = run(BASE + before + [window(present_max=2.5, holders=present)] + after)
            self.assertEqual(checks['Capture lock longest wait'].status, 'INFO', mark)
            self.assertIn(f'10:00:30 present 2.500 ms held by p+0x1099e4, during {mark}; game-role holders to shorten: '
                          'no single holder named', checks['Capture lock longest wait'].detail)
        for before, after in (([line('10:00:15', opened), line('10:00:17', closed)], []),
                              ([line('10:00:28', gap(249))], []),
                              ([line('10:00:15', pause)], []),
                              ([], [line('10:00:31', pause)])):
            checks = run(BASE + before + [window(present_max=2.5, holders=present)] + after)
            self.assertEqual(checks['Capture lock longest wait'].status, 'WARN', before + after)

    def test_dlssg_inputs_name_copies_and_refusals(self):
        def ngx(depth, ui, evaluations=300):
            return line('10:00:07', '[Sunshine 3D] Sunshine NGX depth: confirmed_features=2 capture_eligible=1 '
                                    'recovered_features=0 evaluations=40 nominations=40 copy_recorded=40 '
                                    'metadata_only=0 fg_owned=0 unknown_feature=0 missing_parameters=0 '
                                    f'missing_by_feature=none fg_feature={evaluations} dlssg_depth={{{depth}}} '
                                    f'dlssg_ui={{{ui}}} failed=0 feature_capacity_loss=0; D3D12 NGX')
        # Assassin's Creed Shadows if DLSS-G's list observes no state for its depth: a WARN naming the reason.
        refused = run(BASE + [ngx('copied=0 inner_frames=0 refused=missing_state:300',
                                  'offered=600 captured=0 refused=missing_state:600')])
        self.assertEqual(refused['DLSS-G inputs'].status, 'WARN')
        self.assertIn('missing_state 300', refused['DLSS-G inputs'].detail)
        self.assertIn('observed no state', refused['DLSS-G inputs'].detail)
        self.assertIn('captured 0 of 600', refused['DLSS-G inputs'].detail)
        # Accepted copies (MFG 3x: two inner frames per real frame skipped).
        copied = run(BASE + [ngx('copied=98 inner_frames=200 refused=missing_state:2',
                                 'offered=200 captured=196 refused=no_request:4')])
        self.assertEqual(copied['DLSS-G inputs'].status, 'INFO')
        self.assertIn('supplied 98 FG-scope depth copies in 100 real-frame', copied['DLSS-G inputs'].detail)
        self.assertIn('captured 196 of 200 (refused no_request 4)', copied['DLSS-G inputs'].detail)
        # A Streamline FG tag that copies keeps precedence: no warning.
        tagged = run(BASE + [ngx('copied=0 inner_frames=0 refused=tag_copied:300',
                                 'offered=0 captured=0 refused=none')])
        self.assertEqual(tagged['DLSS-G inputs'].status, 'INFO')
        self.assertIn('Streamline FG tags supplied the depth; no UI input offered', tagged['DLSS-G inputs'].detail)
        # Per kind, Streamline UI tags that copy keep precedence too: not a refusal of the inputs offered.
        ui_tagged = run(BASE + [ngx('copied=0 inner_frames=0 refused=tag_copied:300',
                                    'offered=0 captured=0 refused=tag_copied:600')])
        self.assertEqual(ui_tagged['DLSS-G inputs'].status, 'INFO')
        self.assertIn('Streamline FG tags supplied the depth; Streamline UI tags copied 600 of its UI inputs first',
                      ui_tagged['DLSS-G inputs'].detail)
        self.assertNotIn('no UI input offered', ui_tagged['DLSS-G inputs'].detail)
        ui_partly = run(BASE + [ngx('copied=100 inner_frames=0 refused=none',
                                    'offered=100 captured=100 refused=tag_copied:100')])
        self.assertIn('UI inputs captured 100 of 100; Streamline UI tags copied 100 of its UI inputs first',
                      ui_partly['DLSS-G inputs'].detail)
        # Mostly tag copies with a few refused evaluations between them stays INFO; mostly refusals warns.
        mixed = run(BASE + [ngx('copied=0 inner_frames=0 refused=tag_copied:290,missing_state:10',
                                'offered=0 captured=0 refused=none')])
        self.assertEqual(mixed['DLSS-G inputs'].status, 'INFO')
        self.assertIn('(refused missing_state 10)', mixed['DLSS-G inputs'].detail)
        mostly_refused = run(BASE + [ngx('copied=0 inner_frames=0 refused=tag_copied:10,observer_coverage:290',
                                         'offered=0 captured=0 refused=none')])
        self.assertEqual(mostly_refused['DLSS-G inputs'].status, 'WARN')
        self.assertIn('does not cover', mostly_refused['DLSS-G inputs'].detail)
        # Copies in only a few evaluations, most refused: FG depth came and went, a warning.
        intermittent = run(BASE + [ngx('copied=10 inner_frames=0 refused=missing_state:290',
                                       'offered=0 captured=0 refused=none')])
        self.assertEqual(intermittent['DLSS-G inputs'].status, 'WARN')
        self.assertIn('supplied 10 FG-scope depth copies in 300 real-frame', intermittent['DLSS-G inputs'].detail)
        self.assertIn('more were refused than copied', intermittent['DLSS-G inputs'].detail)
        # Evaluations while no frame wanted depth (Game 3D off) are no refusals and are not counted.
        unwanted = run(BASE + [ngx('copied=60 inner_frames=0 refused=inactive:240',
                                   'offered=0 captured=0 refused=none')])
        self.assertEqual(unwanted['DLSS-G inputs'].status, 'INFO')
        self.assertIn('supplied 60 FG-scope depth copies in 60 real-frame', unwanted['DLSS-G inputs'].detail)
        # No DLSS-G evaluation: no check.
        self.assertNotIn('DLSS-G inputs', run(BASE + [ngx('copied=0 inner_frames=0 refused=none',
                                                          'offered=0 captured=0 refused=none', 0)]))

    def test_fg_switch_settles_before_flat_counts(self):
        checks = run(BASE + [line('10:00:16', '[Sunshine 3D] Sunshine Streamline frame generation: viewport=0 mode=1'),
                             output('10:00:18', 900, 200, 150, 900, 0)])
        self.assertEqual(checks['Placement flat'].status, 'PASS')

    def test_depth_gaps_name_the_addons_own_loss_episodes(self):
        # Stellar Blade 2026-10-02: the counter interval read 13:27:29-13:27:34; the add-on lost depth at
        # 32.988 because the game supplied no depth view and recovered 1859 ms later.
        lost = line('10:00:17', '[Sunshine 3D] Sunshine depth readiness: lost reason=retained_depth_expired '
                                'runtime=0x1 present=10 unavailable_ms=0 suppressed_episodes=0; provider=NGX '
                                'prior_provider=NGX selected=0 display=not_attempted selection=inactive_views '
                                'status=stale')
        recovered = line('10:00:18', '[Sunshine 3D] Sunshine depth readiness: recovered reason=fresh_copy runtime=0x1 '
                                     'present=20 unavailable_ms=1859 suppressed_episodes=0; provider=NGX '
                                     'prior_provider=NGX selected=1 display=ready selection=completed_snapshot')
        checks = run(BASE + [lost, recovered, output('10:00:20', 1000, 0, 0, 750, 250)])
        self.assertEqual(checks['Depth'].status, 'WARN')
        self.assertEqual(checks['Depth'].times, [
            '10:00:17.000-10:00:18.000 (1859 ms) retained_depth_expired, NGX selection=inactive_views '
            '(the game supplied no depth)'])
        self.assertEqual(checks['Depth losses'].detail,
                         '1 episode, 3.3 per streamed minute, 1.9 s without depth in the logged ones; '
                         'retained_depth_expired 1')
        # Episodes the add-on counted without logging them (at most four are logged a second) count too.
        counted = run(BASE + [lost, recovered.replace('suppressed_episodes=0', 'suppressed_episodes=2'),
                              output('10:00:20', 1000, 0, 0, 750, 250)])
        self.assertEqual(counted['Depth losses'].detail,
                         '3 episodes (2 counted but not logged), 10.0 per streamed minute, 1.9 s without depth in the '
                         'logged ones; retained_depth_expired 1')
        # A loss inside a clean interval is counted but names no window; one never recovered says so.
        quiet = run(BASE + [lost, recovered])
        self.assertEqual((quiet['Depth'].status, quiet['Depth'].times), ('PASS', []))
        open_loss = run(BASE + [lost, output('10:00:20', 1000, 0, 0, 750, 250)])
        self.assertTrue(open_loss['Depth'].times[0].endswith('until the log ended'))

    def test_dynamic_resolution_is_no_depth_gap(self):
        # Assassin's Creed Shadows with FG on (10-23): each SR depth render-size change was a 125-438 ms
        # depth_shape_changed loss. A render-size change of one source now keeps depth: the add-on counts the
        # changes on its render size line, and the report lists them as information, never as a gap or a loss.
        size = line('10:00:17', '[Sunshine 3D] Sunshine depth render size: changed=6 held=5 total=6 '
                                'active=2206x1240..2442x1374 now allocation=2442x1374 active=0,0,2442,1374; '
                                'provider=Streamline epoch=2 source=0 viewport=0; dynamic resolution of one source: '
                                'each copy keeps its own size, a new size is used at once and a pending one holds the '
                                'previous copy, so depth stays ready')
        later = size.replace('10:00:17', '10:00:22').replace('changed=6 held=5 total=6', 'changed=2 held=0 total=8')
        later = later.replace('active=2206x1240..2442x1374', 'active=2206x1240..2658x1494')
        checks = run(BASE + [size, output('10:00:20', 1000, 500, 0, 1000, 0), later])
        self.assertEqual((checks['Depth'].status, checks['Depth'].times), ('PASS', []))
        self.assertNotIn('Depth losses', checks)
        self.assertEqual(checks['Depth render size'].status, 'INFO')
        self.assertEqual(checks['Depth render size'].detail,
                         '8 render-size changes of one Streamline depth source (dynamic resolution, active 2206x1240 '
                         'to 2658x1494) kept depth ready; 5 Presents held the previous size while the next was '
                         'pending')
        self.assertEqual(checks['Depth render size'].times, ['10:00:17', '10:00:22'])
        self.assertNotIn('Depth render size', run(BASE))

    def test_a_depth_loss_at_an_fg_switch_is_listed_with_the_switch(self):
        # Stellar Blade 2026-10-22: turning FG on handed depth from NGX to Streamline. The loss was logged 42 ms
        # before the switch's own line (the add-on logs asynchronously) and recovered 158 ms later. Until 10-28 the
        # report excused every loss within the settle time of an FG switch: it is a gap like any other now, and
        # Depth at FG switches names it with its switch.
        def readiness(t, kind, selection):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine depth readiness: {kind} reason='
                    f'{"retained_depth_expired" if kind == "lost" else "fresh_copy"} runtime=0x1 present='
                    f'{10 if kind == "lost" else 13} unavailable_ms={0 if kind == "lost" else 158} '
                    f'suppressed_episodes=0; provider=NGX prior_provider=NGX selection={selection} prior_age_ms=266')
        lost = readiness('10:00:17:358', 'lost', 'no_completed_snapshot')
        recovered = readiness('10:00:17:516', 'recovered', 'completed_snapshot')
        fg = ('10:00:17:400 [ 1234] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode=1 '
              'generated_frames=2 supported=1 success=1')
        tail = [output('10:00:25', 1000, 0, 0, 750, 250)]
        checks = run(BASE + [lost, fg, recovered] + tail)
        gap = '10:00:17.358-10:00:17.516 (158 ms) retained_depth_expired, NGX selection=no_completed_snapshot'
        self.assertEqual((checks['Depth'].status, checks['Depth'].times), ('WARN', [gap]))
        switches = checks['Depth at FG switches']
        self.assertEqual((switches.status, switches.detail), ('WARN', '1 FG switch, 1 with depth lost'))
        self.assertEqual(switches.times, ['10:00:17.400 FG on: mono 158 ms over 3 Presents retained_depth_expired, '
                                          'NGX selection=no_completed_snapshot, prior_age 266 ms'])
        # Without the switch the same loss is the same gap, and no switch is listed.
        alone = run(BASE + [lost, recovered] + tail)
        self.assertEqual(alone['Depth'].times, [gap])
        self.assertNotIn('Depth at FG switches', alone)
        # A loss logged well before the switch is not the switch's.
        early = run(BASE + [readiness('10:00:17:000', 'lost', 'no_completed_snapshot'), fg, recovered] + tail)
        self.assertEqual(early['Depth'].status, 'WARN')
        self.assertEqual(early['Depth at FG switches'].times, ['10:00:17.400 FG on: no depth loss logged'])
        # A session's first mode line that leaves FG off is no switch; a later Off is.
        off = fg.replace('mode=1', 'mode=0')
        first_off = run(BASE + [off] + tail)
        self.assertNotIn('Depth at FG switches', first_off)
        toggled = run(BASE + [off, fg, off.replace('10:00:17:400', '10:00:19:000')] + tail)
        self.assertEqual(toggled['Depth at FG switches'].times, ['10:00:17.400 FG on: no depth loss logged',
                                                                 '10:00:19.000 FG off: no depth loss logged'])
        self.assertEqual(toggled['Depth at FG switches'].status, 'PASS')

    def test_the_addons_fg_switch_line_names_the_presents_after_it(self):
        # Since 10-28 the add-on logs one line per FG mode change: the Presents to the first fresh copy, the held ones
        # with the oldest held copy, and the mono ones. A hold at a switch shows nowhere else (status lines come at
        # most once a second), and a mono Present there warns.
        off = ('10:00:17:400 [ 1234] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=0 mode=0 '
               'generated_frames=0 supported=1 success=1')
        on = off.replace('mode=0 generated_frames=0', 'mode=1 generated_frames=1').replace('17:400', '16:000')

        def switch(t, mono):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine depth FG switch: viewport=0 mode=1->0 presents=3 '
                    f'first_fresh_ms=31 held={2 - mono} max_held_age_ms=78 mono={mono} '
                    f'first_reason=FG_successor_pending selection=completed_snapshot')
        held = run(BASE + [on, off, switch('10:00:17:431', 0)])
        self.assertEqual((held['Depth at FG switches'].status, held['Depth at FG switches'].times),
                         ('PASS', ['10:00:16.000 FG on: no depth loss logged',
                                   '10:00:17.400 FG off: 3 Presents to fresh depth (31 ms), 2 held (oldest 78 ms), '
                                   'first FG_successor_pending selection=completed_snapshot']))
        mono = run(BASE + [on, off, switch('10:00:17:431', 1)])
        self.assertEqual(mono['Depth at FG switches'].status, 'WARN')
        self.assertIn('1 held (oldest 78 ms), 1 mono', mono['Depth at FG switches'].times[1])
        late = line('10:00:18', '[Sunshine 3D] Sunshine depth FG switch: viewport=0 mode=1->0 presents=60 '
                                'first_fresh_ms=none held=12 max_held_age_ms=250 mono=48 '
                                'first_reason=FG_successor_pending selection=no_completed_snapshot')
        self.assertIn('60 Presents to no fresh depth within 1 s, 12 held (oldest 250 ms), 48 mono',
                      run(BASE + [on, off, late])['Depth at FG switches'].times[1])
        # A line no runtime adopted before another runtime's teardown wrote it counts its Presents only to that
        # teardown: it is cut short, not a second without fresh depth (11-01, the second fix review of F100).
        cut = line('10:00:18', '[Sunshine 3D] Sunshine depth FG switch: viewport=0 mode=1->0 presents=2 '
                               'first_fresh_ms=none held=2 max_held_age_ms=33 mono=0 '
                               'first_reason=FG_successor_pending selection=no_completed_snapshot ended=runtime_reset')
        self.assertEqual(run(BASE + [on, off, cut])['Depth at FG switches'].times[1],
                         "10:00:17.400 FG off: 2 Presents until another runtime's teardown ended the line, 2 held "
                         '(oldest 33 ms), first FG_successor_pending selection=no_completed_snapshot')

    def test_a_loss_belongs_to_one_fg_switch_and_an_export_stop_is_no_loss(self):
        # E33 2026-10-22b: two switches 2.8 s apart listed one loss under both, as the first switch's window ran
        # SETTLE_S past it and the second's began SWITCH_LEAD_S before it; and a loss the export's pause stopped at the
        # loss's own Present (an alt-tab 2 ms after it, nothing streamed without depth) warned as an FG-switch loss.
        def readiness(t, kind, present, ms=0):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine depth readiness: {kind} reason='
                    f'{"retained_depth_expired" if kind == "lost" else "fresh_copy"} runtime=0x1 present={present} '
                    f'unavailable_ms={ms} suppressed_episodes=0; provider=Streamline prior_provider=Streamline '
                    f'selection={"inactive_views" if kind == "lost" else "current_capture"} prior_age_ms=406')

        def fg(t, mode):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode={mode} '
                    'generated_frames=3 supported=1 success=1')

        def paused(t):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine SBS: export inactive (not_foreground, routine); '
                    'waiting for a valid focused technique')
        tail = [output('10:00:25', 1000, 0, 0, 750, 250)]
        # One loss 50 ms before the second switch, within SETTLE_S of the first: the second's only.
        once = run(BASE + [fg('10:00:17:400', 1), readiness('10:00:20:150', 'lost', 10), fg('10:00:20:200', 0),
                           readiness('10:00:20:250', 'recovered', 16, 100)] + tail)
        self.assertEqual(once['Depth at FG switches'].times,
                         ['10:00:17.400 FG on: no depth loss logged',
                          '10:00:20.200 FG off: mono 100 ms over 6 Presents retained_depth_expired, Streamline '
                          'selection=inactive_views, prior_age 406 ms'])
        self.assertEqual(once['Depth at FG switches'].detail, '2 FG switches, 1 with depth lost')
        # The export paused 2 ms after the loss, before the next Present (the next index, 28 ms after the loss):
        # nothing streamed without depth, so it is listed at export stops, not as a switch's loss.
        stop = run(BASE + [fg('10:00:17:400', 1), readiness('10:00:20:150', 'lost', 10), paused('10:00:20:152'),
                           fg('10:00:20:200', 0), readiness('10:00:20:178', 'recovered', 11, 28)] + tail)
        self.assertEqual((stop['Depth at FG switches'].status, stop['Depth at FG switches'].detail),
                         ('PASS', '2 FG switches, no depth lost'))
        self.assertEqual(stop['Depth at FG switches, export stops'].status, 'INFO')
        self.assertEqual(stop['Depth at FG switches, export stops'].times,
                         ['10:00:20.200 FG off: retained_depth_expired, Streamline selection=inactive_views at '
                          '10:00:20.150, the export paused 2 ms later'])
        # A Present streamed without depth before the pause (its index logged 16 ms after the loss, the pause 40 ms
        # after it): a loss.
        streamed = run(BASE + [fg('10:00:17:400', 1), readiness('10:00:20:150', 'lost', 10),
                               readiness('10:00:20:166', 'lost', 11), paused('10:00:20:190'), fg('10:00:20:200', 0)]
                       + tail)
        self.assertEqual(streamed['Depth at FG switches'].status, 'WARN')
        self.assertNotIn('Depth at FG switches, export stops', streamed)
        self.assertIn('until the export paused', streamed['Depth at FG switches'].times[1])

    def test_the_addons_fg_switch_line_counts_mono_only_where_depth_streamed(self):
        # The add-on's line counts every Present without depth after a mode change: at a launch with FG on, before the
        # session's first depth (E33 waited 20 s for its scene), and while the export was paused (an alt-tab FG Off).
        # Neither lost depth the owner saw, so neither warns; the line is still listed.
        def switch(t, before, mono):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine depth FG switch: viewport=0 mode={before}->'
                    f'{1 - before} presents={mono} first_fresh_ms=none held=0 max_held_age_ms=0 mono={mono} '
                    'first_reason=no_depth selection=not_attempted')
        on = ('10:00:02:500 [ 1234] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=0 mode=1 '
              'generated_frames=1 supported=1 success=1')
        launch = run(BASE[:4] + [on, switch('10:00:03:500', 0, 49)] + BASE[4:])
        self.assertEqual(launch['Depth at FG switches'].status, 'PASS')
        self.assertEqual(launch['Depth at FG switches'].times,
                         ['10:00:02.500 FG on: 49 Presents to no fresh depth within 1 s, 49 mono, first no_depth '
                          'selection=not_attempted (before depth started)'])
        off = on.replace('mode=1 generated_frames=1', 'mode=0 generated_frames=0').replace('02:500', '17:400')
        paused = ('10:00:17:000 [ 1234] | INFO  | [Sunshine 3D] Sunshine SBS: export inactive (not_foreground, '
                  'routine); waiting for a valid focused technique')
        resumed = line('10:00:19', '[Sunshine 3D] Sunshine SBS: generation 2, 7680x2160 full SBS, DXGI 10, D3D12, '
                                   'scRGB (source color 3)')
        alt_tab = run(BASE + [on.replace('02:500', '16:000'), paused, off, switch('10:00:18:400', 1, 60), resumed])
        self.assertEqual(alt_tab['Depth at FG switches'].status, 'PASS')
        self.assertTrue(alt_tab['Depth at FG switches'].times[1].endswith('(not streamed)'))
        # The same line while the export streams warns.
        self.assertEqual(run(BASE + [on.replace('02:500', '16:000'), off, switch('10:00:18:400', 1, 60)])[
            'Depth at FG switches'].status, 'WARN')

    def test_a_depth_gap_names_the_games_own_freeze_inside_it(self):
        # E33 2026-10-22 15:43:35: the game stopped presenting for 773 ms while it streamed in assets and supplied no
        # depth for 1.9 s around it. The gap still warns, and names the freeze; a Present gap before the loss does not
        # belong to it.
        def readiness(t, kind):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine depth readiness: {kind} reason='
                    f'{"retained_depth_expired" if kind == "lost" else "fresh_copy"} runtime=0x1 present=10 '
                    f'unavailable_ms={0 if kind == "lost" else 1907} suppressed_episodes=0; provider=Streamline '
                    f'prior_provider=Streamline selection={"inactive_views" if kind == "lost" else "current_capture"}')

        def gap(t, ms):
            return (f'{t} [ 1234] | INFO  | [Sunshine 3D] Sunshine Game 3D present gap: {ms} ms since the previous '
                    f'Present; fg=1 foreground=1 suppressed=0 vram_local_mib=8698/12084 nonlocal_mib=460')
        lines = [gap('10:00:14:776', 243), readiness('10:00:15:784', 'lost'), gap('10:00:17:694', 773),
                 readiness('10:00:17:694', 'recovered'), output('10:00:20', 1000, 0, 0, 750, 250)]
        depth = run(BASE + lines)['Depth']
        self.assertEqual((depth.status, depth.times), ('WARN', [
            '10:00:15.784-10:00:17.694 (1907 ms) retained_depth_expired, Streamline selection=inactive_views '
            '(the game supplied no depth); the game froze 773 ms']))
        two = run(BASE + lines[:2] + [gap('10:00:16:500', 300)] + lines[2:])['Depth']
        self.assertTrue(two.times[0].endswith('; the game froze 773 ms (2 Present gaps)'))
        self.assertFalse(run(BASE + lines[1:2] + lines[3:])['Depth'].times[0].endswith('ms'))

    def test_an_observation_loss_is_dated_by_its_own_tick(self):
        # RE Requiem 2026-10-22: a metadata write lost at finish_evaluation (records_busy) was sampled 7.8 s later
        # with the FG switch's depth loss; the report names the loss's own time and site.
        sampled = line('10:00:17', '[Sunshine 3D] Sunshine depth observation evidence: lost runtime=0x1 '
                                   'loss_present=1970 loss_tick_ms=63342234 sampled_tick_ms=63342234 '
                                   'origin=episode_start; sampled_only={revision=4 found=1 cause=records_busy '
                                   'site=finish_evaluation line=1176 tick_ms=63334468 thread=9284 sequence=13651 '
                                   'viewport=0 feature=0 sdk_known=1 sdk_result=0 reset=4294967295}')
        session = report.parse(BASE + [sampled])
        at, cause, site = session.losses[4]
        self.assertAlmostEqual(at, report.seconds('10', '00', '17', '000') - 7.766)
        self.assertEqual((cause, site), ('records_busy', 'finish_evaluation'))
        checks = run(BASE + [sampled])
        self.assertEqual((checks['Observation losses'].status, checks['Observation losses'].times),
                         ('PASS', ['10:00:09 records_busy at finish_evaluation']))

    def test_sdk_results_and_streamline_out_of_vram_warnings_are_named(self):
        # An observation loss shows the SDK result it carried.
        lost = line('10:00:17', '[Sunshine 3D] Sunshine depth observation evidence: lost runtime=0x2424dd60e0 '
                                'loss_present=23268 loss_tick_ms=87051296 sampled_tick_ms=87051296 '
                                'origin=episode_start; sampled_only={revision=94 found=1 cause=sdk_failure '
                                'site=finish_evaluation line=1171 tick_ms=87051296 thread=19736 sequence=349634 '
                                'viewport=0 feature=0 sdk_known=1 sdk_result=20 reset=0}')
        self.assertEqual(report.parse(BASE + [lost]).loss_sdk, {94: 20})
        checks = run(BASE + [lost])
        self.assertEqual(checks['Observation losses'].times,
                         ['10:00:17 sdk_failure at finish_evaluation sdk_result=20'])
        self.assertNotIn('Streamline VRAM warnings', checks)
        # The add-on accepts Streamline's eWarnOutOfVRAM and counts it on the camera availability line.
        counted = line('10:00:12', '[Sunshine 3D] Sunshine Streamline camera availability: constants_calls=18608 '
                                   'cameras=1 recent_valid_projection=1 vram_warnings=4211; NGX_frame_match=unproven; '
                                   'availability does not authorize cross-API scale')
        checks = run(BASE + [counted])
        self.assertEqual(checks['Streamline VRAM warnings'].status, 'INFO')
        self.assertIn('4211 call(s)', checks['Streamline VRAM warnings'].detail)
        none = counted.replace('vram_warnings=4211', 'vram_warnings=0')
        self.assertNotIn('Streamline VRAM warnings', run(BASE + [none]))
        self.assertNotIn('Streamline VRAM warnings', run(BASE))

    def test_nothing_counts_while_the_export_is_inactive(self):
        # The game in the background: no output is streamed from 'export inactive' to the next generation,
        # so its depth losses are not losses the viewer saw.
        inactive = line('10:00:16', '[Sunshine 3D] Sunshine SBS: export inactive (not_foreground, routine); waiting')
        lost = line('10:00:17', '[Sunshine 3D] Sunshine depth readiness: lost reason=no_retained_depth runtime=0x1 '
                                'unavailable_ms=0; provider=Streamline prior_provider=Streamline '
                                'selection=fg_scope_mismatch')
        resumed = line('10:00:19', '[Sunshine 3D] Sunshine SBS: generation 2, 7680x2160 full SBS, DXGI 10, D3D12, '
                                   'scRGB (source color 3)')
        checks = run(BASE + [inactive, lost, lost, resumed, line('10:00:20', 'Finished exiting.')])
        self.assertNotIn('Depth losses', checks)
        session = report.parse(BASE + [inactive, lost, resumed, lost])
        self.assertEqual(session.readiness['no_retained_depth'], 1)
        # A loss open when the export pauses ends there.
        paused = report.parse(BASE + [lost, inactive])
        self.assertEqual((paused.depth_episodes[0].end, paused.depth_episodes[0].ending),
                         (report.seconds('10', '00', '16', '000'), 'paused'))

    def test_depth_episodes_pair_within_each_runtime(self):
        # Each runtime traces its own loss and recovery, so another runtime's recovery cannot close it, and a
        # session crossing midnight keeps its order.
        def readiness(t, kind, runtime):
            return line(t, f'[Sunshine 3D] Sunshine depth readiness: {kind} reason=x runtime={runtime} '
                        f'unavailable_ms=0; provider=NGX selection=inactive_views')
        start = [line('23:59:58', '[Sunshine 3D] Sunshine SBS: generation 1, 7680x2160 full SBS, DXGI 10, D3D12, '
                                  'scRGB (source color 3)')]
        paused = line('00:00:02', '[Sunshine 3D] Sunshine SBS: export inactive (not_foreground, routine)')
        session = report.parse(start + [readiness('23:59:59', 'lost', '0x1'), readiness('00:00:00', 'lost', '0x2'),
                                        readiness('00:00:01', 'recovered', '0x1'), paused])
        self.assertEqual([(report.clock(e.start, True), report.clock(e.end, True), e.ending)
                          for e in session.depth_episodes],
                         [('23:59:59.000', '00:00:01.000', 'recovered'), ('00:00:00.000', '00:00:02.000', 'paused')])

    def test_short_calibration_after_a_provider_switch_is_info(self):
        # Stellar Blade 2026-10-02: FG on at 13:27:37 covered too little of the 5 s interval for the settle
        # rule, but its projection controller calibrated within a second of the switch to Streamline depth.
        def readiness(t, kind, provider, prior):
            return line(t, f'[Sunshine 3D] Sunshine depth readiness: {kind} reason=x runtime=0x1 unavailable_ms=0; '
                        f'provider={provider} prior_provider={prior} selection=completed_snapshot')
        switch = [
            readiness('10:00:05', 'lost', 'NGX', 'NGX'), readiness('10:00:05', 'recovered', 'NGX', 'NGX'),
            line('10:00:06', '[Sunshine 3D] Sunshine 3D raw automation: ready; source=3; samples=4 stereo_scale=5'),
            readiness('10:00:16', 'lost', 'Streamline', 'NGX'),
            line('10:00:16', '[Sunshine 3D] Sunshine 3D raw automation: depth_unavailable; source=0; samples=0'),
            readiness('10:00:16', 'recovered', 'Streamline', 'Streamline'),
            line('10:00:16', '[Sunshine 3D] Sunshine 3D Streamline scale: waiting_for_depth; viewport=1; retaining'),
            line('10:00:17', '[Sunshine 3D] Sunshine 3D Streamline scale: ready; viewport=1 encoding=device'),
            output('10:00:20', 1000, 0, 150, 1000, 0)]
        checks = run(BASE + switch)
        self.assertEqual(checks['Placement flat'].status, 'PASS')
        self.assertEqual(checks['Placement calibration'].status, 'INFO')
        self.assertEqual(checks['Placement calibration'].times,
                         ['10:00:16.000-10:00:17.000 after provider switch (NGX to Streamline)'])
        # A calibration that had depth for longer than the settle time is a fault, and names its state.
        slow = [x.replace('10:00:17', '10:00:20') if 'scale: ready' in x else x for x in switch]
        checks = run(BASE + slow)
        self.assertEqual(checks['Placement flat'].status, 'WARN')
        self.assertNotIn('Placement calibration', checks)
        self.assertEqual(checks['Placement flat'].times,
                         ['10:00:15-10:00:20, projection waiting_for_depth 10:00:16-10:00:20 (4.0 s with depth)'])
        # Depth time adds up across losses: two 2 s attempts are 4 s of flat output with depth. A loss that
        # began after the run did not start it.
        flicker = switch[:3] + [
            line('10:00:16', '[Sunshine 3D] Sunshine 3D raw automation: calibrating; source=3; samples=0'),
            readiness('10:00:18', 'lost', 'NGX', 'NGX'), readiness('10:00:19', 'recovered', 'NGX', 'NGX'),
            output('10:00:20', 1000, 0, 150, 1000, 0),
            line('10:00:21', '[Sunshine 3D] Sunshine 3D raw automation: ready; source=3; samples=4 stereo_scale=5')]
        self.assertEqual(run(BASE + flicker)['Placement flat'].times,
                         ['10:00:15-10:00:20, raw calibrating 10:00:16-10:00:21 (4.0 s with depth, no switch, '
                          'depth loss or export start before it)'])
        # A short run that nothing in the log started is not a designed calibration: placement fell back
        # on its own, so it warns however briefly it lasted.
        unexplained = switch[:3] + [
            line('10:00:18', '[Sunshine 3D] Sunshine 3D raw automation: calibrating; source=3; samples=0'),
            line('10:00:19', '[Sunshine 3D] Sunshine 3D raw automation: ready; source=3; samples=4 stereo_scale=5'),
            output('10:00:20', 1000, 0, 150, 1000, 0)]
        checks = run(BASE + unexplained)
        self.assertNotIn('Placement calibration', checks)
        self.assertEqual(checks['Placement flat'].times,
                         ['10:00:15-10:00:20, raw calibrating 10:00:18-10:00:19 (1.0 s with depth, no switch, '
                          'depth loss or export start before it)'])
        # The same run is designed when an FG switch began it, up to the add-on's one-second log gate earlier.
        fg = line('10:00:18', '[Sunshine 3D] Sunshine Streamline frame generation: viewport=1 mode=1 '
                              'generated_frames=2 supported=1 success=1')
        checks = run(BASE + unexplained[:3] + [fg] + unexplained[3:])
        self.assertEqual(checks['Placement calibration'].times,
                         ['10:00:18.000-10:00:19.000 after frame generation switch'])
        # It is also listed with its switch as the FG-switch placement warm-up (about 1 s by design), so a
        # calibration at an FG switch is never dropped.
        self.assertEqual(checks['FG-switch placement warm-up'].times,
                         ['10:00:18.000 FG on: flat 10:00:18.000-10:00:19.000 (1.0 s with depth, raw calibrating)'])
        self.assertNotIn('FG-switch placement warm-up', run(BASE + unexplained))
        # Flat output while placement claimed ready has no calibration in progress.
        placed = run(BASE + switch[:3] + [output('10:00:20', 1000, 0, 150, 1000, 0)])
        self.assertEqual((placed['Placement flat'].status, placed['Placement flat'].times),
                         ('WARN', ['10:00:15-10:00:20']))
        # The re-entry fade after flat output counts with it (Assassin's Creed Shadows 10-24: 15% flat and 19%
        # fading, each brief loss followed by a 500 ms fade): a quarter of an interval flat or fading is a window.
        faded = run(BASE + switch[:3] + [output('10:00:20', 1000, 0, 100, 1000, 0, fading=200)])
        self.assertEqual((faded['Placement flat'].status, faded['Placement flat'].times),
                         ('WARN', ['10:00:15-10:00:20']))
        self.assertIn('11.1% of publications showed the colour frame with depth, 22.2% faded stereo back in',
                      faded['Placement flat'].detail)

    def test_counter_line_is_parsed_and_the_last_one_counts(self):
        # A counter line as format_ui_counters (game3d_ui_counters.h) writes it.
        text = ('auto_frames=15 detection_frames=11 held={generated=2 none=1} reused=1 '
                'inactive={no_candidates=1 size=0 unprepared=0} decided={0=2 1=0 2=0 3=0 4=0 5=3 6=1 8=0 10=4} '
                'none={layer_aside=0 trusted_invalid=0 presented_blocked=0 ambiguous=0 difference_failed=1 '
                'gate_no_hold=1 no_candidate=0 other=0 unaccepted=2} full={6=1 8=0 depth_not_current=1} '
                'full_d={hidden=1 ambiguous=0 visible=0 invalid=0} scene={entered=1 released=1 refuted=2} '
                'inexact_difference=3 contradicted=2 full_alpha=2 trust={earned=1 revoked_exact=1 '
                'revoked_declared=0 lapsed=0 restored=0 forgotten=3 uncovered_color=5} samples=4 through_ms=12345')
        fields = report.counter_fields('runtime=0000000000000001 ' + text)
        self.assertEqual((fields['auto_frames'], fields['held.none'], fields['reused'], fields['decided.10'],
                          fields['none.unaccepted'], fields['full.depth_not_current'], fields['scene.refuted'],
                          fields['contradicted'], fields['trust.revoked_exact'], fields['trust.forgotten'],
                          fields['trust.uncovered_color'], fields['through_ms']),
                         (15, 1, 1, 4, 2, 1, 2, 2, 1, 3, 5, 12345))
        self.assertNotIn('runtime', fields)
        # The helper writes the same grammar.
        self.assertEqual(report.counter_fields(report.COUNTERS.search(counters('10:00:00', fields)).group(1)), fields)
        # Totals are cumulative: the last line of the log is the session's.
        session = report.parse(BASE + [counters('10:00:12', {'auto_frames': 1, 'detection_frames': 1}),
                                       counters('10:00:13', CLEAN_COUNTERS, runtime='0000000000000002')])
        self.assertEqual(session.counters['auto_frames'], 100)

    def test_counters_replace_the_sampled_invariants(self):
        sample = ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2)
        checks = run(BASE + [sample, counters('10:00:12', CLEAN_COUNTERS), line('10:00:20', 'Finished exiting.')])
        self.assertTrue(all(c.status in ('PASS', 'INFO') for c in checks.values()), checks)
        self.assertEqual(checks['UI counters'].detail, '100 Auto frames through the last of 30 committed samples: '
                                                       '80 detected, 15 held, 5 without detection')
        self.assertIn('UI layer (10) 75%', checks['UI protection'].detail)
        # T1: generated Presents hold the decision of the real frame they show or have none; a real frame without
        # its own decision reuses the previous real frame's once.
        self.assertEqual(checks['UI holds'].detail, "generated 12, none 3 (15% of Auto frames); 2 detection frames "
                                                    "(2.5%) reused the previous real frame's decision (T1)")
        self.assertEqual(checks['UI no mask'].detail,
                         '28% of Auto frames had no mask; decided none: ambiguous 20%; '
                         'without detection: no candidates 5.0%; generated Presents without a decision 3.0%')
        self.assertEqual(checks['UI trust events'].detail,
                         "earned 1, revoked one way by an exact pair 0, revoked by a declared alpha's coverage 0, "
                         'lapsed 0, restored 0, forgotten 0; 0 selective layer samples earned nothing for colour '
                         'without coverage (A1)')
        # Without a counter line none of these checks exists and the sampled ones decide.
        sampled = run(BASE + [sample])
        for name in ('UI counters', 'UI full frame', 'UI inexact difference', 'UI holds', 'UI no mask',
                     'UI trust events'):
            self.assertNotIn(name, sampled)
        self.assertEqual(sampled['UI protection'].detail, 'detected 1')

    def test_counters_that_do_not_reconcile_fail(self):
        checks = run(BASE + [counters('10:00:12', {**CLEAN_COUNTERS, 'auto_frames': 101})])
        self.assertEqual(checks['UI counters'].status, 'FAIL')
        self.assertIn('does not reconcile', checks['UI counters'].detail)
        # A generated Present without a decision is a held frame (held.none), not an inactive one.
        self.assertEqual(run(BASE + [counters('10:00:12', {**CLEAN_COUNTERS, 'held.none': 4})])
                         ['UI counters'].status, 'FAIL')
        self.assertEqual(run(BASE + [counters('10:00:12', {**CLEAN_COUNTERS, 'held.none': 4, 'auto_frames': 101})])
                         ['UI counters'].status, 'PASS')
        # A reused frame is a detection frame: it adds nothing to the identity.
        self.assertEqual(run(BASE + [counters('10:00:12', {**CLEAN_COUNTERS, 'reused': 40})])['UI counters'].status,
                         'PASS')

    def test_counted_contradictions_fail_only_with_a_sampled_run(self):
        clean = ui('10:00:12', 2, 5, (0, 5, 0, 0), 0x2, 0x2)
        # A2 revokes on the third contradiction within 2 s and never on shorter ones, which the counter cannot tell
        # apart, so contradicted frames alone are reported, not failed.
        checks = run(BASE + [clean, counters('10:00:12', {**CLEAN_COUNTERS, 'contradicted': 1})])
        self.assertEqual(checks['UI protection'].status, 'PASS')
        self.assertIn('one way (A2) in 1 frames, no sampled run reaching the revocation condition (3 within 2 s)',
                      checks['UI protection'].detail)
        # An accepted full Backbuffer over a valid exact pair (40 tiles of 256, 95% unchanged: a partial change set)
        # whose HUD-less image is lit and unchanged on 80% of its strong pixels. One or two such samples within 2 s
        # are noted; three within 2 s without a revocation fail, with or without counters.

        def flat(t):
            return ui(t, 3, 1000, (0, 0, 1000, 0), 0x34, 0x4, hudless=(50, 950), tiles=200, lit=900,
                      strong=(1000, 0), contradicted=(800, 0))

        checks = run(BASE + [flat('10:00:12'), flat('10:00:13')])
        self.assertEqual(checks['UI protection'].status, 'PASS')
        self.assertIn('2 sampled A2 contradictions shorter than the revocation condition (3 within 2 s) were not '
                      'revoked, as designed', checks['UI protection'].detail)
        self.assertEqual(checks['UI protection'].times[0],
                         '10:00:12 Backbuffer alpha decided while an exact HUD-less pair showed 80% of its strong '
                         'pixels as lit, unchanged scene')
        # Three spread over more than 2 s are as short.
        self.assertEqual(run(BASE + [flat('10:00:10'), flat('10:00:12'), flat('10:00:13')])['UI protection'].status,
                         'PASS')
        run3 = [flat('10:00:12'), flat('10:00:13'), flat('10:00:14')]
        self.assertEqual(run(BASE + run3)['UI protection'].status, 'FAIL')
        checks = run(BASE + run3 + [counters('10:00:14', {**CLEAN_COUNTERS, 'contradicted': 2})])
        self.assertEqual((checks['UI protection'].status, len(checks['UI protection'].times)), ('FAIL', 3))
        self.assertIn('one way (A2) in 2 frames', checks['UI protection'].detail)
        self.assertEqual(checks['UI protection'].times[2],
                         '10:00:14 Backbuffer alpha decided while an exact HUD-less pair showed 80% of its strong '
                         'pixels as lit, unchanged scene (A2, one-way by an exact pair, 3 contradictions within 2 s, '
                         'not revoked)')

    def test_one_way_contradiction_needs_a_valid_exact_pair_and_lit_unchanged_pixels(self):
        def thrice(**kw):
            """The same sample three times within 2 s, which A2 revokes when each is contradicted."""
            source, alpha, accepted = kw.pop('source', 3), kw.pop('alpha', (0, 0, 1000, 0)), kw.pop('accepted', 0x4)
            candidates, strong = kw.pop('candidates', 0x34), kw.pop('strong', (1000, 0))
            return [ui(t, source, 1000 if source else 0, alpha, candidates, accepted, strong=strong, **kw)
                    for t in ('10:00:12', '10:00:13', '10:00:14')]
        # A dim or tint over dark or changed pixels (Expedition 33 pause, The Witcher 3 sign wheel) is never
        # contradicted: the HUD-less image is not lit and unchanged under its strong pixels.
        dim = thrice(hudless=(50, 950), tiles=200, lit=900, contradicted=(99, 0))
        self.assertEqual(run(BASE + dim)['UI protection'].status, 'PASS')
        # A middle-band pair (V2-invalid), an inexact pair (no 0x20) and a partial set in too few clean tiles never
        # judge.
        for judged in (thrice(hudless=(500, 500), tiles=200, lit=900, contradicted=(800, 0)),
                       thrice(candidates=0x14, hudless=(50, 950), tiles=200, lit=900, contradicted=(800, 0)),
                       thrice(hudless=(50, 950), tiles=100, lit=900, contradicted=(800, 0))):
            self.assertEqual(run(BASE + judged)['UI protection'].status, 'PASS')
        # A full change set from an exact pair (at least 98% changed over a lit HUD-less image) judges too.
        full = thrice(hudless=(990, 10), lit=900, strong=(100, 0), contradicted=(10, 0))
        self.assertEqual(run(BASE + full)['UI protection'].status, 'FAIL')
        # An unaccepted source and a declared alpha without strong pixels are never judged; an accepted one is judged
        # whatever decided, the T1 reuse of a previous decision included.
        self.assertEqual(run(BASE + thrice(source=0, accepted=0x0, hudless=(50, 950), tiles=200, lit=900,
                                           contradicted=(800, 0)))['UI protection'].status, 'PASS')
        reused = thrice(hudless=(50, 950), tiles=200, lit=900, contradicted=(800, 0), reused=1,
                        reason='difference_failed', refused='hudless')
        self.assertEqual(run(BASE + reused)['UI protection'].status, 'FAIL')
        declared = thrice(source=1, alpha=(1000, 0, 0, 0), candidates=0x31, accepted=0x1, strong=(0, 0),
                          hudless=(50, 950), tiles=200, lit=900)
        self.assertEqual(run(BASE + declared)['UI protection'].status, 'PASS')
        # The one-frame-late layer copy is not same-sample evidence (E2): no judge reads it, a disagreeing accepted
        # UIAlpha included.
        late = [ui(t, 1, 20, (20, 0, 0, 0), 0x41, 0x41, layer=(400, 0)) for t in ('10:00:12', '10:00:13', '10:00:14')]
        self.assertEqual(run(BASE + late)['UI protection'].status, 'PASS')

    def test_counted_contradiction_resolved_by_revocation_passes(self):
        # The designed safety net (A2): an accepted Backbuffer that a valid exact pair contradicts one way keeps
        # deciding until three contradicting samples within 2 s revoke it, so its frames count as contradicted first.
        accepted = accepted_now('10:00:10', 'backbuffer:24:srgb,hudless:24:srgb')

        def flat(t='10:00:12'):
            return ui(t, 3, 1000, (0, 0, 1000, 0), 0x34, 0x4, hudless=(50, 950), tiles=200, lit=900,
                      strong=(1000, 0), contradicted=(800, 0))
        revoke = accepted_now('10:00:14', 'hudless:24:srgb')
        resolved = {**CLEAN_COUNTERS, 'contradicted': 120, 'trust.revoked_exact': 1}
        checks = run(BASE + [accepted, flat(), revoke, counters('10:00:15', resolved)])
        self.assertEqual(checks['UI protection'].status, 'PASS')
        self.assertIn('in 120 frames before 1 one-way revocations', checks['UI protection'].detail)
        self.assertIn('a contradicted source lost its acceptance', checks['UI protection'].detail)
        self.assertEqual(checks['UI protection'].times,
                         ['10:00:12 Backbuffer alpha decided while an exact HUD-less pair showed 80% of its strong '
                          'pixels as lit, unchanged scene, acceptance revoked 10:00:14 (A2, one-way by an exact pair)'])
        # Without a sample, counted frames never fail: a one-way revocation resolves them, and without one they may
        # be contradictions shorter than the revocation condition.
        self.assertEqual(run(BASE + [counters('10:00:15', resolved)])['UI protection'].status, 'PASS')
        declared = {**CLEAN_COUNTERS, 'contradicted': 120, 'trust.revoked_declared': 1}
        self.assertEqual(run(BASE + [counters('10:00:15', declared)])['UI protection'].status, 'PASS')
        # A sampled run of three within 2 s that no revocation of its kind followed fails, whatever else was revoked.
        run3 = [flat('10:00:12'), flat('10:00:13'), flat('10:00:14')]
        self.assertEqual(run(BASE + run3 + [counters('10:00:15', resolved)])['UI protection'].status, 'FAIL')
        self.assertEqual(run(BASE + [accepted] + run3 + [revoke, counters('10:00:15', resolved)])
                         ['UI protection'].status, 'PASS')

    def test_declared_coverage_disputes_name_their_revocation(self):
        # A2 (b): an accepted inferred alpha disagrees with an accepted UIAlpha. Three such samples within 2 s without
        # a revocation warn; fewer are noted. The layer is never judged (the one-frame-late copy, E2).

        def disagreeing(t='10:00:12'):
            return ui(t, 1, 20, (20, 0, 400, 0), 0x45, 0x45)
        backbuffer = disagreeing()
        checks = run(BASE + [accepted_now('10:00:10', 'ui_alpha:61:srgb,backbuffer:28:srgb'), backbuffer])
        self.assertEqual(checks['UI protection'].status, 'PASS')
        self.assertIn('1 sampled A2 contradictions shorter than the revocation condition',
                      checks['UI protection'].detail)
        checks = run(BASE + [accepted_now('10:00:10', 'ui_alpha:61:srgb,backbuffer:28:srgb')]
                     + [disagreeing(t) for t in ('10:00:12', '10:00:13', '10:00:14')])
        self.assertEqual(checks['UI protection'].status, 'WARN')
        self.assertIn('accepted inferred alpha disagreed with an accepted UI alpha or UI color tag 3 times within 2 s',
                      checks['UI protection'].detail)
        handled = run(BASE + [accepted_now('10:00:10', 'ui_alpha:61:srgb,backbuffer:28:srgb'), backbuffer,
                              accepted_now('10:00:14', 'ui_alpha:61:srgb')])
        self.assertEqual(handled['UI protection'].status, 'PASS')
        self.assertEqual(handled['UI protection'].times,
                         ['10:00:12 Backbuffer alpha 40% vs declared UI 2.0%, acceptance revoked 10:00:14 '
                          '(A2, declared coverage)'])
        # The layer does not judge presented alpha, and an invalid declared alpha judges nothing.
        beside = ui('10:00:12', 10, 5, (0, 0, 400, 0), 0x44, 0x44, layer=(5, 0))
        self.assertEqual(run(BASE + [beside])['UI protection'].status, 'PASS')
        invalid = ui('10:00:12', 0, 0, (20, 0, 400, 0), 0x5, 0x5, invalid=(50, 0, 0, 0),
                     reason='presented_blocked', refused='backbuffer')
        self.assertEqual(run(BASE + [invalid])['UI protection'].status, 'PASS')

    def test_ui_lines_name_the_reason_refused_candidate_and_forget(self):
        sample = report.parse(BASE + [ui('10:00:06', 0, 0, (0, 0, 30, 0), 0x4, 0x0, strong=(30, 0),
                                         reason='unaccepted', refused='backbuffer', tiles=7, lit=9)]).ui[0]
        self.assertEqual((sample.strong, sample.contradicted, sample.reason, sample.refused, sample.reused,
                          sample.tiles, sample.lit),
                         ((30, 0), (0, 0), 'unaccepted', 'backbuffer', False, 7, 9))
        # The gap names the add-on's own reason and the candidate it refused (F1).
        learning = ui('10:00:06', 0, 0, (0, 0, 30, 0), 0x4, 0x0, reason='unaccepted', refused='backbuffer')
        protected = ui('10:00:12', 3, 30, (0, 0, 30, 0), 0x4, 0x4)
        checks = run(BASE + [learning, protected])
        self.assertEqual(checks['UI protection gaps'].times,
                         ['10:00:06-10:00:12 (6 s) FG off: Backbuffer alpha covers 3.0% (not accepted) '
                          '(reason unaccepted: Backbuffer alpha)'])
        # With counters, the sampled reasons and refused candidates are listed beside the counted ones.
        checks = run(BASE + [learning, protected, counters('10:00:12', CLEAN_COUNTERS)])
        self.assertTrue(checks['UI no mask'].detail.endswith(
            '; sampled reasons with the refused candidate: unaccepted (Backbuffer alpha) 1'), checks['UI no mask'])
        # A reused sample shows the previous real frame's decision: it is a mask, not a refusal.
        reused = ui('10:00:06', 3, 30, (0, 0, 0, 0), 0x0, 0x0, reused=1, reason='no_candidate')
        self.assertNotIn('sampled reasons', run(BASE + [reused, counters('10:00:12', CLEAN_COUNTERS)])
                         ['UI no mask'].detail)
        # The panel's Forget (A3) is listed.
        forget = line('10:00:07', '[Sunshine 3D] Sunshine UI protection: forgot learned UI sources '
                                  'backbuffer:24:srgb,ui_layer:28:srgb for this game; each source is accepted again '
                                  'by its own evidence')
        lines = BASE + [accepted_now('10:00:05', 'backbuffer:24:srgb,ui_layer:28:srgb'), forget,
                        accepted_now('10:00:07', 'none')]
        session = report.parse(lines)
        self.assertEqual([(kind, keys) for _, kind, _, keys in session.trust_events],
                         [('accepted UI sources are now', ('backbuffer:24:srgb', 'ui_layer:28:srgb')),
                          ('forgot learned UI sources', None), ('accepted UI sources are now', ())])
        trust = [c.detail for c in report.evaluate(session) if c.name == 'UI trust']
        self.assertIn('10:00:07 forgot learned UI sources backbuffer:24:srgb,ui_layer:28:srgb', trust)
        # The counter line counts the forgotten sources and the selective layer samples refused for colour without
        # coverage (A1).
        checks = run(BASE + [counters('10:00:12', {**CLEAN_COUNTERS, 'trust.forgotten': 2,
                                                   'trust.uncovered_color': 21})])
        self.assertTrue(checks['UI trust events'].detail.endswith(
            'forgotten 2; 21 selective layer samples earned nothing for colour without coverage (A1)'))
        self.assertEqual(checks['UI counters'].status, 'PASS')

    def test_counter_lines_check_the_h1_release_invariant(self):
        # Stellar Blade SDR settings, FG suspended: H1 holds two menu visits flat, each released by one visible
        # sample that decided 8 under the hold. Visible H1 samples up to the releases are those releases.
        menus = {**CLEAN_COUNTERS, 'decided.10': 40, 'decided.8': 20, 'full_d.hidden': 6, 'full_d.visible': 2,
                 'scene.entered': 2, 'scene.released': 2}
        checks = run(BASE + [counters('10:00:12', menus)])
        self.assertTrue(all(c.status in ('PASS', 'INFO') for c in checks.values()), checks)
        self.assertEqual(checks['UI full frame'].detail,
                         '20 full-frame frames (6: 0, 8: 20; 25% of detection frames); H1 samples (8) read the scene '
                         'hidden 6, ambiguous 0, visible 2, invalid or unmeasured 0; scene guard entered 2, released '
                         '2, refuted 0; depth not current on 0 detection frames')
        self.assertIn('full frame over a hidden scene (H1) (8) 25%', checks['UI protection'].detail)
        # More visible H1 samples than releases: an H1 hold acted over a visible scene.
        checks = run(BASE + [counters('10:00:12', {**menus, 'full_d.visible': 3})])
        self.assertEqual(checks['UI full frame'].status, 'WARN')
        self.assertTrue(checks['UI full frame'].detail.endswith(
            '; an H1 hold acted over a visible scene: 3 visible H1 samples for 2 releases'), checks['UI full frame'])
        # An accepted exact full change-set (6) is an accepted whole-frame decision (P1): it is reported with the
        # whole-frame alphas, not warned.
        exact = {**CLEAN_COUNTERS, 'decided.10': 50, 'decided.6': 10}
        checks = run(BASE + [counters('10:00:12', exact)])
        self.assertEqual((checks['UI full frame'].status, checks['UI full alpha'].status), ('PASS', 'INFO'))
        self.assertEqual(checks['UI full alpha'].detail,
                         '0 frames decided a whole-frame alpha and 10 an exact full change-set (6) (12% of detection '
                         'frames)')
        clean = run(BASE + [counters('10:00:12', CLEAN_COUNTERS)])
        self.assertEqual(clean['UI full alpha'].detail,
                         'no frame decided a whole-frame alpha or an exact full change-set (6)')

    def test_counted_whole_frame_alpha_is_reported(self):
        # The Witcher 3 sign wheel: an accepted layer covers the frame without an exact pair, so contradicted stays 0.
        # Pinning it flat is intended (P1, the opacity ruling), so it is reported, not warned.
        wheel = {**CLEAN_COUNTERS, 'full_alpha': 40}
        checks = run(BASE + [counters('10:00:12', wheel)])
        self.assertEqual((checks['UI full alpha'].status, checks['UI protection'].status), ('INFO', 'PASS'))
        self.assertEqual(checks['UI full alpha'].detail,
                         '40 frames decided a whole-frame alpha and 0 an exact full change-set (6) (50% of detection '
                         'frames)')
        # Counted one-way contradictions without a sampled run reaching the A2 revocation condition are reported.
        unresolved = {**wheel, 'contradicted': 40}
        self.assertEqual(run(BASE + [counters('10:00:12', unresolved)])['UI protection'].status, 'PASS')
        self.assertEqual(run(BASE + [counters('10:00:12', CLEAN_COUNTERS)])['UI full alpha'].status, 'PASS')

    def test_every_inactive_counter_reason_counts(self):
        # A later add-on may add a reason for frames without detection: it reconciles and is listed after the known
        # ones, the new ones by name.
        groups = tuple((key, inner + ('zeta', 'future') if key == 'inactive' else inner)
                       for key, inner in COUNTER_GROUPS)
        values = {**CLEAN_COUNTERS, 'auto_frames': 112, 'inactive.zeta': 7, 'inactive.future': 5}
        checks = run(BASE + [counters('10:00:12', values, groups=groups)])
        self.assertEqual(checks['UI counters'].status, 'PASS', checks['UI counters'].detail)
        self.assertIn('17 without detection', checks['UI counters'].detail)
        self.assertIn('without detection: no candidates 4.5%, future 4.5%, zeta 6.2%', checks['UI no mask'].detail)

    def test_ui_lines_parse_the_pre_ui_scene_and_the_scene_guard(self):
        # Stellar Blade SDR settings with FG suspended: the cleared output target holds the pre-UI scene (colour
        # without alpha, V1-invalid) and reads visible while the presented menu reads hidden; under both held
        # verdicts H1 (d) decides 8 over the S1 winner (no mask), the layer proven the pre-UI scene image.
        menu = ui('10:00:12', 8, 1000, (0, 0, 0, 1000), 0x48, 0x0, layer=(0, 600), scene=(0.031, 'hidden'),
                  claims=0x80, h1=1, winner=0, pre_ui=('layer', 0.588, 1), guard=(1, 1, 0, 1))
        u = report.parse(BASE + [menu]).ui[0]
        self.assertEqual((u.source, u.scene.verdict, u.scene.d, u.scene.pre_ui_image, u.scene.pre_ui_d,
                          u.scene.pre_ui_valid, u.scene.claims, u.scene.h1, u.scene.winner, u.scene.guard,
                          u.scene.inferred_opaque, u.scene.proven, u.scene.pre_ui_claim()),
                         (8, 'hidden', 0.031, 'layer', 0.588, True, 0x80, True, 0, (1, 1, 0), (0, 1000), True, True))
        # The hidden-scene check lists H1 samples by the pre-UI image whose claim acted, and the guard's entries,
        # releases and refutations from the counter line. A layer claim (b) acting without the pre-UI hold is H1 but
        # not a pre-UI sample.
        release = ui('10:00:13', 8, 1000, (0, 0, 0, 1000), 0x48, 0x0, layer=(0, 600), scene=(0.6, 'visible'),
                     claims=0x80, h1=1, winner=0, pre_ui=('layer', 0.575, 1), guard=(1, 1, 0, 1))
        splash = ui('10:00:14', 8, 1000, (0, 0, 0, 1000), 0x48, 0x0, layer=(1000, 0), scene=(-0.044, 'hidden'),
                    claims=0x40, h1=1, winner=0, pre_ui=('layer', -0.04, 1), guard=(1, 0, 0, 0))
        gameplay = ui('10:00:15', 0, 0, (0, 0, 0, 1000), 0x48, 0x0, layer=(0, 600), reason='layer_aside',
                      refused='ui_layer', pre_ui=('layer', 0.518, 1), scene=(0.515, 'visible'), guard=(0, 0, 0, 1))
        guard = {**CLEAN_COUNTERS, 'decided.8': 3, 'full_d.hidden': 2, 'full_d.visible': 1, 'scene.entered': 2,
                 'scene.released': 1, 'scene.refuted': 1}
        checks = run(BASE + [menu, release, splash, gameplay, counters('10:00:15', guard)])
        self.assertEqual((checks['Hidden scene'].status, checks['UI full frame'].status), ('INFO', 'PASS'))
        self.assertEqual(checks['Hidden scene'].detail,
                         'H1 hidden scene (8) in 3 samples (pre-UI image: hudless 0, layer 2), entered 2, released 1, '
                         'refuted 1; 4 of 4 samples measured')
        # H1 is a mask: it leaves no protection gap.
        self.assertEqual(checks['UI protection gaps'].status, 'PASS')
        # Without a counter line the guard's holds are counted from the samples.
        self.assertIn('hidden hold held in 3 samples (no counter line)',
                      run(BASE + [menu, release, splash, gameplay])['Hidden scene'].detail)
        # A settings menu opened before any gameplay sample proved the scene layer reads hidden with the layer offered
        # without coverage, and stays 3D: the report counts it, and parses texel 11's pixel counts.
        unproven = ui('10:00:17', 0, 0, (0, 0, 0, 1000), 0x48, 0x0, layer=(0, 600), reason='layer_aside',
                      refused='ui_layer', scene=(0.031, 'hidden'), pre_ui=('layer', 0.588, 1), guard=(1, 0, 0, 0),
                      pre_ui_pixels=(330, 260))
        proven = ui('10:00:18', 8, 1000, (0, 0, 0, 1000), 0x48, 0x0, layer=(0, 600), scene=(0.031, 'hidden'),
                    claims=0x80, h1=1, winner=0, pre_ui=('layer', 0.588, 1), guard=(1, 1, 0, 1))
        parsed = report.parse(BASE + [unproven, proven]).ui
        self.assertEqual([(u.scene.proven, u.scene.pre_ui_pixels) for u in parsed], [(False, (330, 260)),
                                                                                     (True, (0, 0))])
        detail = run(BASE + [unproven, proven])['Hidden scene'].detail
        self.assertIn('1 hidden samples had an unproven pre-UI layer (no proof yet: 3 samples over 2 s whose layer '
                      'equals the presented frame on at least 90% of pixels and is lit on at least half)', detail)
        self.assertIn('pre-UI image: hudless 0, layer 1', detail)
        # A proven layer is not counted, nor a layer with coverage (a real UI layer, as in HDR) or a visible frame.
        for sample in (unproven.replace('proven=0', 'proven=1'),
                       unproven.replace('sampled_layer={covered=0', 'sampled_layer={covered=30'),
                       unproven.replace('verdict=hidden', 'verdict=visible')):
            self.assertNotIn('unproven', run(BASE + [sample])['Hidden scene'].detail)

    def test_pre_ui_proof_keys_are_reported_and_are_no_coverage_source(self):
        restored = line('10:00:01', '[Sunshine 3D] Sunshine UI protection: restored accepted UI sources '
                                    'ui_color:87:srgb,pre_ui:87:srgb from an earlier session of this game')
        session = report.parse(BASE + [restored, accepted_now('10:00:20', 'ui_color:87:srgb'),
                                       accepted_now('10:00:30', 'ui_color:87:srgb,pre_ui:87:srgb,pre_ui:87:pq')])
        self.assertEqual(session.trust_events[0][3], ('ui_color:87:srgb', 'pre_ui:87:srgb'))
        self.assertEqual(report.pre_ui_proofs(session),
                         [(36001.0, 'restored', 'pre_ui:87:srgb'), (36020.0, 'lapsed', 'pre_ui:87:srgb'),
                          (36030.0, 'earned', 'pre_ui:87:pq'), (36030.0, 'earned', 'pre_ui:87:srgb')])
        proofs = [c for c in report.evaluate(session) if c.name == 'Pre-UI proof']
        self.assertTrue(all(c.status == 'INFO' for c in proofs))
        self.assertEqual([c.detail for c in proofs], [
            '10:00:01 pre_ui:87:srgb restored from an earlier session, provisional: 3 samples over 2 s whose layer '
            'equals the presented frame on at least 90% of pixels and is lit on at least half confirm it, and it '
            'lapses after 60 s of testable time (the layer offered without coverage while the presented frame reads '
            'visible) without them',
            '10:00:20 pre_ui:87:srgb lapsed: restored and not confirmed within 60 s of testable time',
            '10:00:30 pre_ui:87:pq earned by 3 samples over 2 s whose layer equals the presented frame on at least 90% '
            'of pixels and is lit on at least half',
            '10:00:30 pre_ui:87:srgb earned by 3 samples over 2 s whose layer equals the presented frame on at least '
            '90% of pixels and is lit on at least half'])
        # Forget logs the acceptance change, then the Forget line naming the cleared keys.
        forget = line('10:00:40', '[Sunshine 3D] Sunshine UI protection: forgot learned UI sources '
                                  'ui_color:87:srgb,pre_ui:87:srgb for this game; each source is accepted again by its '
                                  'own evidence')
        session = report.parse(BASE + [accepted_now('10:00:30', 'ui_color:87:srgb,pre_ui:87:srgb'),
                                       accepted_now('10:00:40', 'none'), forget])
        self.assertEqual(report.pre_ui_proofs(session)[1:], [(36040.0, 'forgotten', 'pre_ui:87:srgb')])
        # Without a proof key there is no such line.
        self.assertNotIn('Pre-UI proof', run(BASE + [restored.replace(',pre_ui:87:srgb', '')]))

        # A pre-UI proof key is not a UI coverage source: an accepted source's revocation beside a proof of the same
        # format resolves its dispute, and a proof that lapses alone resolves nothing. The layer the proof is about is
        # never judged (the one-frame-late copy, E2), so its disagreement is no dispute either way.
        def disagreeing(t):
            return ui(t, 1, 20, (20, 0, 400, 0), 0x45, 0x45)
        samples = [disagreeing(t) for t in ('10:00:12', '10:00:13', '10:00:14')]
        start = accepted_now('10:00:10', 'ui_alpha:61:srgb,backbuffer:28:srgb,pre_ui:28:srgb')
        handled = run(BASE + [start] + samples + [accepted_now('10:00:15', 'ui_alpha:61:srgb,pre_ui:28:srgb')])
        self.assertEqual(handled['UI protection'].status, 'PASS')
        self.assertIn('acceptance revoked 10:00:15', handled['UI protection'].times[0])
        unresolved = run(BASE + [start] + samples + [accepted_now('10:00:15', 'ui_alpha:61:srgb,backbuffer:28:srgb')])
        self.assertEqual(unresolved['UI protection'].status, 'WARN')
        layer = [ui(t, 1, 20, (20, 0, 0, 0), 0x41, 0x41, layer=(400, 0)) for t in ('10:00:12', '10:00:13', '10:00:14')]
        start = accepted_now('10:00:10', 'ui_alpha:61:srgb,ui_layer:28:srgb,pre_ui:28:srgb')
        kept = run(BASE + [start] + layer + [accepted_now('10:00:15', 'ui_alpha:61:srgb,ui_layer:28:srgb')])
        self.assertEqual((kept['UI protection'].status, kept['UI protection'].times), ('PASS', []))

    def test_empty_change_set_is_valid_v2_evidence(self):
        # A lit pair without any changed pixel in clean tiles is a valid empty change set (ui_selection::
        # change_set_empty), so an exact empty pair judges like any other valid exact pair.
        empty = report.parse(BASE + [ui('10:00:06', 0, 0, (0, 0, 0, 0), 0x30, 0x10, hudless=(0, 1000), tiles=200,
                                        lit=600)]).ui[0]
        self.assertTrue((empty.change_set_valid(), empty.exact_judge()) == (True, True))
        for tiles, lit in ((127, 600), (200, 499)):
            sample = report.parse(BASE + [ui('10:00:06', 0, 0, (0, 0, 0, 0), 0x30, 0x10, hudless=(0, 1000),
                                             tiles=tiles, lit=lit)]).ui[0]
            self.assertFalse(sample.change_set_valid())

    def test_the_ui_line_as_the_add_on_writes_it(self):
        # The line exporter/ui_status.cpp writes: sampled_one_way holds Backbuffer and current alpha, and
        # sampled_declared_one_way UIAlpha and the UI colour tag.
        def flat(t):
            return line(t, '[Sunshine 3D] Sunshine UI protection: runtime=0000000000000001 mode=auto rendered=1 '
                           'mask_path=1 input=automatic_gpu_mask retained=0 fg=0 fg_known=1 fg_enabled=0 '
                           'input_state=input_seen detection=detected selected=automatic source=automatic '
                           'source_availability=detected sampled_source=3 sampled_covered=1000 sampled_pixels=1000 '
                           'sampled_candidates=0x34 sampled_alpha_covered=0/0/1000/0 sampled_alpha_invalid=0/0/0/0 '
                           'accepted=0x4 sampled_layer={covered=0 invalid=0 opaque=0} '
                           'sampled_one_way={strong=1000/0 contradicted=800/0} sampled_reason=decided '
                           'sampled_refused=none sampled_reused=0 sampled_hudless={changed=50 unchanged=950 invalid=0 '
                           'matching_tiles=200 lit=900} sampled_alpha_opaque=0/0 sampled_inferred_opaque=0/0 '
                           'sampled_claims=0x0 sampled_h1={applied=0 winner=3} '
                           'sampled_scene={n=463 d=0.600 valid=1 ran=1 verdict=visible} '
                           'sampled_pre_ui_scene={image=none n=0 d=0.000 valid=0} '
                           'scene_guard={hidden=0 pre_ui=0 refuted=0 proven=0} '
                           'sampled_pre_ui_pixels={match=7 image_lit=9} '
                           'sampled_declared_one_way={strong=0/0 contradicted=0/0} status_revision=1')
        sample = report.parse(BASE + [flat('10:00:12')]).ui[0]
        self.assertEqual((sample.strong, sample.contradicted, sample.one_way_counts(2), sample.one_way(2),
                          sample.declared_one_way, sample.scene.pre_ui_pixels, sample.scene.proven),
                         ((1000, 0), (800, 0), (1000, 800), True, ((0, 0), (0, 0)), (7, 9), False))
        # The fixture helper writes the same line.
        helper = ui('10:00:12', 3, 1000, (0, 0, 1000, 0), 0x34, 0x4, hudless=(50, 950), tiles=200, lit=900,
                    strong=(1000, 0), contradicted=(800, 0), scene=(0.6, 'visible'), pre_ui_pixels=(7, 9))
        self.assertEqual(report.parse(BASE + [helper]).ui[0], sample)
        # Three Backbuffer contradictions within 2 s that no revocation followed fail.
        resolved = {**CLEAN_COUNTERS, 'contradicted': 120, 'trust.revoked_exact': 1}
        run3 = [flat('10:00:12'), flat('10:00:13'), flat('10:00:14')]
        checks = run(BASE + run3 + [counters('10:00:15', resolved)])
        self.assertEqual(checks['UI protection'].status, 'FAIL')
        self.assertIn('10:00:12 Backbuffer alpha decided while an exact HUD-less pair showed 80% of its strong pixels',
                      checks['UI protection'].times[0])

    def test_declared_alpha_one_way_contradictions(self):
        # The exact one-way judge also reads UIAlpha and the UI colour tag (sampled_declared_one_way); three
        # contradictions within 2 s that no revocation followed fail.
        def wheel(t, against):
            return ui(t, 1, 800, (800, 0, 0, 0), 0x31, 0x11, hudless=(10, 980), tiles=200, lit=600,
                      declared=((800, 0), (against, 0)))
        sample = report.parse(BASE + [wheel('10:00:06', 400)]).ui[0]
        self.assertEqual((sample.declared_one_way, sample.one_way_counts(0), sample.one_way(0)),
                         (((800, 0), (400, 0)), (800, 400), True))
        self.assertFalse(report.parse(BASE + [wheel('10:00:06', 40)]).ui[0].one_way(0))
        run_of_three = [wheel(f'10:00:{6 + i:02}', 400) for i in range(3)]
        unresolved = run(BASE + run_of_three + [counters('10:00:12', {**CLEAN_COUNTERS, 'contradicted': 3})])
        self.assertEqual(unresolved['UI protection'].status, 'FAIL')
        self.assertIn('UI alpha decided while an exact HUD-less pair showed 50% of its strong pixels',
                      unresolved['UI protection'].times[0])
        revoked = run(BASE + run_of_three + [accepted_now('10:00:09', 'none'),
                                             counters('10:00:12', {**CLEAN_COUNTERS, 'contradicted': 3})])
        self.assertEqual(revoked['UI protection'].status, 'PASS')
        # The gate's re-offered pairings are Present-counted pairings too.
        gate = ('Sunshine UI capture gate: runtime=1 hook={state=admitted} hudless_presents={batch=0 real=2 late=1 '
                'generated=0 reoffered=7 stale=0 other=0 none=0}; gate metadata does not authorize pixels')
        self.assertEqual(report.parse(BASE + [line('10:00:06', '[Sunshine 3D] ' + gate)]).gate_counted, 10)

    def test_stream_delivery_compares_claimed_frames_with_the_games_offer(self):
        # Stellar Blade 10-05 FG 4x before the export-throughput fix: the game offered ~220 frames/s, the stream ran at
        # 90 fps, and the host claimed ~50/s (published - overwritten_unconsumed).
        def out(t, published, dropped, overwritten):
            return line(t, f'[Sunshine 3D] Sunshine SBS output: published={published} fg=0 scene_flat=0 '
                        f'scene_fading=0 published_fresh_depth={published} published_reused_depth=0 '
                        'published_depth_missing=0 '
                        '(unavailable=0 reuse_after_gap=0 reuse_other_source=0) runtime=0x1 generation=7 '
                        f'dropped={dropped} overwritten_unconsumed={overwritten}; cumulative')
        slow = [out(f'10:00:{5 * i:02}', 600 * i, 500 * i, 350 * i) for i in range(1, 6)]

        def judged(lines, fps):
            session = report.parse(BASE + lines)
            session.stream_fps = fps
            return [c for c in report.evaluate(session) if c.name == 'Stream delivery'][0]
        check = judged(slow, 90.0)
        self.assertEqual(check.status, 'WARN')
        self.assertTrue(check.detail.startswith('the host took 50.0 new frames/s of a target 90.0/s'), check.detail)
        self.assertEqual(check.times, ['10:00:05-10:00:25 (20 s): 50.0 of 90.0 new frames/s'])
        # Without the host log the stream rate is unknown, so nothing is judged: a 72 Hz stream that takes every frame
        # it can (RE9 and Hogwarts 10-06) read as a WARN against an assumed 90 fps.
        unknown = run(BASE + slow)['Stream delivery']
        self.assertEqual(unknown.status, 'INFO')
        self.assertEqual(unknown.detail, 'stream rate unknown (pass --host-log to judge it): the host took 50.0 new '
                                         'frames/s, the game offered 220.0/s')
        self.assertFalse(unknown.times)
        # A game offering 60/s and a host claiming all of them passes; the target follows the game.
        follows = [out(f'10:00:{5 * i:02}', 300 * i, 0, 0) for i in range(1, 6)]
        check = judged(follows, 90.0)
        self.assertEqual(check.status, 'PASS')
        self.assertTrue(check.detail.startswith('the host took 60.0 new frames/s of a target 60.0/s'), check.detail)
        # The host log's stream rate is the cap.
        self.assertIn('target 72.0/s', judged(slow, 72.0).detail)
        exact = report.HOST_FPS.search('Requested frame rate [90/1 exactly 90fps]')
        self.assertEqual(exact.groups(), ('90', '1', None))
        self.assertEqual(report.HOST_FPS.search('Requested frame rate [60fps]').groups(), (None, None, '60'))
        # Output lines without the slot counters give no such check.
        self.assertNotIn('Stream delivery', run(BASE))
        # The headset moved its panel to 72 Hz mid-session (RE9 10-06): the target follows the live stream rate, so a
        # host claiming every frame at 72 fps passes.
        at72 = [out(f'10:00:{5 * i:02}', 450 * i, 0, 90 * i) for i in range(1, 6)]
        session = report.parse(BASE + at72)
        session.stream_fps = 72.0
        session.stream_fps_timeline = [(30000.0, 90.0), (36004.0, 72.0)]
        check = [c for c in report.evaluate(session) if c.name == 'Stream delivery'][0]
        self.assertEqual(check.status, 'PASS')
        self.assertIn('target 72.0/s', check.detail)
        self.assertIn('stream 72-90 fps, followed live', check.detail)
        live = report.HOST_LIVE_FPS.search('Virtual display resized live to 3840x2160 @ 72 Hz.')
        self.assertEqual(live.group(2), '72')
        self.assertEqual(report.HOST_LIVE_FPS.search('Capture pacing updated to 90fps for a live video-mode change')
                         .group(1), '90')

    def test_ui_layer_copies_judge_the_time_skipped_copies_left_the_layer_stale(self):
        def timing(t, copies, skipped, gap=0.0, presents=950, window_ms=10000, mean=3.6, peak=6):
            return line(t, '[Sunshine 3D] Sunshine Game 3D timing: presents={} cpu_ms={{mean=0.125 max=0.300}} '
                           'cpu_worst_ms={{setup=0.004 depth=0.200 ui=0.005 render=0.050 export=0.040}} gpu_frames=0 '
                           'gpu_ms mean/max={{total=0.000/0.000 inputs=0.000/0.000}} gpu_profile=disabled '
                           'dropped_fence_pending=0 dropped_unresolved=0 incomplete=0 ui_layer={{copies={} skipped={} '
                           'offers={} presents_since_copy={{mean={:.2f} max={}}} skip_gap_ms={:.1f}}} '
                           'window_ms={}'.format(presents, copies, skipped, presents, mean, peak, gap, window_ms))

        def judged(lines, fps=90.0, timeline=()):
            session = report.parse(BASE + lines)
            session.stream_fps = fps
            session.stream_fps_timeline = list(timeline)
            return {c.name: c for c in report.evaluate(session)}
        # FG on (The Witcher 3 10-07: ~95 Presents/s, a copy per real frame, ~47/s): one skipped copy leaves the layer
        # unrefreshed for two real frames, ~43 ms, so streamed frames read a layer a real frame older than designed.
        fg = judged([timing('10:00:12', 470, 30, gap=42.6)])['UI layer copies']
        self.assertEqual(fg.status, 'WARN')
        self.assertEqual(fg.times, ['10:00:02-10:00:12 (10.0 s): skipped 30 of 500 copies, longest refresh gap 42.6 ms '
                                    'of a 11.1 ms stream frame (95 Presents/s, presents_since_copy mean 3.60 max 6)'])
        # An uncapped burst (~600 clears/s) skipping three of four copies costs ~3 ms: INFO, alone in its window or
        # sharing one with 8 s of FG-on play at 47 copies/s, so the window's placement and averages change nothing.
        burst = judged([timing('10:00:04', 300, 900, gap=3.4, presents=1200, window_ms=2000)])['UI layer copies']
        shared = judged([timing('10:00:12', 676, 900, gap=3.4, presents=1960)])['UI layer copies']
        for check in (burst, shared):
            self.assertEqual((check.status, check.detail),
                             ('INFO', '1 timing window skipped layer copies (a full ring): 1 every refresh gap within '
                                      'a stream frame'))
        self.assertIn('longest refresh gap 3.4 ms of a 11.1 ms stream frame', shared.times[0])
        # A high rate is no excuse for a long gap (140 fps without FG, isolated skips of 30% of copies: ~14 ms).
        self.assertEqual(judged([timing('10:00:12', 980, 420, gap=14.3, presents=1400)])['UI layer copies'].status,
                         'WARN')
        # The stream frame is the one at the window's start: 12.5 ms is within a 72 fps frame, not a 90 fps one.
        self.assertEqual(judged([timing('10:00:12', 800, 100, gap=12.5)], 72.0, [(36000.0, 72.0)])
                         ['UI layer copies'].status, 'INFO')
        self.assertEqual(judged([timing('10:00:12', 800, 100, gap=12.5)])['UI layer copies'].status, 'WARN')
        # A ring that stayed full past the layer's 250 ms recency gate warns in any window, with or without the host
        # log: the layer was then no longer offered at all.
        stuck = {c.name: c for c in report.evaluate(report.parse(BASE + [timing('10:00:12', 0, 900, gap=9950.0)]))}
        self.assertEqual(stuck['UI layer copies'].status, 'WARN')
        self.assertIn('unrefreshed for 250 ms or more, after which it is no longer offered',
                      stuck['UI layer copies'].detail)
        # Skips before the export streamed are INFO, and so are skips without the host log's stream rate.
        early = judged([timing('10:00:01', 40, 10, gap=60.0, window_ms=1000)])['UI layer copies']
        self.assertEqual(early.status, 'INFO')
        self.assertTrue(early.times[0].endswith(', not streamed'), early.times[0])
        unknown = run(BASE + [timing('10:00:12', 470, 30, gap=42.6)])['UI layer copies']
        self.assertEqual((unknown.status, unknown.detail),
                         ('INFO', '1 timing window skipped layer copies (a full ring): 1 stream rate unknown (pass '
                                  '--host-log to judge them)'))
        self.assertIn('longest refresh gap 42.6 ms (95 Presents/s', unknown.times[0])
        # No skip passes; a session whose layer never copied has no check.
        clean = judged([timing('10:00:12', 500, 0), timing('10:00:22', 480, 0)])['UI layer copies']
        self.assertEqual((clean.status, clean.detail), ('PASS', 'no layer copy skipped in 2 timing windows'))
        self.assertNotIn('UI layer copies', judged([timing('10:00:12', 0, 0)]))
        # The line's own window length (a runtime reset's last window) and gap.
        session = report.parse(BASE + [timing('10:00:12', 500, 0),
                                       timing('10:00:18', 1000, 350, gap=3.4, window_ms=5700)])
        self.assertEqual([(w[1], w[8]) for w in session.layer_windows], [(10.0, 0.0), (5.7, 3.4)])

    def test_ui_layer_age_counts_presents_beyond_the_frames_own(self):
        def judged(*windows):
            lines = [line(f'10:00:{12 + 10 * i}', '[Sunshine 3D] Sunshine Game 3D timing: presents={} cpu_ms={{mean=0.125 '
                          'max=0.300}} gpu_frames=0 gpu_ms mean/max={{total=0.000/0.000 inputs=0.000/0.000}} ui_layer={{'
                          'copies={} skipped=0 offers={} presents_since_copy={{mean={:.2f} max={}}} skip_gap_ms=0.0}} '
                          'window_ms=10000'.format(*w)) for i, w in enumerate(windows)]
            return {c.name: c for c in report.evaluate(report.parse(BASE + lines))}.get('UI layer age')
        # Stellar Blade, HDR without FG: the copies ran on another queue than the presenting one and waited for the
        # add-on's fence, three Presents where one is possible.
        late = judged((1090, 1090, 1090, 2.98, 3), (1100, 1100, 1100, 1.0, 1))
        self.assertEqual(late.status, 'INFO')
        self.assertIn('1.0 Presents (9 ms) later than their frames allow', late.detail)
        self.assertEqual(late.times[0], '10:00:02-10:00:12 (10.0 s): presents_since_copy mean 2.98 max 3, 1090 Presents '
                                        'offered 1090 copies')
        # In the first Present after each copy; with frame generation every Present of a frame shares its copy.
        for early in ((1090, 1090, 1090, 1.02, 2), (840, 420, 840, 1.5, 2), (1600, 400, 1600, 2.5, 4)):
            self.assertEqual(judged(early).status, 'PASS', early)
        self.assertIn('2.0 Presents (24 ms) later', judged((840, 420, 840, 3.5, 5)).detail)
        # A window without the layer says nothing.
        self.assertIsNone(judged((600, 0, 0, 0.0, 0)))

    def test_a_full_ring_is_judged_by_its_refresh_gap(self):
        # The Witcher 3 10-07: the ring first filled as the quitting game jumped from ~66 to ~590 Presents/s. The
        # once-only full-ring line is the UI layer copies check's, not a log warning. Copies skipped after the last
        # timing line are named as uncounted rather than called harmless; a window that counted them is judged by the
        # longest refresh gap the skips left (the counts are illustrative: ~3.6 s of FG-off play at ~66/s, then the
        # ~590/s exit).
        def timing(t, presents, copies, skipped, peak, gap, window_ms):
            return (f'{t} [69628] | INFO  | [Sunshine 3D] Sunshine Game 3D timing: presents={presents} cpu_ms={{'
                    'mean=0.128 max=1.329} cpu_worst_ms={setup=0.004 depth=1.220 ui=0.005 render=0.052 export=0.048} '
                    'gpu_frames=0 gpu_ms mean/max={total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled '
                    f'dropped_fence_pending=0 dropped_unresolved=0 incomplete=0 ui_layer={{copies={copies} '
                    f'skipped={skipped} offers={presents} presents_since_copy={{mean=3.51 max={peak}}} '
                    f'skip_gap_ms={gap} targets_dropped=0}} window_ms={window_ms}')
        start = [
            '00:26:58:777 [54104] | INFO  | Registered add-on "Sunshine 3D" v0.0.0.0 using ReShade API version 20.',
            '00:27:11:511 [50588] | INFO  | [Sunshine 3D] Sunshine Game 3D: add-on GPU renderer ready (no FX file '
            'required)',
            '00:27:11:932 [69628] | INFO  | [Sunshine 3D] Sunshine SBS: generation 1, 7680x2160 full SBS, DXGI 24, '
            'D3D12, PQ HDR10, protocol 4 (source color 3)',
            timing('00:29:16:357', 912, 547, 0, 5, '0.0', 10000),
            '00:29:19:747 [69628] | INFO  | [Sunshine 3D] Sunshine UI layer: every live copy is offered, held or still '
            'being read; skipping a layer copy, the offered copy stays offered (logged once; the timing line counts '
            'skipped copies and their longest refresh gap)',
        ]

        def judged(lines):
            session = report.parse(lines)
            session.stream_fps = 90.0
            return {c.name: c for c in report.evaluate(session)}
        checks = judged(start)
        self.assertNotIn('Log warnings', checks)
        self.assertEqual((checks['UI layer copies'].status, checks['UI layer copies'].detail),
                         ('INFO', 'no layer copy skipped in 1 timing window; copies skipped from 00:29:19, after the '
                                  'last timing line, were not counted in any logged window, so their refresh gap is '
                                  'unknown (the process ended first)'))
        # A runtime reset logs its partial window, gap included: whatever the window's rates, its verdict follows the
        # gap the skips left.
        reset = ('00:29:22:048 [69628] | INFO  | [Sunshine 3D] Sunshine SBS: export inactive (runtime_reset, routine); '
                 'waiting for a valid focused technique')
        for gap, status in (('3.4', 'INFO'), ('15.3', 'WARN')):
            checks = judged(start + [timing('00:29:22:047', 1530, 780, 750, 9, gap, 5690), reset])
            self.assertNotIn('Log warnings', checks)
            self.assertEqual(checks['UI layer copies'].status, status, checks['UI layer copies'].detail)
            self.assertNotIn('not counted', checks['UI layer copies'].detail)

    def test_ui_layer_targets_dropped_are_parsed_and_reported(self):
        # C12: a timing line's layer group counts the qualifying clears the tracker dropped with every entry taken;
        # its window and gap still parse, and the drops are an INFO check of their own.
        def timing(t, dropped):
            return line(t, '[Sunshine 3D] Sunshine Game 3D timing: presents=600 cpu_ms={mean=0.125 max=0.300} '
                           'cpu_worst_ms={setup=0.004 depth=0.200 ui=0.005 render=0.050 export=0.040} gpu_frames=0 '
                           'gpu_ms mean/max={total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled '
                           'dropped_fence_pending=0 dropped_unresolved=0 incomplete=0 ui_layer={copies=600 skipped=0 '
                           'offers=600 presents_since_copy={mean=1.00 max=1} skip_gap_ms=0.0 '
                           f'targets_dropped={dropped}}} window_ms=8000')
        session = report.parse(BASE + [timing('10:00:12', 40), timing('10:00:22', 0)])
        self.assertEqual([w[1] for w in session.layer_windows], [8.0, 8.0])
        self.assertEqual(session.layer_targets_dropped, [(session.layer_targets_dropped[0][0], 40)])
        checks = {c.name: c for c in report.evaluate(session)}
        self.assertEqual(checks['UI layer targets'].status, 'INFO')
        self.assertIn('40 qualifying clears in 1 timing windows', checks['UI layer targets'].detail)
        quiet = report.evaluate(report.parse(BASE + [timing('10:00:12', 0)]))
        self.assertNotIn('UI layer targets', {c.name for c in quiet})

    def test_counted_inexact_difference_is_reported(self):
        # A Present-counted pair's partial difference is validated by its own pixels (V2): informative.
        checks = run(BASE + [counters('10:00:12', {**CLEAN_COUNTERS, 'inexact_difference': 4})])
        self.assertEqual(checks['UI inexact difference'].status, 'INFO')
        self.assertEqual(checks['UI inexact difference'].detail,
                         '4 frames (5.0% of detection frames) decided a HUD-less difference from a Present-counted '
                         'pair, validated by its own pixels (V2)')
        self.assertEqual(run(BASE + [counters('10:00:12', CLEAN_COUNTERS)])['UI inexact difference'].status, 'PASS')

    @staticmethod
    def gate(t, batch, real, generated=0):
        """A 'Sunshine UI capture gate' line's HUD-less pairing counts (game3d_ui_input_provider.cpp)."""
        return line(t, '[Sunshine 3D] Sunshine UI capture gate: runtime=0000000000000001 request_generation=1 '
                       'wanted={epoch=4 revision=4 viewport=0 device=5 size=3840x2160 kinds=0xf} hook={state=admitted '
                       'epoch=4 revision=4 viewport=0 sequence=1 tick=1 kinds=0x8 matches=1} boundary=1 attempted=1 '
                       f'recorded=1 hudless_presents={{batch={batch} real={real} late=0 generated={generated} '
                       'reoffered=0 stale=0 other=0 none=0}; gate metadata does not authorize pixels')

    def test_hogwarts_hudless_only_session(self):
        # Hogwarts Legacy 10-05 tagged only HUDLessColor: no same-batch Backbuffer pair, so its exact full change-sets
        # (6) came from Present-counted pairs, and whole gameplay seconds were flat. Only a same-batch pair is exact.
        flat = {**CLEAN_COUNTERS, 'decided.10': 50, 'decided.6': 10}
        counted = run(BASE + [self.gate('10:00:06', 0, 551), counters('10:00:12', flat)])
        self.assertEqual(counted['UI full frame pairing'].status, 'FAIL')
        self.assertIn('no same-batch Backbuffer pair (551 Present-counted HUD-less pairings, 0 same-batch)',
                      counted['UI full frame pairing'].detail)
        batch = run(BASE + [self.gate('10:00:06', 300, 39), counters('10:00:12', flat)])
        self.assertNotIn('UI full frame pairing', batch)
        # FG on at 4x: every Present held without a real-frame decision. Counters advance only when a sample commits,
        # so the window runs from the counter line that last advanced.
        fg_on = line('10:00:05', '[Sunshine 3D] Sunshine Streamline frame generation: viewport=0 mode=1 '
                                 'generated_frames=3 supported=1 success=1')
        start = {'auto_frames': 100, 'detection_frames': 100, 'samples': 3}
        held = {'auto_frames': 1100, 'detection_frames': 140, 'held.none': 960, 'samples': 4}
        checks = run(BASE + [fg_on, counters('10:00:06', start), counters('10:00:10', start),
                             counters('10:00:20', held)])
        check = checks['UI holds without a decision']
        self.assertEqual(check.status, 'FAIL')
        self.assertEqual(check.times,
                         ['10:00:06-10:00:20 (14 s) FG on: 96% of 1000 Auto frames held without a decision'])
        brief = {'auto_frames': 200, 'detection_frames': 140, 'held.none': 60, 'samples': 4}
        warned = run(BASE + [counters('10:00:06', start), counters('10:00:09', brief)])['UI holds without a decision']
        self.assertEqual((warned.status, warned.times[0][:26]), ('WARN', '10:00:06-10:00:09 (3 s) FG'))
        self.assertEqual(run(BASE + [counters('10:00:12', CLEAN_COUNTERS)])['UI holds without a decision'].status,
                         'PASS')
        # The gap's pending lines carry their own FG state and the last sample's reason.
        unprotected = ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x48, 0x0, layer=(1000, 0), reason='gate_no_hold',
                         refused='ui_layer')
        searching = [ui(t, 0, 0, (0, 0, 0, 0), 0x0, 0x0, detection='searching', fg=1)
                     for t in ('10:00:08', '10:00:14')]
        gaps = run(BASE + [unprotected] + searching)['UI protection gaps']
        self.assertTrue(gaps.times[0].endswith('FG on: searching; last sample: UI layer covers 100% (not accepted or '
                                               'set aside); current alpha covers 100% (not accepted) (reason gate no '
                                               'hold: UI layer)'), gaps.times)

    def test_session_end_cost_and_settling_status(self):
        # An Unreal game ends its process after ReShade tore its runtimes down but before ReShade's own exit line.
        teardown = line('10:00:16', 'Destroyed runtime environment on runtime 00000001F5873510 (ReShade.ini).')
        self.assertEqual(report.parse(BASE + [teardown]).teardown, 36016.0)
        # Every timing window counts: Present-weighted CPU mean and the maximum over all windows.
        timing = [line(t, f'[Sunshine 3D] Sunshine Game 3D timing: presents={n} cpu_ms={{mean={mean} max={peak}}} '
                       'gpu_frames=0 gpu_ms mean/max={total=0.00/0.00} gpu_profile=disabled')
                  for t, n, mean, peak in (('10:00:06', 100, '0.40', '900.0'), ('10:00:16', 300, '0.20', '0.5'))]
        self.assertEqual(run(BASE + timing)['Game 3D cost'].detail,
                         'CPU 0.25 ms mean (900.0 max) over 400 Presents; GPU timing off (Diagnostics=0)')
        # A capture status while the export starts is the source settling; later ones warn.
        settling = line('10:00:03', '[Sunshine 3D] Sunshine Streamline depth: conflicting_state; viewport=0')
        later = line('10:00:12', '[Sunshine 3D] Sunshine Streamline depth: conflicting_state; viewport=0')
        self.assertEqual(run(BASE + [settling])['Capture status'].status, 'INFO')
        status = run(BASE + [settling, later])['Capture status']
        self.assertEqual((status.status, status.detail, status.times),
                         ('WARN', 'conflicting_state 1; 1 more while settling',
                          ['10:00:12 Streamline conflicting_state']))
        # Every API depth provider's statuses count (Stellar Blade's depth comes through NGX); the NGX periodic
        # summary line is no status.
        ngx = line('10:00:13', '[Sunshine 3D] Sunshine NGX depth: incomplete_state; viewport=0')
        api = line('10:00:14', '[Sunshine 3D] Sunshine API depth: conflicting_state; capture=1; using generic depth '
                               'fallback')
        summary = line('10:00:15', '[Sunshine 3D] Sunshine NGX depth: confirmed_features=1 capture_eligible=1 '
                                   'recovered_features=0 evaluations=4 nominations=4 copy_recorded=4 metadata_only=0 '
                                   'fg_owned=0')
        status = run(BASE + [ngx, api, summary])['Capture status']
        self.assertEqual((status.status, status.times),
                         ('WARN', ['10:00:13 NGX incomplete_state', '10:00:14 API conflicting_state']))

    def test_host_lines_from_another_session_are_not_counted(self):
        with TemporaryDirectory() as folder:
            host = Path(folder) / 'sunshine.log'
            host.write_text('[2026-10-01 09:00:00.000]: Info: ReShade SBS connected: process 1, 7680x2160\n'
                            '[2026-10-01 10:00:05.000]: Warning: NvEnc: picture waited 120 ms; '
                            'input_producer=done_by_99ms (encoder-side delay)\n', encoding='utf-8')
            checks = {c.name: c for c in report.host_checks(host, datetime(2026, 10, 1, 10, 0, 0),
                                                            datetime(2026, 10, 1, 10, 0, 20))}
            self.assertEqual(checks['Host link'].status, 'WARN')
            self.assertEqual(checks['Encoder stalls'].times, ['10:00:05 encoder-side'])
            other = report.host_checks(host, datetime(2026, 9, 30, 23, 0), datetime(2026, 9, 30, 23, 5))
            self.assertEqual([c.name for c in other], ['Host log'])

    def test_scaled_and_fitted_host_sizes_are_info_and_a_refused_one_fails(self):
        with TemporaryDirectory() as folder:
            host = Path(folder) / 'sunshine.log'
            host.write_text(
                '[2026-10-01 10:00:01.000]: Info: ReShade SBS connected: process 1, 3840x1080\n'
                "[2026-10-01 10:00:02.000]: Info: ReShade SBS: game eyes 1920x1200 are fitted into the stream's "
                '1920x1080 eyes at 1728x1080+96+0 (pillarboxed, different aspect ratio). Run the game at 1920x1080 to '
                'fill the stream.\n'
                "[2026-10-01 10:00:03.000]: Info: ReShade SBS: game eyes 2560x1440 are scaled to the stream's "
                '1920x1080 eyes. Run the game at 1920x1080 for native sharpness.\n'
                "[2026-10-01 10:00:04.000]: Warning: ReShade SBS: game eyes 1920x1080 cannot fill the stream's "
                '1920x3240 eyes: an undistorted fit would cover less than half of each eye (or the raster is too '
                'small or odd); staying in 2D.\n', encoding='utf-8')
            sizes = [c for c in report.host_checks(host, datetime(2026, 10, 1, 10, 0, 0),
                                                   datetime(2026, 10, 1, 10, 0, 20)) if c.name == 'Host size']
            self.assertEqual([c.status for c in sizes], ['INFO', 'INFO', 'FAIL'])
            self.assertIn('fitted into', sizes[0].detail)

    def test_an_nvenc_stall_counts_once_by_its_last_line(self):
        # E33 10-06: each stalled frame logged its warning and then its completion line, and the report counted 6
        # stalls for 3 frames. A stall is one per frame, classified by its last line; frame numbers far apart in time
        # (a new encoder session) are separate stalls.
        with TemporaryDirectory() as folder:
            host = Path(folder) / 'sunshine.log'
            host.write_text(
                '[2026-10-01 10:00:01.000]: Info: ReShade SBS connected: process 1, 7680x2160\n'
                '[2026-10-01 10:00:05.000]: Warning: NvEnc: frame 120 exceeded the 100 ms completion wait; '
                'its input is still being produced; input_producer=pending_at_101ms (upstream GPU delay)\n'
                '[2026-10-01 10:00:05.200]: Info: NvEnc: frame 120 completed after soft timeout in 180 ms; '
                'input_producer=done_by_99ms (finished before the first check; encoder or upstream)\n'
                '[2026-10-01 10:00:09.000]: Warning: NvEnc: frame 340 exceeded the 100 ms completion wait; '
                'allowing up to 250 ms total; input_producer=done_at_120ms (upstream GPU delay)\n'
                '[2026-10-01 10:00:09.100]: Error: NvEnc: frame 340 encode wait timeout after 260 ms; x; '
                'input_producer=done_at_120ms (upstream GPU delay)\n'
                '[2026-10-01 10:00:18.000]: Info: NvEnc: frame 120 completed after soft timeout in 140 ms; '
                'input_producer=done_by_99ms (finished before the first check; encoder or upstream)\n',
                encoding='utf-8')
            checks = {c.name: c for c in report.host_checks(host, datetime(2026, 10, 1, 10, 0, 0),
                                                            datetime(2026, 10, 1, 10, 0, 20))}
            stalls = checks['Encoder stalls']
            self.assertEqual((stalls.status, stalls.detail), ('WARN', '3'))
            # Each lists its length; frame 340's encoder ran 140 ms past its input before timing out.
            self.assertEqual(stalls.times, ['10:00:05 encoder-side 180 ms',
                                            '10:00:09 upstream GPU + encoder-side 260 ms timed out',
                                            '10:00:18 encoder-side 140 ms'])

    def test_an_upstream_stall_at_the_games_fg_switch_or_reset_is_info(self):
        # W3 10-07: the game lost focus and switched frame generation off; the GPU then ran the host's conversion
        # 165 ms late, and the encoder finished as soon as its input did. The game's own GPU reconfiguration delayed
        # one picture by design. Only a completed upstream stall near such a line is explained: one with no
        # transition near it (E33 10-06), an encoder-side one or a timeout still warns.
        w3 = ('[2026-10-07 20:57:32.474]: Warning: NvEnc: frame 12195 exceeded the 100 ms completion wait; its input '
              'is still being produced, so the encoder\'s 250 ms budget starts when the input completes (2000 ms at '
              'most); input_producer=pending_at_100ms (upstream GPU delay)\n'
              '[2026-10-07 20:57:32.539]: Info: NvEnc: frame 12195 completed after soft timeout in 165 ms; '
              'input_producer=done_at_165ms (upstream GPU delay)\n')
        lines = [
            '20:57:32:276 [43624] | INFO  | [Sunshine 3D] Sunshine SBS: export inactive (not_foreground, routine); '
            'waiting for a valid focused technique',
            '20:57:32:302 [43624] | INFO  | [Sunshine 3D] Sunshine Streamline frame generation: viewport=348957 '
            'mode=0 generated_frames=1 supported=1 success=1',
        ]
        transitions = report.gpu_transitions(report.parse(lines))
        self.assertEqual([(round(t, 3), label) for t, label in transitions], [(75452.302, 'FG off')])
        start, end = datetime(2026, 10, 7, 20, 55, 21), datetime(2026, 10, 7, 20, 57, 40)
        with TemporaryDirectory() as folder:
            host = Path(folder) / 'sunshine.log'
            host.write_text(w3, encoding='utf-8')
            stalls = {c.name: c for c in report.host_checks(host, start, end, transitions)}['Encoder stalls']
            self.assertEqual((stalls.status, stalls.times),
                             ('INFO', ['20:57:32 upstream GPU 165 ms at FG off 20:57:32']))
            self.assertIn('of at most 250 ms', stalls.detail)
            # Focus loss alone explains nothing: the host's own switch to the desktop is its work.
            focus = report.gpu_transitions(report.parse(lines[:1]))
            stalls = {c.name: c for c in report.host_checks(host, start, end, focus)}['Encoder stalls']
            self.assertEqual((stalls.status, stalls.times), ('WARN', ['20:57:32 upstream GPU 165 ms']))
            # A runtime reset 1.9 s after the stall explains it (the add-on's line can follow the event); 2.1 s
            # before it does not.
            reset = [(75454.4, 'runtime reset')]
            stalls = {c.name: c for c in report.host_checks(host, start, end, reset)}['Encoder stalls']
            self.assertEqual(stalls.times, ['20:57:32 upstream GPU 165 ms at runtime reset 20:57:34'])
            stalls = {c.name: c for c in report.host_checks(host, start, end, [(75450.3, 'FG on')])}['Encoder stalls']
            self.assertEqual(stalls.status, 'WARN')
            # E33 10-06: upstream stalls with no FG switch or reset near them still warn, beside an explained one; so
            # do an encoder-side stall and a timeout at the switch itself.
            host.write_text(
                w3
                + '[2026-10-07 20:57:36.000]: Warning: NvEnc: frame 12500 exceeded the 100 ms completion wait; '
                'input_producer=pending_at_100ms (upstream GPU delay)\n'
                '[2026-10-07 20:57:36.103]: Info: NvEnc: frame 12500 completed after soft timeout in 203 ms; '
                'input_producer=done_at_203ms (upstream GPU delay)\n'
                '[2026-10-07 20:57:38.000]: Warning: NvEnc: frame 12700 exceeded the 100 ms completion wait; '
                'allowing up to 250 ms total; input_producer=done_by_99ms (finished before the first check; encoder '
                'or upstream)\n', encoding='utf-8')
            transitions = [(75452.302, 'FG off'), (75459.0, 'FG on')]
            stalls = {c.name: c for c in report.host_checks(host, start, end, transitions)}['Encoder stalls']
            self.assertEqual((stalls.status, stalls.detail, stalls.times),
                             ('WARN', "2; 1 more upstream GPU at the game's FG switches or resets",
                              ['20:57:36 upstream GPU 203 ms', '20:57:38 encoder-side at FG on 20:57:39']))
            host.write_text(
                '[2026-10-07 20:57:32.474]: Warning: NvEnc: frame 12195 exceeded the 100 ms completion wait; '
                'input_producer=pending_at_100ms (upstream GPU delay)\n'
                '[2026-10-07 20:57:34.474]: Error: NvEnc: frame 12195 encode wait timeout after 2000 ms; x; '
                'input_producer=pending_at_2000ms (upstream GPU delay)\n', encoding='utf-8')
            stalls = {c.name: c for c in report.host_checks(host, start, end, transitions)}['Encoder stalls']
            self.assertEqual((stalls.status, stalls.times),
                             ('WARN', ['20:57:32 upstream GPU 2000 ms timed out at FG off 20:57:32']))

    def test_a_transition_explains_only_a_short_completed_upstream_stall(self):
        # Review of the 10-07 rule: a transition explains a picture frozen no longer than the encoder's 250 ms
        # budget, and only when the encoder finished within two 25 ms polls of its input. Stellar Blade 10-06 froze
        # 690 ms at FG on; an encoder that ran 245 ms past its input, a removed device or a failed wait at the switch,
        # and a stall the log never ends all still warn, each with its length and the transition named.
        start, end = datetime(2026, 10, 7, 20, 55, 21), datetime(2026, 10, 7, 20, 57, 59)
        transitions = [(75452.302, 'FG off')]
        warn = ('[2026-10-07 20:57:32.474]: Warning: NvEnc: frame 12195 exceeded the 100 ms completion wait; its input '
                'is still being produced; input_producer=pending_at_100ms (upstream GPU delay)\n')
        cases = {
            'Info: NvEnc: frame 12195 completed after soft timeout in 250 ms; input_producer=done_at_210ms '
            '(upstream GPU delay)': ('INFO', '20:57:32 upstream GPU 250 ms at FG off 20:57:32'),
            'Info: NvEnc: frame 12195 completed after soft timeout in 690 ms; input_producer=done_at_690ms '
            '(upstream GPU delay)': ('WARN', '20:57:32 upstream GPU 690 ms at FG off 20:57:32'),
            'Info: NvEnc: frame 12195 completed after soft timeout in 350 ms; input_producer=done_at_105ms '
            '(upstream GPU delay)': ('WARN', '20:57:32 upstream GPU + encoder-side 350 ms at FG off 20:57:32'),
            'Info: NvEnc: frame 12195 completed after soft timeout in 160 ms; input_producer=done_at_105ms '
            '(upstream GPU delay)': ('WARN', '20:57:32 upstream GPU + encoder-side 160 ms at FG off 20:57:32'),
            'Error: NvEnc: frame 12195 device removed during encode wait after 520 ms; native_wait=0x00000000, '
            'native_error=0x00000000, device_removed_reason=0x887a0006': (
                'WARN', '20:57:32 upstream GPU 520 ms failed at FG off 20:57:32'),
            'Error: NvEnc: frame 12195 completion event wait failed after 130 ms; native_wait=0xffffffff': (
                'WARN', '20:57:32 upstream GPU 130 ms failed at FG off 20:57:32'),
            None: ('WARN', '20:57:32 upstream GPU at FG off 20:57:32'),
        }
        with TemporaryDirectory() as folder:
            host = Path(folder) / 'sunshine.log'
            for last, expected in cases.items():
                host.write_text(warn + (f'[2026-10-07 20:57:33.000]: {last}\n' if last else ''), encoding='utf-8')
                stalls = {c.name: c for c in report.host_checks(host, start, end, transitions)}['Encoder stalls']
                self.assertEqual((stalls.status, stalls.times[0]), expected, last)
            # A failure with no warning before it is a stall of its own.
            host.write_text('[2026-10-07 20:57:32.600]: Error: NvEnc: frame 12195 device removed during encode wait '
                            'after 90 ms; native_wait=0x00000000\n', encoding='utf-8')
            stalls = {c.name: c for c in report.host_checks(host, start, end, transitions)}['Encoder stalls']
            self.assertEqual((stalls.status, stalls.times),
                             ('WARN', ['20:57:32 unknown 90 ms failed at FG off 20:57:32']))

    def test_a_stall_names_its_nearest_transition(self):
        # Stellar Blade 10-06: the stall at 13:45:56.980 came 1.49 s after a runtime reset and 0.59 s after FG on.
        start, end = datetime(2026, 10, 6, 13, 45, 0), datetime(2026, 10, 6, 13, 47, 0)
        transitions = [(13 * 3600 + 45 * 60 + 55.417, 'runtime reset'), (13 * 3600 + 45 * 60 + 56.390, 'FG on')]
        with TemporaryDirectory() as folder:
            host = Path(folder) / 'sunshine.log'
            host.write_text(
                '[2026-10-06 13:45:56.980]: Warning: NvEnc: frame 4211 exceeded the 100 ms completion wait; '
                'input_producer=pending_at_99ms (upstream GPU delay)\n'
                '[2026-10-06 13:45:56.993]: Info: NvEnc: frame 4211 completed after soft timeout in 112 ms; '
                'input_producer=done_at_112ms (upstream GPU delay)\n', encoding='utf-8')
            stalls = {c.name: c for c in report.host_checks(host, start, end, transitions)}['Encoder stalls']
            self.assertEqual((stalls.status, stalls.times),
                             ('INFO', ['13:45:56 upstream GPU 112 ms at FG on 13:45:56']))

    def test_e33_title_depth_pause_and_scene_wait_are_the_games_own(self):
        # E33 10-22 session B, the title screen (real lines): NGX evaluated DLSS while the scene behind the title
        # rendered, so its depth was fresh, but the raw controller accepted no sample from it for 20 s. Leaving the
        # title, the game ran no DLSS for 828 ms (no active depth view) and resumed with its own history reset
        # (current_reset=1); the controller then had its reference within a second. The pause and the wait are the
        # game's own: INFO, each listed.
        checks = run(E33B_TITLE)
        self.assertEqual(checks['Depth'].status, 'PASS')
        self.assertEqual((checks['Depth paused by the game'].status, checks['Depth paused by the game'].times),
                         ('INFO', ['14:35:30.766-14:35:31.598 (828 ms) retained_depth_expired, NGX '
                                   'selection=inactive_views (the game supplied no depth)']))
        self.assertEqual(checks['Placement flat'].status, 'PASS')
        waited = checks['Placement waited for the scene']
        self.assertEqual((waited.status, waited.times),
                         ('INFO', ['14:35:10.016-14:35:32.770 raw calibrating (21.9 s with depth), game scene reset '
                                   '14:35:31.598']))
        # Without the game's reset neither is the game's own: the loss is a depth gap and the run a flat window.
        no_reset = [x.replace('current_reset=1', 'current_reset=0') for x in E33B_TITLE]
        checks = run(no_reset)
        self.assertEqual(checks['Depth'].status, 'WARN')
        self.assertNotIn('Depth paused by the game', checks)
        self.assertEqual(checks['Placement flat'].status, 'WARN')
        self.assertNotIn('Placement waited for the scene', checks)
        # A loss the add-on had a depth view for (its own capture failing) is not the game pausing DLSS.
        own = [x.replace('selection=inactive_views', 'selection=completed_already_consumed') for x in E33B_TITLE]
        self.assertEqual(run(own)['Depth'].status, 'WARN')
        # Placement more than the settle time (and the log gate) after the reset did not come from the new scene.
        late = [x.replace('14:35:32:770', '14:35:35:700') if 'raw automation: ready' in x else x for x in E33B_TITLE]
        self.assertEqual(run(late)['Placement flat'].status, 'WARN')
        # A controller in an error state was not waiting for a reference.
        error = E33B_TITLE[:4] + [E33B_TITLE[3].replace('14:35:10:016', '14:35:20:000').replace(
            'automation: calibrating;', 'automation: invalid_source;')] + E33B_TITLE[4:]
        checks = run(error)
        self.assertEqual(checks['Placement flat'].status, 'WARN')
        self.assertNotIn('Placement waited for the scene', checks)

    def test_frame_generation_sessions_count_reused_depth_as_depth(self):
        # E33 10-22 session A at 4x frame generation (real lines): a quarter of the publications carry fresh depth
        # and the rest bounded reuse of it. The depth checks began only once more than half were fresh, so a session
        # that started with FG on had none, and its 13:47:15 loss went unreported.
        checks = run(E33_DEPTH_LOSS)
        self.assertEqual((checks['Depth'].status, checks['Depth'].times),
                         ('WARN', ['13:47:15.502-13:47:17.373 (1859 ms) retained_depth_expired, Streamline '
                                   'selection=inactive_views (the game supplied no depth)']))
        self.assertIn('fresh from 13:47:14', checks['Depth'].detail)
        # Reused depth alone, with no fresh depth at all, has not started.
        reused = [x.replace('published_fresh_depth=476', 'published_fresh_depth=336') for x in E33_DEPTH_LOSS]
        self.assertEqual(run(reused)['Depth'].status, 'FAIL')

    def test_a_slow_present_without_a_named_step_is_a_hitch(self):
        # E33 10-22 session B (real lines): the window to 14:36:27 had a 47 ms Present in its render section, which
        # had no named step, and the report said 'Present hitches: none'. An FG switch lies in that window, so it is
        # expected there, and listed.
        checks = run(BASE + E33B_RENDER_HITCH)
        self.assertEqual((checks['Present hitches'].status, checks['Present hitches'].times),
                         ('PASS', ['14:36:27 render section (no step named; the slowest Present of 14:36:17-14:36:27) '
                                   '47.3 ms']))
        # Without a transition in the window it warns.
        checks = run(BASE + E33B_RENDER_HITCH[1:])
        self.assertEqual(checks['Present hitches'].status, 'WARN')
        self.assertEqual(checks['Present hitches'].times,
                         ['14:36:27 render section (no step named; the slowest Present of 14:36:17-14:36:27) 47.3 ms'])
        # A named step in the window accounts for its slowest Present.
        named = line('14:36:20', hitch('stereo render', '47.0') + ' vram_local_mib=9000/14000 nonlocal_mib=200',
                     'WARN')
        checks = run(BASE + E33B_RENDER_HITCH[1:] + [named])
        self.assertEqual(checks['Present hitches'].times, ['14:36:20 stereo render 47.0 ms'])
        # A window whose slowest Present stayed under the hitch threshold is none.
        quick = [E33B_RENDER_HITCH[1].replace('max=47.306', 'max=7.990')]
        self.assertEqual(run(BASE + quick)['Present hitches'].detail, 'none')

    def test_vram_samples_warn_only_at_events_under_pressure(self):
        # The add-on's 10 s VRAM line (game3d_vram.h, its unit test's exact format) and the latest sample on a depth
        # loss: a loss at 15350 of a 15400 MiB budget came under pressure; the window alone (over budget for 250 ms,
        # with nothing visible) is INFO. A log without samples has neither check.
        window = line('10:00:12', '[Sunshine 3D] Sunshine Game 3D VRAM: local_mib={usage=15100 budget=15000} '
                                  'nonlocal_mib={usage=400 budget=60000} window={samples=2 max_usage_mib=15100 '
                                  'min_budget_mib=15000 min_headroom_mib=-100 over_budget_ms=250 budget_changes=0} '
                                  'window_ms=10000')
        lost = line('10:00:13', '[Sunshine 3D] Sunshine depth readiness: lost reason=retained_depth_expired '
                                'runtime=0x1 present=10 unavailable_ms=0 suppressed_episodes=0; provider=NGX '
                                'selection=inactive_views status=stale consumer=x consumer_loss=none cookie=0 '
                                'slot_invalid=0 vram_local_mib=15350/15400 nonlocal_mib=410')
        checks = run(BASE + [window])
        self.assertNotIn('VRAM pressure', checks)
        self.assertEqual(checks['Video memory'].status, 'INFO')
        self.assertIn('peaked at 15100 MiB', checks['Video memory'].detail)
        self.assertIn('as low as -100 MiB; 250 ms over budget', checks['Video memory'].detail)
        checks = run(BASE + [window, lost])
        self.assertEqual((checks['VRAM pressure'].status, checks['VRAM pressure'].times),
                         ('WARN', ['10:00:13.000 depth loss at 15350/15400 MiB']))
        roomy = lost.replace('15350/15400', '14000/15400')
        self.assertNotIn('VRAM pressure', run(BASE + [window, roomy]))
        # A recovery line's sample is not an event.
        recovered = lost.replace('lost reason=retained_depth_expired', 'recovered reason=fresh_copy')
        self.assertNotIn('VRAM pressure', run(BASE + [window, recovered]))
        self.assertNotIn('Video memory', run(BASE))
        gap = report.parse([line('10:00:14', '[Sunshine 3D] Sunshine Game 3D present gap: 343 ms since the previous '
                                             'Present; fg=1 foreground=0 suppressed=0 vram_local_mib=9000/14000 '
                                             'nonlocal_mib=200')])
        self.assertEqual(gap.present_gaps, [(36014.0, 343.0, True, False)])
        self.assertEqual(gap.vram_points, [(36014.0, 9000, 14000, 'present gap')])

    def test_an_upstream_stall_inside_the_games_own_freeze_is_info(self):
        # E33 10-22 session B (real host lines): frames 5931 and 8615 waited 229 and 341 ms for the host's own
        # conversion; the game presented nothing over either stall (240 and 343 ms Present gaps, the second as it lost
        # focus with FG on). The add-on now logs such gaps; a stall a game gap covers is the game holding the whole
        # GPU, unless video memory was under pressure at it. Before the gap lines both warned, as they still do here.
        start, end = datetime(2026, 10, 22, 14, 35, 2), datetime(2026, 10, 22, 14, 37, 4)
        fg_off = [(14 * 3600 + 36 * 60 + 30.880, 'FG off')]

        def gap(t, ms, foreground=1, vram='9618/14000'):
            return (f'{t} [41592] | INFO  | [Sunshine 3D] Sunshine Game 3D present gap: {ms} ms since the previous '
                    f'Present; fg=1 foreground={foreground} suppressed=0 vram_local_mib={vram} nonlocal_mib=208')
        gaps = [gap('14:35:58:940', 240), gap('14:36:30:861', 343, foreground=0)]

        def stalls(host_lines, game_lines):
            with TemporaryDirectory() as folder:
                host = Path(folder) / 'sunshine.log'
                host.write_text('\n'.join(host_lines) + '\n', encoding='utf-8')
                memory = report.game_memory(report.parse(game_lines))
                return {c.name: c for c in report.host_checks(host, start, end, fg_off, memory)}
        before = stalls(E33B_HOST_STALLS, [])['Encoder stalls']
        self.assertEqual((before.status, before.times),
                         ('WARN', ['14:35:58 upstream GPU 229 ms', '14:36:30 upstream GPU 341 ms at FG off 14:36:30']))
        froze = stalls(E33B_HOST_STALLS, gaps)['Encoder stalls']
        self.assertEqual((froze.status, froze.times),
                         ('INFO', ['14:35:58 upstream GPU 229 ms during a 240 ms game freeze (FG on before it)',
                                   '14:36:30 upstream GPU 341 ms at FG off 14:36:30 during a 343 ms game freeze (FG on '
                                   'before it, not foreground)']))
        self.assertIn('the game itself presented nothing', froze.detail)
        # A gap shorter than the stall, or one that ended before it did, does not cover it.
        for partial in (gap('14:35:58:940', 120), gap('14:35:58:800', 240)):
            checks = stalls(E33B_HOST_STALLS, [partial, gaps[1]])['Encoder stalls']
            self.assertEqual((checks.status, checks.times[0]), ('WARN', '14:35:58 upstream GPU 229 ms'))
        # Video memory under pressure at the stall, the game's or the host's, keeps it a warning.
        squeezed = stalls(E33B_HOST_STALLS, [gap('14:35:58:940', 240, vram='15350/15400'), gaps[1]])
        squeezed = squeezed['Encoder stalls']
        self.assertEqual((squeezed.status, squeezed.times[0]),
                         ('WARN', '14:35:58 upstream GPU 229 ms during a 240 ms game freeze (FG on before it) '
                                  'game VRAM 15350/15400 MiB'))
        host_vram = [x + ' host_vram_mib={local=5990/6000 nonlocal=300}' if 'frame 8615' in x else x
                     for x in E33B_HOST_STALLS]
        checks = stalls(host_vram, gaps)
        self.assertEqual((checks['Encoder stalls'].status, checks['Encoder stalls'].times),
                         ('WARN', ['14:36:30 upstream GPU 341 ms at FG off 14:36:30 during a 343 ms game freeze (FG on '
                                   'before it, not foreground) host VRAM 5990/6000 MiB']))
        self.assertEqual(checks['Host video memory'].detail, 'host local usage peaked at 5990 MiB; its headroom was as '
                                                             'low as 10 MiB (5990/6000 MiB at 14:36:30)')
        # An encoder that ran past its input is not explained by the game's freeze.
        slow = [x.replace('done_at_225ms', 'done_at_100ms') for x in E33B_HOST_STALLS]
        checks = stalls(slow, gaps)['Encoder stalls']
        self.assertEqual((checks.status, checks.times),
                         ('WARN', ['14:35:58 upstream GPU + encoder-side 229 ms']))


def timing(t, layer, window_ms=10000, presents=1000):
    """A 'Sunshine Game 3D timing' line whose ui_layer group holds the given fields."""
    return line(t, f'[Sunshine 3D] Sunshine Game 3D timing: presents={presents} cpu_ms={{mean=0.100 max=1.000}} '
                'cpu_worst_ms={setup=0.100 depth=0.000 ui=0.000 render=0.000 export=0.000} gpu_frames=0 '
                'gpu_ms mean/max={total=0.000/0.000 inputs=0.000/0.000} gpu_profile=disabled '
                f'dropped_fence_pending=0 dropped_unresolved=0 incomplete=0 ui_layer={{{layer}}} '
                f'window_ms={window_ms}')


# The 11-03 shared contract's layer group: copies, skips and offers as before, then the clear-boundary copies refused
# by reason and the copies recorded with enhanced barriers.
REFUSED_LAYER = ('copies=0 skipped=0 offers=0 presents_since_copy={mean=0.00 max=0} skip_gap_ms=0.0 targets_dropped=0 '
                 'refused=600 refused_by={simultaneous=598 enhanced=2 not_render_target=0 no_state=0 other=0} '
                 'copies_enhanced=0')
# The refusal line as the add-on logs it (game3d_ui_layer.cpp refused()): the reason's key, then what it means and
# what the player loses.
REFUSED_LOSS = ('simultaneous access, cleared from another state than RENDER_TARGET: the target cannot be the '
                'offscreen UI layer, so UI protection gets no mask from it and, without another UI source, the HUD '
                'and menus take the scene\'s depth')
REFUSED_LINE = ('[Sunshine 3D] Sunshine UI layer: clear-boundary copy refused (simultaneous); ' + REFUSED_LOSS
                + ' (logged once per reason; the timing line counts refused_by)')
# Witcher 3 FG off (11-02): only current alpha offered, covering the whole frame, unaccepted, refused as ambiguous.
WHOLE_CURRENT = dict(alpha=(0, 0, 0, 1000), candidates=0x8, accepted=0x0, reason='ambiguous', refused='current')


class LayerRefusal(unittest.TestCase):
    """UI layer refused, and the UI protection gaps it causes (W3 FG off since 10-24 f45f1bb9: the layer's
    clear-boundary copy refused, current alpha at 100% the only candidate left)."""

    def gap(self, extra):
        whole = ui('10:00:06', 0, 0, **WHOLE_CURRENT)
        protected = ui('10:00:12', 1, 5, (5, 0, 0, 0), 0x1, 0x1, fg=1)
        return run(BASE + extra + [whole, protected])

    def test_counted_refusals_name_their_reasons_and_the_gap_cause(self):
        checks = self.gap([line('10:00:05', REFUSED_LINE), timing('10:00:10', REFUSED_LAYER)])
        refused = checks['UI layer refused']
        self.assertEqual(refused.status, 'WARN')
        self.assertEqual(refused.detail,
                         '600 clear-boundary copies refused in 1 timing window: simultaneous access 598, '
                         'enhanced-barrier layout 2; the UI layer recorded no copy all session, so it protected no UI: '
                         'a game that draws its UI only into an offscreen layer had no UI source')
        self.assertEqual(refused.times, [f'10:00:05 simultaneous access: {REFUSED_LOSS}'])
        gaps = checks['UI protection gaps']
        self.assertEqual(gaps.status, 'WARN')
        # The gap names the refused layer, never the whole-frame current alpha that was left.
        self.assertEqual(gaps.times, ['10:00:06-10:00:12 (6 s) FG off: no usable UI source: UI layer refused at its '
                                      'clear boundary (simultaneous access, enhanced-barrier layout)'])
        self.assertNotIn('Log warnings', checks)
        # The refusal line as a WARN belongs to this check too.
        warned = self.gap([line('10:00:05', REFUSED_LINE, 'WARN'), timing('10:00:10', REFUSED_LAYER)])
        self.assertNotIn('Log warnings', warned)

    def test_the_line_before_the_contract_explains_old_logs(self):
        once = line('10:00:05', '[Sunshine 3D] Sunshine UI layer: a cleared target is in an enhanced-barrier layout or '
                                'allows simultaneous access; its clear-boundary copy is refused (logged once)')
        old = timing('10:00:10', 'copies=0 skipped=0 offers=0 presents_since_copy={mean=0.00 max=0} skip_gap_ms=0.0 '
                                 'targets_dropped=0')
        checks = self.gap([once, old])
        self.assertEqual(checks['UI layer refused'].status, 'WARN')
        self.assertTrue(checks['UI layer refused'].detail.startswith(
            'clear-boundary copies refused for enhanced-barrier layout or simultaneous access (logged once and not '
            'counted: an add-on before the 11-03 contract); the UI layer recorded no copy all session'))
        self.assertEqual(checks['UI layer refused'].times, ['10:00:05 enhanced-barrier layout or simultaneous access '
                                                            '(one line for both reasons, logged once)'])
        self.assertTrue(checks['UI protection gaps'].times[0].endswith(
            'FG off: no usable UI source: UI layer refused at its clear boundary (enhanced-barrier layout or '
            'simultaneous access)'))

    def test_without_a_refusal_the_gap_names_no_usable_source(self):
        checks = self.gap([])
        self.assertNotIn('UI layer refused', checks)
        self.assertEqual(checks['UI protection gaps'].times, [
            '10:00:06-10:00:12 (6 s) FG off: no usable UI source: no UI channel or UI layer was offered, and current '
            'alpha covers 100% (whole frame, no UI shape)'])
        # Nothing offered at all, with a refused layer: the refusal is the cause.
        bare = ui('10:00:06', 0, 0, (0, 0, 0, 0), 0x0, 0x0, reason='no_candidate')
        checks = run(BASE + [line('10:00:05', REFUSED_LINE), bare, ui('10:00:12', 1, 5, (5, 0, 0, 0), 0x1, 0x1)])
        self.assertTrue(checks['UI protection gaps'].times[0].endswith(
            'FG off: no usable UI source: UI layer refused at its clear boundary (simultaneous access)'))
        # A selective or accepted presented alpha, or another candidate beside it, is no whole-frame-only sample.
        for sample in (ui('10:00:06', 0, 0, (0, 0, 0, 500), 0x8, 0x0, reason='unaccepted'),
                       ui('10:00:06', 0, 0, (0, 0, 0, 1000), 0x48, 0x0, layer=(30, 0), reason='unaccepted')):
            times = run(BASE + [line('10:00:05', REFUSED_LINE), sample,
                                ui('10:00:12', 1, 5, (5, 0, 0, 0), 0x1, 0x1)])['UI protection gaps'].times
            self.assertNotIn('no usable UI source', times[0])
        # A selective current alpha left alone by the refused layer names the refusal after its own reason; with the
        # layer offered, the refusal is another target's.
        selective = run(BASE + [line('10:00:05', REFUSED_LINE), ui('10:00:06', 0, 0, (0, 0, 0, 600), 0x8, 0x0,
                                                                   reason='ambiguous', refused='current'),
                                ui('10:00:12', 1, 5, (5, 0, 0, 0), 0x1, 0x1)])['UI protection gaps'].times
        self.assertTrue(selective[0].endswith('; UI layer refused at its clear boundary (simultaneous access)'),
                        selective)
        self.assertNotIn('UI layer refused', times[0])

    def test_refusals_beside_layer_copies_are_no_gap_cause(self):
        # Probe 2 of the lane P review: a timing window that recorded 12 layer copies and refused 7 clears of another
        # target. A gap inside it was not the refusal's doing; the window without copies that refused is.
        beside = ('copies=12 skipped=0 offers=9 presents_since_copy={mean=1.50 max=4} skip_gap_ms=0.0 '
                  'targets_dropped=0 refused=7 refused_by={no_state=7} copies_enhanced=0')
        alone = REFUSED_LAYER.replace('refused=600 refused_by={simultaneous=598 enhanced=2',
                                      'refused=40 refused_by={simultaneous=40 enhanced=0')
        bare = dict(alpha=(0, 0, 0, 0), candidates=0x0, accepted=0x0, reason='no_candidate')
        session = report.parse(BASE + [line('10:00:06', REFUSED_LINE), ui('10:00:12', 0, 0, **bare),
                                       ui('10:00:18', 1, 5, (5, 0, 0, 0), 0x1, 0x1), timing('10:00:20', beside),
                                       ui('10:00:22', 0, 0, **bare), ui('10:00:28', 1, 5, (5, 0, 0, 0), 0x1, 0x1),
                                       timing('10:00:30', alone)])
        checks = {c.name: c for c in report.evaluate(session)}
        self.assertEqual(checks['UI protection gaps'].times, [
            '10:00:12-10:00:18 (6 s) FG off: no UI source offered',
            '10:00:22-10:00:28 (6 s) FG off: no usable UI source: UI layer refused at its clear boundary (simultaneous '
            'access, no proven state)'])
        # The layer copied in the session, so the session as a whole names no missing layer (UI no mask).
        self.assertEqual(report.layer_refusal_cause(session), '')

    def test_layer_group_fields_in_any_order(self):
        layer = ('copies=12 copies_enhanced=5 skipped=3 offers=9 presents_since_copy={mean=1.50 max=4} refused=0 '
                 'refused_by={simultaneous=0} skip_gap_ms=6.0 targets_dropped=2')
        session = report.parse(BASE + [timing('10:00:10', layer, window_ms=8000)])
        self.assertEqual(session.layer_windows, [(36010.0, 8.0, 1000, 12, 3, 9, 1.5, 4, 6.0)])
        self.assertEqual(session.layer_targets_dropped, [(36010.0, 2)])
        self.assertEqual((session.layer_copies_enhanced, session.layer_refusals), (5, []))
        checks = {c.name: c for c in report.evaluate(session)}
        self.assertNotIn('UI layer refused', checks)
        # A group without the copy counts is no layer window.
        self.assertEqual(report.parse(BASE + [timing('10:00:10', 'refused=4')]).layer_windows, [])
        # Refusals beside copies of the layer: the layer still protected.
        counted = layer.replace('refused=0 refused_by={simultaneous=0}', 'refused=7 refused_by={no_state=6}')
        beside = report.parse(BASE + [timing('10:00:10', counted)])
        self.assertEqual(beside.layer_refusals, [(36010.0, 7, {'no_state': 6}, 12)])
        checks = {c.name: c for c in report.evaluate(beside)}
        self.assertEqual(checks['UI layer refused'].detail,
                         '7 clear-boundary copies refused in 1 timing window: no proven state 6, another reason 1; the '
                         'UI layer still recorded 12 copies (of another target or other clears)')
        self.assertEqual(checks['UI layer enhanced copies'].status, 'INFO')

    def test_promoted_layer_copies_are_counted(self):
        # Option 2 (11-03): a simultaneous-access layer its clearing list names no state for is copied from its
        # implicit promotion; the timing line counts those copies (copies_promoted=), anywhere in the group.
        layer = ('copies=12 skipped=0 offers=9 presents_since_copy={mean=1.50 max=4} skip_gap_ms=0.0 '
                 'targets_dropped=0 refused=0 refused_by={simultaneous=0 no_state=0 unobserved=0} copies_enhanced=0 '
                 'copies_promoted=12')
        session = report.parse(BASE + [timing('10:00:10', layer), timing('10:00:20', layer.replace('=12', '=8'))])
        self.assertEqual((session.layer_copies_promoted, session.layer_copies_enhanced), (20, 0))
        checks = {c.name: c for c in report.evaluate(session)}
        self.assertEqual((checks['UI layer promoted copies'].status, checks['UI layer promoted copies'].detail),
                         ('INFO', '20 of 20 layer copies were of a simultaneous-access target its clearing list '
                          'named no state for, copied from RENDER_TARGET, where its barrier-free clear promotes it '
                          '(option 2, owner ruling 11-03; The Witcher 3 with FG off)'))
        self.assertNotIn('UI layer refused', checks)
        # Option 2's deferred first clears (unproven, one per target until its first recording closed) are named
        # there and warn of nothing while the layer records copies; with no copy all session they are the refusal.
        deferring = layer.replace('refused=0 refused_by={simultaneous=0',
                                  'refused=1 refused_by={unproven=1 simultaneous=0')
        session = report.parse(BASE + [timing('10:00:10', deferring)])
        checks = {c.name: c for c in report.evaluate(session)}
        self.assertTrue(checks['UI layer promoted copies'].detail.endswith(
            '; 1 first clear deferred until a whole observed recording showed no enhanced barrier on the target '
            '(unproven)'))
        self.assertNotIn('UI layer refused', checks)
        stuck = deferring.replace('copies=12', 'copies=0').replace('copies_promoted=12', 'copies_promoted=0')
        checks = {c.name: c for c in report.evaluate(report.parse(BASE + [timing('10:00:10', stuck)]))}
        self.assertEqual(checks['UI layer refused'].status, 'WARN')
        self.assertIn('first clear deferred 1', checks['UI layer refused'].detail)
        # Before option 2 the group has no such field: no row.
        older = report.parse(BASE + [timing('10:00:10', layer.replace(' copies_promoted=12', ''))])
        self.assertEqual(older.layer_copies_promoted, 0)
        self.assertNotIn('UI layer promoted copies', {c.name for c in report.evaluate(older)})

    def test_barrier_coverage_lines(self):
        # The native observer's coverage diagnostic (11-03): each uncovered method-table class once, then the
        # count of hooks written into lists' own tables, at most every 10 s while it changes.
        own = ('[Sunshine 3D] Sunshine 3D barrier coverage: a list no barrier hook covered: '
               'table=000001F2A3B4C5C8(object-owned, object+1480) '
               'ResourceBarrier=00007FFA12345678(D3D12Core.dll+0x1a2b30) '
               'Barrier=00007FFA12345700(D3D12Core.dll+0x1a2bb0); its executions count as uncovered; logged once per '
               'method table (object-owned tables once)')
        moved = ('[Sunshine 3D] Sunshine 3D barrier coverage: a list no barrier hook covered: '
                 'table=00007FFA10306B00(D3D12Core.dll+0x306b00) '
                 'ResourceBarrier=00007FFA12345678(D3D12Core.dll+0x1a2b30) '
                 'Barrier=none; its executions count as uncovered; logged once per method table (object-owned '
                 'tables once)')

        def written(t, n):
            return line(t, f'[Sunshine 3D] Sunshine 3D barrier coverage: written={n} (hooks written into lists\' own '
                        'method tables at their execution: about one per list where the runtime keeps that table '
                        'across Reset, one per execution where it rebuilds it)')

        session = report.parse(BASE + [line('10:00:05', own), line('10:00:06', moved), written('10:00:07', 40),
                                       written('10:00:17', 46)])
        self.assertEqual([row[1:] for row in session.coverage_uncovered],
                         [('000001F2A3B4C5C8(object-owned, object+1480)', '00007FFA12345678(D3D12Core.dll+0x1a2b30)',
                           '00007FFA12345700(D3D12Core.dll+0x1a2bb0)'),
                          ('00007FFA10306B00(D3D12Core.dll+0x306b00)', '00007FFA12345678(D3D12Core.dll+0x1a2b30)',
                           'none')])
        self.assertEqual(session.coverage_written, [(36007.0, 40), (36017.0, 46)])
        check = {c.name: c for c in report.evaluate(session)}['Barrier coverage']
        self.assertEqual((check.status, check.detail), (
            'INFO', "lists no barrier hook covered (their executions count as uncovered): a list's own table "
            '(object+1480), ResourceBarrier in D3D12Core.dll, Barrier in D3D12Core.dll; module table '
            "D3D12Core.dll+0x306b00, ResourceBarrier in D3D12Core.dll, no Barrier; 46 hooks written into lists' own "
            'method tables at their execution; the count settled after 2 lines: those tables keep the hooks, so '
            'their lists are observed from their second execution on'))
        self.assertEqual(check.times[2:], ['10:00:07 written=40', '10:00:17 written=46'])
        # A count that keeps growing: the runtime rebuilds those tables, the written hooks do not last.
        growing = [written(f'10:0{m}:00', 100 + 300 * m) for m in range(1, 7)]
        check = {c.name: c for c in report.evaluate(report.parse(BASE + [line('10:00:05', own)] + growing))}
        self.assertEqual(check['Barrier coverage'].status, 'WARN')
        self.assertTrue(check['Barrier coverage'].detail.endswith(
            'the count grew in 6 of its 10 s lines (400 to 1900): the runtime rebuilds those tables, so the written '
            'hooks do not last and their lists stay unobserved'), check['Barrier coverage'].detail)
        # Without coverage lines (an add-on before 11-03, or every list covered): no row.
        self.assertNotIn('Barrier coverage', run(BASE))

    def test_refusal_line_reasons(self):
        # The key before the add-on's '; <description>' or a ': <description>' inside the brackets, a ')' in the
        # description included.
        inside = REFUSED_LINE.replace('(simultaneous); simultaneous access, cleared from another state than '
                                      'RENDER_TARGET:', '(simultaneous: simultaneous access, cleared from another '
                                      'state than RENDER_TARGET);')
        for text in (REFUSED_LINE, inside):
            self.assertEqual(report.LAYER_REFUSED.search(text).group(1), 'simultaneous', text)
        self.assertEqual(report.layer_refusal_key('simultaneous'), 'simultaneous')
        self.assertEqual(report.layer_refusal_key('simultaneous access'), 'simultaneous')
        self.assertEqual(report.layer_refusal_key('Not render-target'), 'not_render_target')
        self.assertEqual(report.layer_refusal_name('queue_layout'), 'queue layout')


class Comparison(unittest.TestCase):
    """--compare: each metric against the same game's last good session, a regression past its threshold a WARN."""

    BASE_METRICS = {'ui_layer_share_fg_off': 0.84, 'ui_fg_off_samples': 30, 'ui_gap_s': 0.0, 'ui_gap_s_per_min': 0.0,
                    'streamed_min': 3.0, 'ui_no_mask_share': 0.001, 'depth_losses': 4, 'depth_losses_per_min': 1.3,
                    'fg_switches': 8, 'fg_switches_depth_lost': 2, 'fg_switch_loss_share': 0.25,
                    'placement_flat_share': 0.02, 'present_hitches': 0, 'present_hitches_per_min': 0.0,
                    'session_min': 3.0}

    def statuses(self, **changed):
        new = dict(self.BASE_METRICS, **changed)
        return {c.name.split(': ', 1)[1]: c for c in report.compare_checks(new, self.BASE_METRICS)}

    def test_thresholds(self):
        self.assertTrue(all(c.status == 'PASS' for c in self.statuses().values()))
        layer = 'UI layer share of FG-off Auto samples'
        self.assertEqual(self.statuses(ui_layer_share_fg_off=0.60)[layer].status, 'PASS')
        dropped = self.statuses(ui_layer_share_fg_off=0.0)[layer]
        self.assertEqual((dropped.status, dropped.detail),
                         ('WARN', '84% -> 0%; down 84 points, a regression (its threshold: down 25 points)'))
        # A rise of the layer share is no regression.
        self.assertEqual(self.statuses(ui_layer_share_fg_off=1.0)[layer].status, 'PASS')
        # A share over too few of what it counts is not compared: one FG switch of four is already 25 points.
        few = self.statuses(ui_layer_share_fg_off=0.0, ui_fg_off_samples=19)[layer]
        self.assertEqual((few.status, few.detail),
                         ('INFO', 'not compared (fewer than 20 FG-off Auto samples in this session)'))
        few = self.statuses(fg_switches=4, fg_switches_depth_lost=3, fg_switch_loss_share=0.75)
        self.assertEqual(few['FG switches with depth lost'].detail,
                         'not compared (fewer than 5 FG switches in this session)')
        gaps = self.statuses(ui_gap_s=6.0, ui_gap_s_per_min=2.0)['UI protection gaps (s per streamed minute)']
        self.assertEqual((gaps.status, gaps.detail), ('WARN', '0.0 -> 2.0 (0 s in 3.0 min -> 6 s in 3.0 min); up 2.0, '
                                                              'a regression (its threshold: up 2.0)'))
        self.assertEqual(self.statuses(ui_no_mask_share=0.09)['UI no-mask share of Auto frames'].status, 'PASS')
        self.assertEqual(self.statuses(ui_no_mask_share=0.11)['UI no-mask share of Auto frames'].status, 'WARN')
        self.assertEqual(self.statuses(depth_losses_per_min=2.3)['Depth-loss episodes per streamed minute'].status,
                         'WARN')
        self.assertEqual(self.statuses(fg_switch_loss_share=0.5)['FG switches with depth lost'].status, 'WARN')
        self.assertEqual(self.statuses(placement_flat_share=0.039)['Placement-flat share of publications'].status,
                         'PASS')
        self.assertEqual(self.statuses(placement_flat_share=0.04)['Placement-flat share of publications'].status,
                         'WARN')
        self.assertEqual(self.statuses(present_hitches_per_min=0.5)['Present hitches per session minute'].status,
                         'WARN')

    def test_missing_metrics_are_not_compared(self):
        old = dict(self.BASE_METRICS)
        del old['fg_switch_loss_share']
        rows = {c.name: c for c in report.compare_checks(self.BASE_METRICS, old)}
        self.assertEqual((rows['Compared: FG switches with depth lost'].status,
                          rows['Compared: FG switches with depth lost'].detail),
                         ('INFO', 'not compared (the earlier session has none)'))

    def test_saved_sessions(self):
        def session_of(n):
            # Distinct sessions differ in their log's text (session_id); the same text is the same session.
            return BASE + [line('10:00:01', f'[Sunshine 3D] session {n}'),
                           ui('10:00:12', 1, 5, (5, 0, 0, 0), 0x1, 0x1), line('10:00:20', 'Finished exiting.')]
        session = session_of(1)
        with TemporaryDirectory() as directory:
            root = Path(directory)
            log = root / 'ReShade.log'
            saved = root / 'reports'

            def report_of(lines, day, *options):
                log.write_text('\n'.join(lines) + '\n', encoding='utf-8')
                written = datetime(2026, 11, day, 10, 0, 21).timestamp()
                os.utime(log, (written, written))
                with contextlib.redirect_stdout(io.StringIO()) as text:
                    code = report.main([str(log), '--save-dir', str(saved), *options])
                return code, text.getvalue()
            code, text = report_of(session, 1, '--compare')
            self.assertEqual(code, 0)
            self.assertIn('[INFO] Compared: no saved session of game.exe in ', text)
            folder = saved / 'game.exe'
            self.assertEqual(sorted(p.name for p in folder.iterdir()), ['20261101-100000.json', '20261101-100000.txt'])
            self.assertEqual((folder / '20261101-100000.txt').read_text(encoding='utf-8'), text)
            summary = json.loads((folder / '20261101-100000.json').read_text(encoding='utf-8'))
            self.assertEqual((summary['exe'], summary['start'], summary['fails']),
                             ('game.exe', '2026-11-01T10:00:00', 0))
            # A later session compares with it; a session with a FAIL is never the baseline.
            failed = [x for x in session_of(2) if 'renderer ready' not in x]
            self.assertEqual(report_of(failed, 2)[0], 1)
            code, text = report_of(session_of(3), 3, '--compare')
            self.assertIn('Compared with the 2026-11-01 10:00 session of game.exe (Overall PASS): ', text)
            self.assertIn('[PASS] Compared: UI protection gaps (s per streamed minute): 0.0 -> 0.0', text)
            # A given summary is compared with as it is.
            code, text = report_of(session_of(3), 3, '--compare', str(folder / '20261102-100000.txt'))
            self.assertIn('Compared with the 2026-11-02 10:00 session of game.exe (Overall FAIL): ', text)
            # The same log again, a copy with a fresh write time included, replaces its saved report: it is never a
            # newer session, so never its own baseline.
            code, text = report_of(session_of(3), 5, '--compare')
            self.assertIn('Compared with the 2026-11-01 10:00 session of game.exe (Overall PASS): ', text)
            self.assertEqual(sorted(p.name for p in folder.glob('*.json')),
                             ['20261101-100000.json', '20261102-100000.json', '20261103-100000.json'])
            # A session whose comparison flagged a regression is never the default baseline (lane P review, the
            # ratchet): the next session is compared with the last one that flagged none.
            gap = [x for x in session_of(4) if 'detected' not in x or '10:00:12' not in x]
            gap[-1:-1] = [ui('10:00:12', 0, 0, (0, 0, 0, 0), 0x0, 0x0, reason='no_candidate'),
                          ui('10:00:19', 1, 5, (5, 0, 0, 0), 0x1, 0x1)]
            code, text = report_of(gap, 6)
            regressed = json.loads((folder / '20261106-100000.json').read_text(encoding='utf-8'))
            self.assertIn('UI protection gaps (s per streamed minute)', regressed['regressions'])
            self.assertNotIn('Compared', text)  # Saved without --compare: recorded, not printed.
            code, text = report_of(session_of(5), 7, '--compare')
            self.assertIn('Compared with the 2026-11-03 10:00 session of game.exe (Overall PASS): ', text)
            # The --save-dir root finds the executable's folder.
            code, text = report_of(session_of(5), 7, '--compare', str(saved))
            self.assertIn('Compared with the 2026-11-03 10:00 session of game.exe (Overall PASS): ', text)
            # A report that cannot be saved says so and keeps its own exit code.
            log.write_text('\n'.join(failed) + '\n', encoding='utf-8')
            blocked = root / 'blocked'
            blocked.write_text('', encoding='utf-8')
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as errors:
                self.assertEqual(report.main([str(log), '--save-dir', str(blocked)]), 1)
            self.assertIn('cannot save the report', errors.getvalue())
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            report.main(['ReShade.log', '--compare'])

    def test_a_game_folder_reads_the_newest_log_but_not_a_process_that_exited_without_a_device(self):
        search = line('10:00:01', "Searching for add-ons (*.addon, *.addon64) in 'D:\\G' ...")
        exited = line('10:00:20', 'Finished exiting.')
        launcher, session = [BASE[0], exited], [BASE[0], search, *BASE[1:], exited]
        cases = (
            # A game that starts itself again: its first process still held ReShade.log when the session began.
            ((('ReShade.log', launcher), ('ReShade.log1', session)), 'ReShade.log1', 0, ''),
            # The numbered log is an earlier session's.
            ((('ReShade.log1', session), ('ReShade.log', session)), 'ReShade.log', 0, ''),
            # The newest start created a device and lost the add-on, or ended before it had one: it is judged, not an
            # earlier session.
            ((('ReShade.log1', session), ('ReShade.log', [BASE[0], search, exited])), 'ReShade.log', 1, ''),
            ((('ReShade.log1', session), ('ReShade.log', [BASE[0]])), 'ReShade.log', 1, ''),
            # A launcher wrote last; ReShade writes no .log11.
            ((('ReShade.log', session), ('ReShade.log10', launcher), ('ReShade.log11', session)), 'ReShade.log', 0,
             ' (the newer {}ReShade.log10 exited without creating a graphics device)'),
            ((('ReShade.log', launcher), ('ReShade.log1', launcher)), 'ReShade.log1', 1, ''))
        for logs, read, exit_code, passed_over in cases:
            with self.subTest(read=read, logs=[name for name, _ in logs]), TemporaryDirectory() as directory:
                folder = Path(directory) / 'Binaries'
                folder.mkdir()
                for hour, (name, lines) in enumerate(logs, 10):  # Oldest first.
                    (folder / name).write_text('\n'.join(lines) + '\n', encoding='utf-8')
                    written = datetime(2026, 11, 1, hour).timestamp()
                    os.utime(folder / name, (written, written))
                with contextlib.redirect_stdout(io.StringIO()) as text:
                    self.assertEqual(report.main([directory]), exit_code)
                self.assertIn(f'\nLog: {folder / read}{passed_over.format(str(folder) + os.sep)}\n', text.getvalue())


def source(name):
    """An add-on source file beside this test."""
    return (Path(__file__).resolve().parent / name).read_text(encoding='utf-8')


# The exporter's other sources beside exporter.cpp and exporter_internal.h: its base header and its parts
# (tools/reshade/exporter/). Each exporter move that creates a file adds it here.
EXPORTER_PARTS = ('exporter_base.h', 'exporter/export_ring.h', 'exporter/present_diagnostics.cpp', 'exporter/ui_status.cpp', 'exporter/scene_placement.h', 'exporter/scene_placement.cpp', 'exporter/export_source.cpp')


def exporter_sources():
    """exporter.cpp, exporter_internal.h and the other exporter sources, as one text."""
    return ''.join(source(name) for name in ('exporter.cpp', 'exporter_internal.h') + EXPORTER_PARTS)


def enum_names(text, enum):
    """The enumerators of `enum class <enum> { ... }`, in order (an explicit `= value` left out)."""
    body = re.search(rf'enum class {enum} \{{([^}}]*)\}}', text).group(1)
    return tuple(name.split('=')[0].strip() for name in body.split(',') if name.strip())


class SchemaMirrors(unittest.TestCase):
    """The report's copies of the add-on's names, checked against the C++ that owns them: a name added, renamed or
    removed there fails here until it is classified (in the report, or for a failure in the lists below)."""

    # The report fails every capture status outside CAPTURE_OK, a new name included. This list names today's failures
    # so that a status added in the C++ fails this test until someone decides its class.
    CAPTURE_FAIL = frozenset((
        'malformed', 'unsupported_state', 'missing_state', 'conflicting_state', 'incomplete_state',
        'unsupported_lifetime', 'unsupported_resource', 'unsupported_queue', 'exhausted', 'failed'))

    def test_export_pause_line(self):
        # The pause line names its class after its reason (export_pause_class), which the report reads instead of a
        # copy of the routine reasons: the line's format, filled in, is the line the report reads.
        text = exporter_sources()
        line_format = re.search(r'"(Sunshine SBS: export inactive [^"]*)"', text).group(1)
        found = report.INACTIVE.search(line_format.replace('%s', 'ring_replaced', 1).replace('%s', 'routine', 1))
        self.assertEqual(found.groups(), ('ring_replaced', 'routine'))

    def test_step_names(self):
        # A step the report names logs its own hitch line in the add-on.
        logged = {step for path in Path(__file__).resolve().parent.rglob('*')
                  if path.suffix in ('.cpp', '.h', '.inl') and not path.name.startswith('test_')
                  for step in re.findall(r'slow_step \w+\("([^"]+)"', path.read_text(encoding='utf-8'))}
        self.assertLessEqual(report.DEPTH_FLIP_STEPS | report.SETTLE_HITCH_STEPS, logged)

    def test_dump_steps(self):
        # Each step that only a Dump 3D runs exists.
        steps = re.findall(r'slow_step \w+\("(Dump 3D [^"]*)"\)', exporter_sources() + source('game3d_debug_dump.cpp'))
        self.assertEqual(set(steps), report.DUMP_HITCH_STEPS)

    def test_ring_work_lines(self):
        # The lines that say where an export ring and its overlay compositor were built, filled in, are the ones the
        # report reads.
        for start in ('generation %llu, ', 'stereo overlay built '):
            line_format = re.search(rf'"(Sunshine SBS: {re.escape(start)}[^"]*)"', exporter_sources()).group(1)
            for where in ('on', 'off'):
                text = re.sub(r'%(?:\.\d+)?(?:llu|u|f)', '1', line_format).replace('built %s', f'built {where}')
                self.assertEqual(report.RING_WORK.search(text).group(1), where)

    def test_capture_statuses(self):
        names = enum_names(source('streamline_depth_capture.h'), 'status')
        self.assertEqual(sorted(report.CAPTURE_OK | self.CAPTURE_FAIL), sorted(names))
        self.assertFalse(report.CAPTURE_OK & self.CAPTURE_FAIL)
        self.assertEqual(len(set(names)), len(names))

    def test_observation_loss_causes(self):
        text = source('observation_loss_journal.h')
        names = enum_names(text, 'reason')
        classified = report.LOSS_CAPACITY + report.LOSS_ROUTINE + report.LOSS_FAULT
        # Every cause the add-on raises is classified, once.
        self.assertEqual(sorted(classified), sorted(names))
        self.assertEqual(len(set(classified)), len(classified))
        self.assertEqual(sorted(re.findall(r'SUNSHINE_LOSS_NAME\((\w+)\);', text)), sorted(names))

    def test_ui_layer_lines(self):
        # The exporter's timing line, filled in, is a layer window the report reads, and every refusal reason the
        # add-on counts there (refused_by, since the 11-03 contract) is one the report names. The layer's refusal
        # line, the once-only line of 10-24 or the once-per-reason line since 11-03, is the one the report reads.
        def joined(text):
            return re.sub(r'"\s*"', '', text)  # Adjacent C string literals as one.

        def filled(text, string='simultaneous', description=None):
            text = re.sub(r'%(?:\.\d+)?(?:llu|lu|zu|u|d|f)', '1', text)
            if description is not None:
                text = text.replace('%s', string, 1)
                string = description
            return text.replace('%s', string)
        timing_format = re.search(r'"(Sunshine Game 3D timing: [^"]*)"', joined(exporter_sources())).group(1)
        layer = report.layer_group(filled(timing_format))
        self.assertIsNotNone(layer, timing_format)
        self.assertLessEqual(set(layer[1].get('refused_by', {})), set(report.LAYER_REFUSAL_NAMES))
        text = joined(source('game3d_ui_layer.cpp'))
        refusal = re.search(r'"(Sunshine UI layer: clear-boundary copy refused [^"]*)"', text)
        if refusal:
            meaning = 'simultaneous access, no state: proven, or not (a ruling)'
            found = report.LAYER_REFUSED.search(filled(refusal.group(1), 'no_state', meaning))
            self.assertEqual(found.group(1), 'no_state')
            self.assertTrue(found.group(2).startswith(meaning))
            # Every reason the add-on names (depth_capture::name) is one the report names.
            names = re.search(r'inline constexpr const char \*name\(clear_copy_refusal value\) \{(.*?)\n  \}',
                              source('streamline_depth_capture.h'), re.S).group(1)
            self.assertLessEqual(set(re.findall(r'return "(\w+)";', names)) - {'none'}, set(report.LAYER_REFUSAL_NAMES))
        else:
            self.assertIn(report.LAYER_REFUSED_ONCE, text)

    def test_ui_counter_line(self):
        # format_ui_counters (game3d_ui_counters.h) field by field: the fixture of today's counter line, and the
        # report's reasons, hold kinds and decided sources.
        text = source('game3d_ui_counters.h')
        body = text[text.index('inline std::string format_ui_counters'):]
        body = body[:body.index('return text;')]
        no_mask = tuple(re.findall(r'"(\w+)"', re.search(r'names\{([^}]*)\}', text).group(1)))
        decided = tuple(re.search(r'decided_sources\{([^}]*)\}', text).group(1).replace(' ', '').split(','))
        groups = []
        for found in re.finditer(r'group\("(\w+)", \[&\] \{(.*?)\}\);|field\("(\w+)", ', body, re.S):
            key, inner, plain = found.groups()
            if plain:
                groups.append((plain, None))
            else:
                groups.append((key, {'decided': decided, 'none': no_mask}.get(
                    key, tuple(re.findall(r'field\("(\w+)", ', inner)))))
        self.assertEqual(tuple(groups), COUNTER_GROUPS)
        self.assertEqual(dict(groups)['inactive'], report.INACTIVE_REASONS)
        self.assertEqual(dict(groups)['held'], report.HOLD_KINDS)
        self.assertEqual(no_mask, report.NO_MASK_REASONS)
        self.assertEqual({int(v) for v in decided}, set(report.SOURCE_NAMES))


if __name__ == '__main__':
    unittest.main()
