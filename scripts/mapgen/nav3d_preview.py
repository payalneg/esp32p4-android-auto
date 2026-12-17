#!/usr/bin/env python3
"""Pseudo-3D preview of the head-unit navigator, rendered on the host.

The panel composes its own map from NVT1 tiles (`main/nav_map.c`): a flat,
heading-up view at one zoom. This script draws the same tiles with the
projection a *tilted* camera would need, so the look — and what it costs in
tile levels — can be judged before the compositor learns it.

Ground-plane camera, the one every "2.5D" navigator uses:

    f      focal length in pixels (horizontal FOV)
    H      virtual camera height above the ground
    pitch  how far the camera is tipped down from horizontal

A ground point `d` metres ahead of the camera and `l` metres to its right
lands at

    sx = cx + f * l / (d cos + H sin)
    sy = cy - f * (d sin - H cos) / (d cos + H sin)

The inverse (what the compositor actually needs, one per screen row) is

    A = (cy - y) / f
    d = H (A sin + cos) / (sin - A cos)
    l = (x - cx) * (d cos + H sin) / f

Rows do not all need the same zoom: the vertical source step per screen row
grows towards the horizon, so the preview picks a level per row the way the
firmware picks fallback layers — detail near the rider, z-2 at middle
distance, z-6 far out. It reports the tiles each band would need, which is
the number that decides whether the prefetch loop can keep up.

Not part of the firmware. Run from `scripts/mapgen`:

    python nav3d_preview.py --tiles build/navtiles --out build/nav3d
"""
from __future__ import annotations

import argparse
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).parent))

import navtiles as nt          # style tables, font lookup, world_units
import nvtile_format as nvt

PANEL_W, PANEL_H = 800, 480
LIFT_SCALE = 0.45            # roof lift per metre, in tiles' px/m units
BG = (74, 77, 74)              # nav_map.c BG_COLOUR, 0x4A69
HAZE = (226, 229, 226)         # what the far field fades into
EARTH_M = 40075016.686

Z_DETAIL = 17
DZ_MID, DZ_FAR = 2, 4
LEVELS = (Z_DETAIL, Z_DETAIL - DZ_MID, Z_DETAIL - DZ_FAR)


def m_per_px(z: int, lat: float) -> float:
    """Ground metres per pixel in this Mercator zoom, at this latitude."""
    return EARTH_M * math.cos(math.radians(lat)) / ((1 << z) * 256.0)


def draw_tile(layers, skip_buildings: bool = False) -> Image.Image:
    """One NVT1 tile into a 256x256 image (same style as the flat preview)."""
    tile = Image.new("RGB", (256, 256), (243, 242, 235))
    d = ImageDraw.Draw(tile)
    k = 256.0 / nvt.EXTENT

    def pts(ring):
        return [(x * k, y * k) for x, y in ring]

    for layer_id in nvt.DRAW_ORDER:
        for feat in layers.get(layer_id, ()):
            if layer_id == nvt.LAYER_LABEL:
                continue
            if skip_buildings and layer_id == nvt.LAYER_BUILDING:
                continue
            if layer_id == nvt.LAYER_ROAD:
                fill, casing, w = nt.ROAD_STYLE.get(feat.cls, nt.ROAD_STYLE[3])
                for ring in feat.rings:
                    pp = pts(ring)
                    if len(pp) < 2:
                        continue
                    if casing and w > 1:
                        d.line(pp, fill=casing, width=w + 2, joint="curve")
                    d.line(pp, fill=fill, width=w, joint="curve")
                continue
            fill, edge, w = nt.STYLE.get(layer_id, ((200, 200, 200), None, 1))
            if feat.geom == nvt.GEOM_POLYGON:
                pp = pts(feat.rings[0])
                d.polygon(pp, fill=fill)
                if edge:
                    d.line(pp + [pp[0]], fill=edge, width=1)
                for hole in feat.rings[1:]:
                    d.polygon(pts(hole), fill=(243, 242, 235))
            elif feat.geom == nvt.GEOM_LINE:
                for ring in feat.rings:
                    pp = pts(ring)
                    if len(pp) >= 2:
                        d.line(pp, fill=fill, width=w)
    return tile


