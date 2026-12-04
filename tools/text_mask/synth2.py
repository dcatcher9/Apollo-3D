"""The redesign's pictures (REDESIGN.md section 4): full_synth's backgrounds, look-alikes and text drawers, every
piece of text recorded as an element and labelled by elements.py's table. No overlay-vs-scene rule: scene text,
tilted text and the characters beside a brand mark are text like any other; drawings and graphics are not.

item(i) -> dict:
  rgb        uint8 HxWx3, the picture
  stroke     uint8 HxW, the opacity of the 'yes' elements' strokes (the stroke target)
  ignore     uint8 HxW, 1 where the labels do not ask (the 'ignore' elements and their edges)
  element    int16 HxW, the 'yes' element a stroke pixel belongs to (0 none), for the per-element loss
  in_unit    uint8 136x240 and links uint8 4x136x240 (elements.cell_targets; 255 = not asked)
  area       int32 544x960, the units' areas at the network's size (0 none)
  stats      the elements: [(verdict, height, contrast, unit, is_mark, direction)]
  stroke_net, ignore_net, element_net, icon_net
             stroke, ignore and the 'yes' elements' ink at the network's size (evaluate2.py); icon_net marks the
             ignored pixels that are letterless icons (reported apart from ignored text)
The picture shape, background domain and text recipe come by full_synth's fixed shares (MASK_QUOTA required); a
picture of the recipe 'none' draws no text. TEXT_MASK_PLATE_DROP (required) lists the background pictures left out
for real text of their own ("drop"), and the flat pictures the screen flagged that a text-free picture does not use
("not_text_free": composed of clip art, they stay backgrounds of pictures with text).
"""
import json
import math
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import numpy as np  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

import elements as E  # noqa: E402
import full_synth as F  # noqa: E402
import paths  # noqa: E402
import synth  # noqa: E402
from model import GH, GW  # noqa: E402
from synth import caption, distract, logo, visible  # noqa: E402

# A mark (an icon, a brand mark) is a stroke of the text next to it when it lies within NEAR glyph heights of it.
NEAR = 1.5
# Drawings keep at least this many network pixels between their inks; a drawing too near is drawn anew up to
# TRIES times in all (draw()).
AWAY, TRIES = 8, 3