class Raster:
    """Flat tiles at one zoom, pasted into one image, metres from the rider."""

    def __init__(self, root: Path, z: int, lat: float, lon: float,
                 centre_e: float, centre_n: float, back_m: float,
                 ahead_m: float, halfwidth_m: float,
                 buildings_to_m: float = 0.0,
                 skip_buildings: bool = False):
        self.z = z
        self.mpp = m_per_px(z, lat)
        self.e0 = centre_e - halfwidth_m
        self.n0 = centre_n + ahead_m
        width_m = 2 * halfwidth_m
        height_m = ahead_m + back_m
        self.w = max(1, int(round(width_m / self.mpp)))
        self.h = max(1, int(round(height_m / self.mpp)))
        # World pixels of the rider at this zoom, plus the raster's frame.
        # Mercator y grows south, so "ahead" (north) is a smaller row.
        wu_x, wu_y = nt.world_units(lon, lat, z)
        rider_x, rider_y = wu_x / 16.0, wu_y / 16.0
        x0_px = rider_x + centre_e / self.mpp - halfwidth_m / self.mpp
        y0_px = rider_y - centre_n / self.mpp - ahead_m / self.mpp
        self.tx0 = int(math.floor(x0_px / 256))
        self.ty0 = int(math.floor(y0_px / 256))
        canvas = Image.new("RGB", (self.w, self.h), (243, 242, 235))
        self.labels = []
        self.buildings = []
        self.tiles = 0

        for ty in range(math.floor(y0_px / 256),
                        math.floor((y0_px + self.h) / 256) + 1):
            for tx in range(math.floor(x0_px / 256),
                            math.floor((x0_px + self.w) / 256) + 1):
                p = root / str(z) / str(tx) / f"{ty}.vtile"
                if not p.exists():
                    continue
                _, layers = nvt.parse_tile(p.read_bytes())
                canvas.paste(draw_tile(layers, skip_buildings),
                             (int(round(tx * 256 - x0_px)),
                              int(round(ty * 256 - y0_px))))
                self.tiles += 1
                if buildings_to_m > 0:
                    for feat in layers.get(nvt.LAYER_BUILDING, ()):
                        if feat.geom != nvt.GEOM_POLYGON or not feat.rings:
                            continue
                        ring = [((tx * 256 + x / 16.0 - rider_x) * self.mpp,
                                 (rider_y - (ty * 256 + y / 16.0)) * self.mpp)
                                for x, y in feat.rings[0]]
                        if len(ring) < 3:
                            continue
                        ce = sum(p[0] for p in ring) / len(ring)
                        cn = sum(p[1] for p in ring) / len(ring)
                        if math.hypot(ce, cn) > buildings_to_m:
                            continue
                        self.buildings.append(ring)
                for layer_id in nvt.DRAW_ORDER:
                    if layer_id != nvt.LAYER_LABEL:
                        continue
                    for feat in layers.get(layer_id, ()):
                        if feat.geom != nvt.GEOM_POINT or not feat.name:
                            continue
                        x, y = feat.rings[0][0]
                        self.labels.append((
                            (tx * 256 + x / 16.0 - rider_x) * self.mpp,
                            (rider_y - (ty * 256 + y / 16.0)) * self.mpp,
                            feat.name, feat.cls, feat.rank))
        self.arr = np.asarray(canvas, dtype=np.float32)

    def sample(self, e: np.ndarray, n: np.ndarray):
        """Bilinear RGB (h,w,3) and a valid mask, from metres from the rider."""
        u = np.where(np.isfinite(e), (e - self.e0) / self.mpp, -1e9)
        v = np.where(np.isfinite(n), (self.n0 - n) / self.mpp, -1e9)
        u0 = np.floor(u)
        v0 = np.floor(v)
        fu = (u - u0)[..., None].astype(np.float32)
        fv = (v - v0)[..., None].astype(np.float32)
        iu = u0.astype(np.int32)
        iv = v0.astype(np.int32)
        ok = (iu >= 0) & (iv >= 0) & (iu < self.w - 1) & (iv < self.h - 1)
        iu = np.clip(iu, 0, self.w - 2)
        iv = np.clip(iv, 0, self.h - 2)
        a = self.arr
        top = a[iv, iu] * (1 - fu) + a[iv, iu + 1] * fu
        bot = a[iv + 1, iu] * (1 - fu) + a[iv + 1, iu + 1] * fu
        return top * (1 - fv) + bot * fv, ok


class Camera:
    """Ground-plane camera looking along `heading`, with the rider anchored."""

    def __init__(self, w: int, h: int, pitch_deg: float, bottom_m: float,
                 anchor_frac: float, fov_deg: float, flat: bool = False):
        self.w, self.h = w, h
        self.cx, self.cy = w / 2.0, h / 2.0
        self.f = (w / 2.0) / math.tan(math.radians(fov_deg) / 2.0)
        self.pitch = math.radians(pitch_deg)
        self.anchor_y = anchor_frac * h
        self.flat = flat
        if flat:
            # Orthographic: one scale, the rider at the anchor, no horizon.
            self.H = 0.0
            self.mpp = 0.0
            return
        s, c = math.sin(self.pitch), math.cos(self.pitch)
        a_bot = (self.cy - h) / self.f
        self.H = bottom_m * (s - a_bot * c) / (a_bot * s + c)
        # Where the rider has to sit for the anchor, then put the camera there.
        a_r = (self.cy - self.anchor_y) / self.f
        self.d_rider = self.H * (a_r * s + c) / (s - a_r * c)
        self.horizon_y = self.cy - self.f * math.tan(self.pitch)

    def ground(self, heading_deg: float):
        """East/north grids of the ground each screen pixel shows, and depth."""
        hd = math.radians(heading_deg)
        fwd = (math.sin(hd), math.cos(hd))       # heading 0 = north up
        right = (math.cos(hd), -math.sin(hd))
        xs = np.arange(self.w, dtype=np.float64) - self.cx
        ys = np.arange(self.h, dtype=np.float64)
        if self.flat:
            e = np.broadcast_to(xs * self.mpp, (self.h, self.w)).copy()
            n = np.broadcast_to((self.anchor_y - ys) * self.mpp,
                                (self.w, self.h)).T.copy()
            d = np.full(self.h, np.inf)
            return e, n, d, fwd, right
        s, c = math.sin(self.pitch), math.cos(self.pitch)
        a = (self.cy - ys) / self.f
        den = s - a * c
        with np.errstate(divide="ignore", invalid="ignore"):
            d = np.where(den > 1e-9, self.H * (a * s + c) / den, np.inf)
            zc = d * c + self.H * s
            l = np.outer(zc / self.f, xs)
            e = np.outer(d, [fwd[0]]) + l * right[0]
            n = np.outer(d, [fwd[1]]) + l * right[1]
        return e, n, d, fwd, right

    def project(self, e, n, heading_deg: float):
        """Metres from the camera to screen, for labels and the marker."""
        hd = math.radians(heading_deg)
        fwd = (math.sin(hd), math.cos(hd))
        right = (math.cos(hd), -math.sin(hd))
        # Grids are in rider metres; move them to the camera.
        e = np.asarray(e, dtype=np.float64)
        n = np.asarray(n, dtype=np.float64)
        if self.flat:
            return self.cx + e / self.mpp, self.anchor_y - n / self.mpp
        e = e + self.d_rider * fwd[0]
        n = n + self.d_rider * fwd[1]
        d = e * fwd[0] + n * fwd[1]
        l = e * right[0] + n * right[1]
        s, c = math.sin(self.pitch), math.cos(self.pitch)
        zc = d * c + self.H * s
        with np.errstate(divide="ignore", invalid="ignore"):
            sx = self.cx + self.f * l / zc
            sy = self.cy - self.f * (d * s - self.H * c) / zc
        sx = np.where(zc > 0.5, sx, np.nan)
        sy = np.where(zc > 0.5, sy, np.nan)
        return sx, sy

    def project3(self, e, n, h, heading_deg):
        """Screen position of a point `h` metres above the ground."""
        if self.flat:
            # Straight down: height moves nothing. Extrusions are invisible
            # here, which is exactly why the flat view cannot show them.
            return self.cx + e / self.mpp, self.anchor_y - n / self.mpp
        hd = math.radians(heading_deg)
        fwd = (math.sin(hd), math.cos(hd))
        right = (math.cos(hd), -math.sin(hd))
        e = e + self.d_rider * fwd[0]
        n = n + self.d_rider * fwd[1]
        d = e * fwd[0] + n * fwd[1]
        l = e * right[0] + n * right[1]
        s, c = math.sin(self.pitch), math.cos(self.pitch)
        zc = d * c + (self.H - h) * s
        yc = d * s - (self.H - h) * c
        if zc <= 0.5:
            return None
        return self.cx + self.f * l / zc, self.cy - self.f * yc / zc