class Pictures2(F.Pictures):
    """full_synth.Pictures with element labels. Background pictures with real text of their own (they would be
    trained as 'no') are left out: TEXT_MASK_PLATE_DROP names the screen's result, {"drop": [paths], ...}
    (research/p0/screen_plates.py: the text detector's strongest region scores at least 0.92)."""

    def __init__(self, batch, seed=1):
        super().__init__(batch, seed)
        screen = json.loads(paths.outside('TEXT_MASK_PLATE_DROP', 'the screen of the background pictures for real '
                                          'text').read_text(encoding='utf-8'))
        self.dropped = {_key(p) for p in screen['drop']}
        self.not_free = {_key(p) for p in screen.get('not_text_free', [])}
        self.plates = [p for p in self.plates if _key(p) not in self.dropped]
        self.text_free = False  # set per picture: a text-free picture skips not_text_free

    def _background(self, rng, W, H, domain):
        if not hasattr(self, 'pools_all'):  # as full_synth's, then the screened pictures left out
            self.pools_all = {k: [Path(p) for p in v if _key(p) not in self.dropped]
                              for k, v in json.loads(Path(F.QUOTA).read_text(encoding='utf-8')).items()}
            self.pools_free = {k: [p for p in v if _key(p) not in self.not_free] for k, v in self.pools_all.items()}
            d = Path(os.environ['MASK_CLIPART_DIR'])
            self.clips = [d / n for n in json.loads((d / 'keep.json').read_text(encoding='utf-8'))]
        self.pools = self.pools_free if self.text_free else self.pools_all
        return super()._background(rng, W, H, domain)

    def _paste_bank(self, rng, kind, plate, alpha, W, H, extra=None):
        """As full_synth's, without the authored-opacity floor: how clear an overlay is, is measured."""
        files = self._bank(kind)
        f = files[int(rng.integers(len(files)))]
        m = self.bank_meta[(kind, int(f.stem))]
        cw, ch = m['canvas']
        x0, y0, x1, y1 = m['box']
        look = np.asarray(Image.open(f), np.float32)
        lab = np.asarray(Image.open(f.with_name(f.stem + '_label.png')), np.float32) / 255
        s = min(W / cw, H / ch) * float(rng.uniform(.85, 1.15))
        nw, nh = max(2, int(round((x1 - x0) * s))), max(2, int(round((y1 - y0) * s)))
        if nw >= W or nh >= H:
            return
        look = cv2.resize(look, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        lab = cv2.resize(lab, (nw, nh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
        cx, cy = (x0 + x1) / 2 / cw * W, (y0 + y1) / 2 / ch * H
        px = int(np.clip(cx - nw / 2 + rng.uniform(-.03, .03) * W, 0, W - nw))
        py = int(np.clip(cy - nh / 2, 0, H - nh))
        a = look[..., 3:] / 255
        sl = np.s_[py:py + nh, px:px + nw]
        if rng.random() < F.RESTYLE and ((a[..., 0] > .5) & (lab < .1)).mean() < .02:
            flat = np.broadcast_to(F.restyle_colour(rng, plate[sl]), look[..., :3].shape)
            look = np.concatenate((flat, look[..., 3:]), -1)
        plate[sl] = plate[sl] * (1 - a) + look[..., :3] * a
        alpha[sl] = np.maximum(alpha[sl], lab)

    def _paste_mark(self, rng, plate, text, mark, W, H):
        """A brand mark near a corner (its shape into mark), half the time with characters of the scene touching it
        first and half the time the channel's name (both into text)."""
        files = self._bank('mark')
        m = np.asarray(Image.open(files[int(rng.integers(len(files)))]), np.float32) / 255
        side = int(H * rng.uniform(.05, .12))
        k = side / max(m.shape)
        mw, mh = max(2, int(m.shape[1] * k)), max(2, int(m.shape[0] * k))
        if min(mh / H, mw / H) < F.MARK_MIN:
            g = F.MARK_MIN / min(mh / H, mw / H)
            mw, mh = min(W // 3, int(mw * g) + 1), min(H // 3, int(mh * g) + 1)
        m = cv2.resize(m, (mw, mh), interpolation=cv2.INTER_AREA)
        right, bottom = rng.random() < .6, rng.random() < .35
        px = int(W - mw - rng.uniform(.02, .06) * W) if right else int(rng.uniform(.02, .06) * W)
        py = int(H - mh - rng.uniform(.03, .08) * H) if bottom else int(rng.uniform(.03, .08) * H)
        colr = np.array([255, 255, 255], np.float32) if rng.random() < .6 else rng.uniform(0, 255, 3).astype(np.float32)
        op = 1. if rng.random() < .6 else float(rng.uniform(.4, .8))
        sl = np.s_[py:py + mh, px:px + mw]
        if rng.random() < .5:
            scene = np.zeros((H, W), np.float32)
            F.mark_neighbours(rng, W, H, plate, text, scene, (px, py, px + mw, py + mh))
            text[sl] = np.where(m > .02, 0, text[sl])  # under the mark: not seen
        a = m[..., None] * op
        plate[sl] = plate[sl] * (1 - a) + colr * a
        mark[sl] = np.maximum(mark[sl], m)
        if self._bank('credit') and rng.random() < .5:
            self._paste_bank(rng, 'credit', plate, text, W, H)

    def __getitem__(self, i):
        rng = np.random.default_rng([self.seed, i])
        W, H = self.size(i)
        synth.STRETCH[0] = (GH / H) / (GW / W)
        domain = F._slot(F.DOMAIN_SLOTS, self.seed, i, 51)
        recipe = F._slot(F.RECIPE_SLOTS, self.seed, i, 52)
        if domain == 'realsub':  # the real captions keep the old maps until P2 relabels them: a filmed frame here
            domain = 'live'
        self.text_free = recipe == 'none'
        plate, kind = self._background(rng, W, H, domain)
        drawn = []  # (text map, mark map, plate before) per drawing
        taken = np.zeros((GH, GW), np.uint8)  # the drawings' ink so far, at the network's size

        def draw(fn, *, mark=False):
            """Runs fn(text, mark) on fresh full-size maps; keeps them with the picture as it was before, at the
            network's size and, for visible(), full size around what was drawn. A drawing whose ink comes within
            reach of an earlier drawing's is undone: text objects are not stacked on or beside each other (real
            frames rarely do it, and the unit rule would join them into one). Each drawing's reach is half the unit
            rule's gap along a line, ALONG * h / 2, and at least AWAY network pixels. An undone drawing is tried
            again, TRIES times in all (its drawer places it anew)."""
            before = plate.copy()
            for _ in range(TRIES):
                t = np.zeros((H, W), np.float32)
                mk = np.zeros((H, W), np.float32) if mark else None
                fn(t, mk)
                both = t if mk is None else np.maximum(t, mk)
                net = E.to_net(both)
                m = E.measure(net)
                r = max(AWAY, int(math.ceil(E.ALONG * m[1] / 2))) if m else AWAY
                disc = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * r + 1, 2 * r + 1))
                reach = cv2.dilate((net > .02).astype(np.uint8), disc)
                if not (reach & taken).any():
                    break
                plate[:] = before
            else:
                return
            taken[:] |= reach
            ys, xs = np.flatnonzero(both.max(1) > 0), np.flatnonzero(both.max(0) > 0)
            if len(ys):
                m = 8
                box = np.s_[max(0, ys[0] - m):ys[-1] + 1 + m, max(0, xs[0] - m):xs[-1] + 1 + m]
                drawn.append((t, mk, E.to_net(before), box, before[box].copy()))

        def strip(height, y0):
            height = int(min(H, max(16, height)))
            y0 = int(np.clip(y0, 0, H - height))
            return np.s_[y0:y0 + height], height

        def lines(s, h):
            def fn(t, _):
                kept = plate[s].copy()
                a = caption(rng, W, h, plate[s])
                if a is not None and s.start > 0 and a[0].max() > .05:  # cut by the strip's top: not kept
                    plate[s] = kept
                    return
                if a is not None:
                    t[s] = a
            draw(fn)

        def in_strip(s, f):
            """f(text_strip, mark_strip) on a strip of the picture."""
            def fn(t, mk):
                ts = np.zeros(t[s].shape, np.float32)
                ms = np.zeros(t[s].shape, np.float32)
                f(ts, ms)
                t[s] = ts
                if mk is not None:
                    mk[s] = ms
            return fn

        # Look-alikes that are part of the picture (drawings and graphics: 'no').
        if rng.random() < .3:
            F.stacks(rng, W, H, plate)
        if rng.random() < .3:
            F.blobs(rng, W, H, plate)
        rng.random()
        if rng.random() < .3:
            F.corner_dots(rng, W, H, plate)
        if rng.random() < F.LINE_NEG:
            F.scene_lines(rng, W, H, plate)
        extra = bool(self._bank('card'))
        if extra and recipe == 'title' and rng.random() < F.TIMES:
            recipe = 'time'
            if rng.random() < .4:
                plate *= float(rng.uniform(0, .15))
        elif extra and recipe == 'vertical' and rng.random() < F.CARDS:
            recipe = 'card'
        elif extra and recipe == 'vertical' and self._bank('deco') and rng.random() < F.DECO:
            recipe = 'deco'
        if rng.random() < F.HUD:
            if rng.random() < .5:
                plate[:] = cv2.GaussianBlur(plate, (0, 0), float(rng.uniform(2., 6.)) * H / 1080)
            F.hud_frame(rng, W, H, plate)
        rows = self.band_rows(W, H)
        wide = W * 9 >= H * 16
        # A 'none' picture has no text at all (its look-alikes above stay): the pictures with every pixel a negative.
        text_free = self.text_free
        if not text_free and rng.random() < .14:  # graphics of the scene, half with a word: the word is text, the
            # icon a mark
            for _ in range(int(rng.integers(1, 3))):
                s, h = strip(rows, rng.uniform(0, H))
                draw(in_strip(s, lambda ts, ms, h=h, s=s: _scene_graphic(rng, W, h, plate[s], ts, ms)), mark=True)
        if not text_free and rng.random() < .35:  # text of the scene
            # its level words without a board go to the free map: text like the rest, so the same map; one draw per
            # board, so draw() keeps boards apart
            for _ in range(int(rng.integers(1, 3))):
                draw(lambda t, _: F.scene_text(rng, W, H, plate, t, np.zeros((H, W), np.float32), t, n=1))
        if not text_free and rng.random() < .2:  # tilted text
            s, h = strip(rows, rng.uniform(0, H))
            draw(in_strip(s, lambda ts, ms: distract(rng, W, h, plate[s], ts, tilted=True,
                                                     tilt_alpha=np.zeros_like(ts), vert_alpha=np.zeros_like(ts))))
        bank = bool(self._bank('sub'))
        if recipe == 'subtitle' and bank and rng.random() < F.BANK_SUB:
            draw(lambda t, _: self._paste_bank(rng, 'short' if H > W else 'sub', plate, t, W, H))
        elif recipe == 'subtitle':
            for _ in range(int(rng.choice([1, 1, 2]))):
                if wide:
                    y0 = H - rows - rng.uniform(0, .06) * H if rng.random() < .85 else rng.uniform(0, .1) * H
                else:
                    y0 = rng.uniform(.3, 1.) * (H - rows)
                lines(*strip(rows, y0))
        elif recipe == 'title':
            u = rng.random()
            opening, roll = bool(self._bank('opening')), bool(self._bank('roll'))
            if bank and roll and u < .75:
                k = 'title' if u < .25 else 'roll' if u < .45 else 'opening' if u < .6 else 'lower'
                draw(lambda t, _: self._paste_bank(rng, k, plate, t, W, H))
            elif bank and u < .75:
                k = 'title' if u < (.35 if opening else .5) else 'opening' if opening and u < .6 else 'lower'
                draw(lambda t, _: self._paste_bank(rng, k, plate, t, W, H))
            elif u < (.9 if roll else .875) or not bank and u < .5:
                lines(*strip(rows * rng.uniform(1., 2.2), rng.uniform(0, H)))
            else:
                draw(lambda t, _: F.overlay_title(rng, W, H, plate, t, np.zeros((H, W), np.float32)))
        elif recipe in ('time', 'card', 'deco'):
            draw(lambda t, _: self._paste_bank(rng, recipe, plate, t, W, H))
        elif recipe == 'logo' and self._bank('mark') and rng.random() < .6:
            draw(lambda t, mk: self._paste_mark(rng, plate, t, mk, W, H), mark=True)
        elif recipe == 'vertical' and bank and rng.random() < .6:
            draw(lambda t, _: self._paste_bank(rng, 'vert', plate, t, W, H))
        elif recipe == 'logo':
            for _ in range(1 if rng.random() < .8 else 2):
                s, h = strip(rows, 0 if rng.random() < .5 else H)
                draw(in_strip(s, lambda ts, ms, h=h, s=s: logo(rng, W, h, plate[s], ts, ms)), mark=True)
            if rng.random() < .4:  # a level notice or clock near the top corners
                s, h = strip(rows, 0)
                draw(in_strip(s, lambda ts, ms: distract(rng, W, h, plate[s], ts, tilted=False)))
        elif recipe == 'vertical':
            draw(lambda t, _: F.vertical_text(rng, W, H, plate, t, np.zeros((H, W), np.float32)))
        return self._finish2(rng, plate, drawn, kind, W, H)

    def _finish2(self, rng, plate, drawn, kind, W, H):
        """Elements of every drawing, measured on the picture as finally drawn, then blur, noise and JPEG."""
        r = max(1, round(W / 960))
        net_plate = E.to_net(plate)
        els = []  # (verdict, full-size alpha, net alpha, direction, h, contrast, is_mark)
        fulls = []  # every drawing's visible alpha
        for t, mk, net_before, box, crop in drawn:
            for full, is_mark in ((t, False), (mk, True)):
                if full is None or full.max() <= 0:
                    continue
                seen = np.zeros((H, W), np.float32)
                seen[box] = visible(full[box], plate[box], crop, r)
                full = seen
                fulls.append(full)
                net_full = E.to_net(full)
                whole = E.measure(net_full)
                for a_net in E.split(net_full):
                    m = E.measure(a_net, near=whole and whole[0])
                    if m is None:
                        continue
                    c = E.contrast(a_net, net_plate, net_before)
                    els.append(dict(net=a_net, full=full, direction=m[0], h=m[1], c=c, mark=is_mark,
                                    verdict=E.verdict(m[1], c, 'icon' if is_mark else 'text',
                                                      whole and whole[1])))
        # A mark within NEAR glyph heights of a 'yes' text element is a stroke of that text (its verdict by its own
        # contrast; its height is the text's).
        texts = [e for e in els if not e['mark'] and e['verdict'] == 'yes']
        for e in els:
            if not e['mark']:
                continue
            near = [t for t in texts if _gap(e['net'], t['net']) <= NEAR * t['h']]
            if near:
                t = min(near, key=lambda t: _gap(e['net'], t['net']))
                e['h'], e['direction'] = t['h'], t['direction']
                e['verdict'] = E.verdict(t['h'], e['c'], 'text')
        yes = [e for e in els if e['verdict'] == 'yes']
        for k, e in enumerate(yes):
            e['index'] = k
        ids, area = E.units([(e['net'], e['direction'], e['h']) for e in yes])
        # Full-size maps: each element's own pixels, cut from its drawing's map by its network footprint.
        stroke = np.zeros((H, W), np.float32)
        element = np.zeros((H, W), np.int16)
        ignore = np.zeros((H, W), np.float32)
        icon = np.zeros((H, W), bool)  # ignored pixels of letterless icons (marks no text claimed)
        claimed = np.zeros((H, W), bool)
        for k, e in enumerate(els):
            foot = cv2.resize((e['net'] > 0).astype(np.uint8), (W, H), interpolation=cv2.INTER_NEAREST) > 0
            foot = cv2.dilate(foot.astype(np.uint8), np.ones((2 * r + 1, 2 * r + 1), np.uint8)) > 0
            claimed |= foot
            a = np.where(foot, e['full'], 0)
            if e['verdict'] == 'yes':
                own = a > stroke
                stroke[own] = a[own]
                element[own & (a > 0)] = e['index'] + 1
            elif e['verdict'] == 'ignore':
                ignore = np.maximum(ignore, (a > .02).astype(np.float32))
                if e['mark']:
                    icon |= a > .02
        # Drawn pixels no element holds (strokes too faint or thin to measure at the network's size) are not asked:
        # never 'no', like the weak pixels inside a real box.
        for full in fulls:
            ignore[(full > .02) & ~claimed] = 1
        net_ignore = E.to_net(ignore) > 0
        in_unit, links = E.cell_targets(area, net_ignore)
        if rng.random() < .3:
            sigma = float(rng.uniform(.3, .8))
            plate = cv2.GaussianBlur(plate, (0, 0), sigma)
            stroke = cv2.GaussianBlur(stroke, (0, 0), sigma)
        if rng.random() < .3:
            noise = np.empty(plate.shape, np.float32)
            cv2.setRNGSeed(int(rng.integers(1 << 30)))
            cv2.randn(noise, 0, float(rng.uniform(.5, 3.)))
            plate = plate + noise
        rgb = np.clip(plate, 0, 255).astype(np.uint8)
        if rng.random() < .45:
            ok, buf = cv2.imencode('.jpg', rgb[..., ::-1], [cv2.IMWRITE_JPEG_QUALITY, int(rng.integers(45, 96))])
            rgb = cv2.imdecode(buf, cv2.IMREAD_COLOR)[..., ::-1]
        # stroke ink both 'yes' and 'ignore' (overlapping drawings) is asked: the 'yes' wins
        ignore = (ignore > 0) & (stroke < .02)
        # The same at the network's size, for evaluate2.py: each 'yes' element's ink, the stroke target, ignore.
        element_net = np.zeros((GH, GW), np.int16)
        for e in yes:
            element_net[(e['net'] >= E.INK) & (element_net == 0)] = e['index'] + 1
        stats = [(e['verdict'], round(e['h'], 1), round(e['c'], 1),
                  ids[e['index']] if e['verdict'] == 'yes' else 0, bool(e['mark']), round(e['direction'])) for e in els]
        return dict(rgb=np.ascontiguousarray(rgb), stroke=np.rint(stroke * 255).astype(np.uint8),
                    ignore=ignore.astype(np.uint8), element=element, in_unit=in_unit, links=links, area=area,
                    kind=kind, stats=stats, element_net=element_net,
                    stroke_net=np.rint(E.to_net(stroke) * 255).astype(np.uint8),
                    ignore_net=(E.to_net(ignore.astype(np.float32)) > 0).astype(np.uint8),
                    icon_net=(E.to_net((ignore & icon).astype(np.float32)) > 0).astype(np.uint8))


def _scene_graphic(rng, W, h, plate, ts, ms):
    """synth.logo away from the corners (a graphic of the scene): its word into ts, its whole mark into ms (a mark
    next to its word is a stroke of the word, a mark alone is ignored, as a corner logo's)."""
    logo(rng, W, h, plate, None, word_alpha=ts, shape_alpha=ms)


def _key(p):
    return os.path.normcase(os.path.abspath(str(p)))


def _gap(a, b):
    """The least distance in network pixels between two elements' ink (alpha >= INK)."""
    ia = (a >= E.INK).astype(np.uint8)
    ib = b >= E.INK
    if not ia.any() or not ib.any():
        return 1e9
    d = cv2.distanceTransform(1 - ia, cv2.DIST_L2, 3)
    return float(d[ib].min())


def sheet(it):
    """The picture and, beside it at the network's size, its labels: each unit's strokes in a colour of its own,
    its area outlined; ignored pixels blue; every element's verdict, glyph height and contrast written at it."""
    net = cv2.resize(it['rgb'], (GW, GH), interpolation=cv2.INTER_AREA)
    show = (net * .35).astype(np.uint8)
    area = it['area']
    pal = np.array([[255, 80, 80], [80, 220, 80], [255, 200, 40], [200, 90, 255], [40, 200, 255], [255, 120, 200],
                    [160, 255, 120], [255, 160, 60]], np.uint8)
    stroke = cv2.resize(it['stroke'], (GW, GH), interpolation=cv2.INTER_AREA) >= 38
    ignore = cv2.resize(it['ignore'], (GW, GH), interpolation=cv2.INTER_AREA) > 0
    show[ignore] = (60, 90, 255)
    for u in range(1, int(area.max()) + 1):
        inside = area == u
        show[stroke & inside] = pal[(u - 1) % len(pal)]
        edge = inside & ~(cv2.erode(inside.astype(np.uint8), np.ones((3, 3), np.uint8)) > 0)
        show[edge] = pal[(u - 1) % len(pal)] // 2 + 60
    show[stroke & (area == 0)] = (255, 255, 255)  # strokes outside every area: should not happen
    im = Image.fromarray(np.concatenate([net, show], 1))
    d = ImageDraw.Draw(im)
    for k, (v, h, c, u, mk, a) in enumerate(it['stats']):
        d.text((GW + 4, 4 + 12 * k), f"{'M' if mk else 'T'} {v:6s} h={h:5.1f} c={c:5.1f} dir={a:4d} unit={u}",
               fill=(255, 255, 255))
    return im


if __name__ == '__main__':
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    ds = Pictures2(1, seed=int(sys.argv[2]) if len(sys.argv) > 2 else 5)
    for i in range(int(sys.argv[3]) if len(sys.argv) > 3 else 16):
        it = ds[i]
        sheet(it).save(out / f'{i:03d}.jpg', quality=88)
        print(i, it['rgb'].shape, it['stats'])