def ring_area(ring) -> float:
    """Shoelace, in square metres; the sign says which way it winds."""
    a = 0.0
    for i in range(len(ring)):
        x1, y1 = ring[i]
        x2, y2 = ring[(i + 1) % len(ring)]
        a += x1 * y2 - x2 * y1
    return a / 2.0


def fake_height(ring) -> float:
    """Height from the footprint — a demo stand-in for `building:levels`.

    A real package would carry the OSM tag (or `height`) in the tile; the
    format has no field for it yet. Bigger footprint, taller building, plus a
    stable scatter per centroid so a row of identical blocks is not a wall of
    one height.
    """
    area = abs(ring_area(ring))
    ce = sum(p[0] for p in ring) / len(ring)
    cn = sum(p[1] for p in ring) / len(ring)
    jitter = (hash((round(ce / 7), round(cn / 7))) & 0xFF) / 255.0
    return min(26.0, (5.0 + math.sqrt(max(area, 30.0)) * 0.35) * (0.75 + 0.7 * jitter))


def draw_buildings(img: Image.Image, cam: Camera, rings, heading: float,
                   near_limit: float = 430.0, lift: bool = False,
                   px_per_m: float = 1.0):
    """Extruded footprints, drawn as prisms over the ground.

    Two modes, and they are different projections:

    * perspective (`lift=False`) — the roof is the footprint raised to a
      height and projected through the ground-plane camera, so the offset
      shrinks with distance and the walls converge;
    * a constant screen-space lift (`lift=True`) — what Organic Maps does:
      the roof polygon is the footprint moved up the screen by
      height * px_per_m, the same amount for every building in the frame.
      No convergence, no camera tilt, and the ground never has to be warped.

    Each footprint becomes a roof polygon plus one quad per edge; the roof is
    painted last so it hides the far walls, and buildings are painted far to
    near.
    """
    draw = ImageDraw.Draw(img)
    hd = math.radians(heading)
    d_rider = getattr(cam, "d_rider", 0.0)
    cam_e = -d_rider * math.sin(hd)
    cam_n = -d_rider * math.cos(hd)
    light = (-0.62, 0.78)                       # sun from the north-west
    jobs = []
    painted = 0.0
    for ring, band in rings:
        ce = sum(p[0] for p in ring) / len(ring)
        cn = sum(p[1] for p in ring) / len(ring)
        dist = math.hypot(ce, cn)
        if (band == 0) != (dist <= near_limit):
            continue
        jobs.append((dist, ring, ce, cn))
    jobs.sort(key=lambda j: -j[0])

    count = 0
    for dist, ring, ce, cn in jobs:
        h = fake_height(ring)
        base = [cam.project3(e, n, 0.0, heading) for e, n in ring]
        if lift:
            shift = min(h * px_per_m * LIFT_SCALE, 22.0)
            roof = [(p[0], p[1] - shift) for p in base] if all(base) else []
        else:
            roof = [cam.project3(e, n, h, heading) for e, n in ring]
        if any(p is None for p in base) or any(p is None for p in roof):
            continue
        winding = 1.0 if ring_area(ring) > 0 else -1.0
        top = [round(p[0]) for p in roof]
        top_y = [round(p[1]) for p in roof]
        if max(top) < -40 or min(top) > PANEL_W + 40 or \
                max(top_y) < -40 or min(top_y) > PANEL_H + 40:
            continue
        count += 1

        for i in range(len(ring)):
            j = (i + 1) % len(ring)
            ex, ey = ring[j][0] - ring[i][0], ring[j][1] - ring[i][1]
            nx, ny = ey * winding, -ex * winding
            ln = math.hypot(nx, ny)
            if ln < 1e-6:
                continue
            nx, ny = nx / ln, ny / ln
            mx = (ring[i][0] + ring[j][0]) / 2.0
            my = (ring[i][1] + ring[j][1]) / 2.0
            # Cull the walls the camera cannot see. With a constant lift the
            # projection is oblique, not radial, so every wall is drawn and
            # the roof hides the far ones.
            if not lift and nx * (cam_e - mx) + ny * (cam_n - my) <= 0:
                continue
            lit = 0.72 + 0.20 * max(0.0, nx * light[0] + ny * light[1])
            shade = 0.06 if h > 25.0 else 0.0
            col = (int((231 - 40 * shade) * lit),
                   int((223 - 40 * shade) * lit),
                   int((210 - 40 * shade) * lit))
            quad = [base[i], base[j], roof[j], roof[i]]
            draw.polygon([(round(p[0]), round(p[1])) for p in quad],
                         fill=col)
            painted += abs(ring_area([(p[0], p[1]) for p in quad]))

        tall = 0.94 - 0.12 * min(1.0, h / 40.0)
        roof_col = (int(231 * tall), int(223 * tall), int(210 * tall))
        draw.polygon([(round(p[0]), round(p[1])) for p in roof],
                     fill=roof_col, outline=(196, 186, 170))
        painted += abs(ring_area([(p[0], p[1]) for p in roof]))
    return count, painted


def level_for_rows(cam: Camera, d, bands):
    """Finest band whose source row step stays under ~1.4 px."""
    dd = np.abs(np.diff(np.append(d, d[-1])))
    dd = np.nan_to_num(dd, nan=1e9, posinf=1e9)
    lvl = np.full(cam.h, len(bands) - 1, dtype=np.int8)
    done = np.zeros(cam.h, dtype=bool)
    for i, r in enumerate(bands):
        ok = ~done & (dd / r.mpp <= 1.4)
        lvl[ok] = i
        done |= ok
    return lvl


def count_tiles(bands, lvl, e, n, row_ok=None):
    """Distinct tiles each band would have to hold, for the prefetch budget."""
    out = []
    for i, r in enumerate(bands):
        rows = lvl == i
        if row_ok is not None:
            rows = rows & row_ok
        if not rows.any():
            out.append((r.z, 0))
            continue
        with np.errstate(invalid="ignore"):
            u = np.nan_to_num((e[rows] - r.e0) / r.mpp, nan=1e7,
                              posinf=1e7, neginf=-1e7)
            v = np.nan_to_num((r.n0 - n[rows]) / r.mpp, nan=1e7,
                              posinf=1e7, neginf=-1e7)
        u = np.clip(u, -1e7, 1e7)
        v = np.clip(v, -1e7, 1e7)
        tx = r.tx0 + np.floor(u / 256).astype(np.int64)
        ty = r.ty0 + np.floor(v / 256).astype(np.int64)
        out.append((r.z, len(set(zip(tx.ravel().tolist(),
                                    ty.ravel().tolist())))))
    return out


def haze(img, d, d_max, strength=0.55):
    """Atmospheric fade: the far field is compressed, not defined."""
    t = np.clip((d - 0.4 * d_max) / max(1.0, 0.6 * d_max), 0.0, 1.0) * strength
    t = np.where(np.isfinite(d), t, 0.0)[:, None, None]
    return img * (1.0 - t) + np.array(HAZE, dtype=np.float32) * t


def sky(img, cam: Camera, d, d_max: float):
    """Everything at or past the horizon: a plain gradient, no map."""
    if cam.flat:
        return img
    for y in range(cam.h):
        if math.isfinite(d[y]) and d[y] < d_max:
            continue
        # Lighter towards the horizon, which is where the haze takes over.
        k = 0.72 + 0.28 * min(1.0, max(0.0, (y - cam.horizon_y) /
                                     max(1.0, cam.horizon_y)))
        img[y] = np.array(HAZE, dtype=np.float32) * k
    return img


def draw_labels(img: Image.Image, cam: Camera, rasters, heading: float,
                d_near: float):
    """Upright names, only where the perspective is still kind to them."""
    draw = ImageDraw.Draw(img)
    font = nt._font(15)
    placed = []
    cand = []
    for r in rasters:
        for e, n, name, kind, rank in r.labels:
            cand.append((rank, e, n, name, kind))
    cand.sort(key=lambda v: v[0])
    for rank, e, n, name, kind in cand:
        sx, sy = cam.project(e, n, heading)
        if not np.isfinite(sx) or not np.isfinite(sy):
            continue
        if not (60 <= sx < cam.w - 60 and 90 <= sy < cam.h - 12):
            continue
        # Too far up the screen means too far away to read at this size.
        if cam.flat is False and sy < 0.30 * cam.h:
            continue
        tw = draw.textlength(name, font=font)
        box = (sx - tw / 2 - 3, sy - 9, sx + tw / 2 + 3, sy + 9)
        if any(box[0] < b[2] and b[0] < box[2] and
               box[1] < b[3] and b[1] < box[3] for b in placed):
            continue
        placed.append(box)
        draw.rectangle(box, fill=(20, 24, 28))
        draw.text((box[0] + 3, box[1] + 1), name, font=font,
                  fill=(255, 230, 190) if kind == nvt.LABEL_WATER
                  else (255, 255, 255))


def draw_arrow(img: Image.Image, cam: Camera):
    """The rider, same shape as nav_map.c: white casing, blue body, up."""
    draw = ImageDraw.Draw(img)
    cx, cy = cam.cx, cam.anchor_y
    tip, back, half = 19.0, 9.0, 12.0
    body = [(cx, cy - tip), (cx + half, cy + back), (cx - half, cy + back)]
    gx = sum(p[0] for p in body) / 3
    gy = sum(p[1] for p in body) / 3
    case = [(gx + (x - gx) * 1.5, gy + (y - gy) * 1.5) for x, y in body]
    draw.polygon(case, fill=(255, 255, 255))
    draw.polygon(body, fill=(30, 60, 190))


def render(tiles: Path, lat: float, lon: float, heading: float,
           pitch: float, bottom_m: float, flat: bool, d_max: float,
           near_z: int = Z_DETAIL, buildings: bool = False,
           flat_z: int = Z_DETAIL):
    mpp = m_per_px(flat_z if flat else near_z, lat)
    if flat:
        halfw = PANEL_W * 0.56 * mpp + 40.0
        ahead = PANEL_H * 0.56 * mpp + 40.0
        bands = [Raster(tiles, flat_z, lat, lon, 0.0, 0.0,
                        back_m=ahead, ahead_m=ahead, halfwidth_m=halfw,
                        buildings_to_m=(halfw * 1.5) if buildings else 0.0,
                        skip_buildings=buildings)]
    else:
        bands = [
            Raster(tiles, near_z, lat, lon, 0.0, 0.0,
                   back_m=120, ahead_m=400, halfwidth_m=380,
                   buildings_to_m=520.0 if buildings else 0.0),
            Raster(tiles, near_z - DZ_MID, lat, lon, 0.0, 0.0,
                   back_m=250, ahead_m=1500, halfwidth_m=1300,
                   buildings_to_m=1800.0 if buildings else 0.0),
            Raster(tiles, max(8, near_z - DZ_FAR), lat, lon, 0.0, 0.0,
                   back_m=600, ahead_m=5000, halfwidth_m=4200),
        ]
    cam = Camera(PANEL_W, PANEL_H, pitch, bottom_m,
                 0.5 if flat else 0.78, 55.0, flat=flat)
    if flat:
        cam.mpp = mpp
    e, n, d, _, _ = cam.ground(heading)
    if flat:
        sampled, ok = bands[0].sample(e, n)
        img = np.where(ok[..., None], sampled, np.array(BG, np.float32))
        lvl = np.zeros(PANEL_H, dtype=np.int8)
    else:
        lvl = level_for_rows(cam, d, bands)
        row_ok = np.isfinite(d) & (d < d_max)
        img = np.zeros((PANEL_H, PANEL_W, 3), dtype=np.float32)
        img[:] = np.array(BG, np.float32)
        for i, r in enumerate(bands):
            rows = (lvl == i) & row_ok
            if not rows.any():
                continue
            sampled, ok = r.sample(e, n)
            take = rows[:, None] & ok
            img = np.where(take[..., None], sampled, img)
        img = haze(img, np.where(row_ok, d, np.inf), d_max)
        img = sky(img, cam, d, d_max)
    out = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8))
    if buildings and not flat:
        rings = [(r, 0) for r in bands[0].buildings]
        rings += [(r, 1) for r in bands[1].buildings]
        count, painted = draw_buildings(out, cam, rings, heading)
        print(f"{'':24s} buildings: {count} prisms,"
              f" {painted / (PANEL_W * PANEL_H) * 100:.0f}% of the panel painted")
    elif buildings and flat:
        rings = [(r, 0) for r in bands[0].buildings]
        count, painted = draw_buildings(out, cam, rings, heading,
                                        lift=True, px_per_m=1.0 / mpp)
        print(f"{'':24s} roof lift: {count} buildings,"
              f" {painted / (PANEL_W * PANEL_H) * 100:.0f}% of the panel painted")
    draw_labels(out, cam, bands, heading, 0.0)
    draw_arrow(out, cam)
    return out, cam, d, mpp, bands, lvl


def stats(name: str, cam: Camera, d, mpp: float, bands, lvl, e, n, far=1500.0):
    if cam.flat:
        print(f"{name:24s} flat, {PANEL_W * mpp:.0f} x {PANEL_H * mpp:.0f} m,"
              f" {mpp * 1000:.0f} mm/px")
        return
    finite = d[np.isfinite(d)]
    print(f"{name:24s} horizon y={cam.horizon_y:6.1f}  H={cam.H:6.1f} m"
          f"  rider {cam.d_rider:5.0f} m ahead of camera")
    print(f"{'':24s} bottom {finite[-1]:5.0f} m, top "
          f"{min(finite[0], 9999):5.0f} m, centre {d[PANEL_H // 2]:5.0f} m")
    zc_bot = finite[-1] * math.cos(cam.pitch) + cam.H * math.sin(cam.pitch)
    width = 2 * zc_bot * math.tan(math.radians(27.5))
    mm = width / PANEL_W * 1000.0
    print(f"{'':24s} ground at the bottom row: {width:5.0f} m wide"
          f" -> {mm:.0f} mm/px, {mpp * 1000 / mm:.1f}x the near zoom")
    counts = count_tiles(bands, lvl, e, n, np.isfinite(d) & (d < far))
    print(f"{'':24s} tiles: " + ", ".join(f"z{z} {c}" for z, c in counts))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tiles", type=Path,
                    default=Path("build/navtiles"))
    ap.add_argument("--out", type=Path, default=Path("build/nav3d"))
    ap.add_argument("--lat", type=float, default=50.0617)
    ap.add_argument("--lon", type=float, default=19.9373)
    ap.add_argument("--heading", type=float, default=30.0)
    ap.add_argument("--only", default=None,
                    help="render just one variant by name (flat, 3d, 3d-low)")
    ap.add_argument("--tag", default="",
                    help="suffix for the output file names")
    ap.add_argument("--near", type=int, default=Z_DETAIL,
                    help="zoom of the near band (the panel's detail zoom)")
    ap.add_argument("--flat-z", type=int, default=Z_DETAIL,
                    help="zoom of the flat view (the panel's usual zoom)")
    ap.add_argument("--pitch", type=float, default=None,
                    help="one camera by hand: pitch in degrees ...")
    ap.add_argument("--bottom", type=float, default=None,
                    help="... and the distance of the bottom screen row")
    ap.add_argument("--far", type=float, default=1500.0,
                    help="everything past this many metres fades to haze")
    ap.add_argument("--buildings", action="store_true",
                    help="extrude the building footprints into prisms")
    args = ap.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)

    variants = [
        ("flat", dict(flat=True, pitch=0.0, bottom_m=0.0)),
        ("3d", dict(flat=False, pitch=22.0, bottom_m=90.0)),
        ("3d-low", dict(flat=False, pitch=18.0, bottom_m=45.0)),
    ]
    if args.pitch is not None and args.bottom is not None:
        variants = [(args.only or "custom",
                     dict(flat=False, pitch=args.pitch, bottom_m=args.bottom))]
    for name, kw in variants:
        if args.only and name != args.only:
            continue
        img, cam, d, mpp, bands, lvl = render(
            args.tiles, args.lat, args.lon, args.heading,
            kw["pitch"], kw["bottom_m"], kw["flat"], d_max=args.far,
            near_z=args.near, buildings=args.buildings,
            flat_z=args.flat_z)
        path = args.out / (f"nav-{name}-{args.tag}.png" if args.tag
                           else f"nav-{name}.png")
        img.save(path)
        e, n, _, _, _ = cam.ground(args.heading)
        stats(name, cam, d, mpp, bands, lvl, e, n, args.far)
        print(f"{'':24s} -> {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
