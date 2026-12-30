#!/usr/bin/env python3
"""Compile the SVG symbols of UiUi's Linux build into symbol outlines.

Every `Symbols/<name>.svg` is one drawing of a symbol at regular weight and medium scale. This
script draws it in the requested weights (all nine by default) and three scales, turns the strokes
into compact filled outlines (exact analytic outlines for circles/rects and FreeType's stroker with
sub-pixel-exact Bezier merging & quadratic degree reduction for paths), and writes `<name>.json` in
the format script/resources/build_resources.py compiles.

A drawing is 24 units tall, 17 units to the point size, with its optical center on the line
y = 12, which sits at half the height of capital letters. The elements are path, circle and rect,
drawn in order:

    class="stroke"  a line whose width follows the weight; 1.5 units at regular
    class="fill"    a filled shape; its own stroke-width rounds the corners
    class="clear"   erases what is below: the shape when it is filled, and its line, which
                    follows the weight and is `data-gap` units wider on both sides

Usage:
    build_symbols.py --output <directory> [--weights <comma-list>]
    build_symbols.py --dedup-archive <archive>
    build_symbols.py --list-inputs
    build_symbols.py --check-manifest <manifest> ...
"""

import argparse
import concurrent.futures
import ctypes
import ctypes.util
import json
import math
import os
import pathlib
import re
import struct
import sys
import xml.etree.ElementTree

ROOT = pathlib.Path(__file__).resolve().parent
SYMBOLS = ROOT / "Symbols"
MANIFEST = ROOT / "LinuxSymbols.json"
SVG = "{http://www.w3.org/2000/svg}"

UNITS_PER_POINT = 17.0
CENTER = 12.0
# Half the system font's capital height.
CAP_CENTER = 0.3535
REGULAR_STROKE = 1.5
WEIGHTS = {
    "ultraLight": 0.36,
    "thin": 0.56,
    "light": 0.78,
    "regular": 1.0,
    "medium": 1.15,
    "semibold": 1.33,
    "bold": 1.54,
    "heavy": 1.76,
    "black": 2.0,
}
# The size of the drawing and of its strokes.
SCALES = {"small": (0.79, 0.92), "medium": (1.0, 1.0), "large": (1.28, 1.1)}
# How much of the change in stroke width filled shapes take on.
FILL_GROWTH = 0.25
FIXED = 1024.0
# Optimal cubic Bezier handle length factor for a 90-degree circular arc: 4/3 * tan(pi/8).
KAPPA = 4.0 / 3.0 * math.tan(math.pi / 8.0)
# Exact cubic-to-quadratic degree reduction error constant: sqrt(3) / 36.
SQRT3_OVER_36 = math.sqrt(3.0) / 36.0
# Curve simplification tolerance in 24-unit SVG space (~0.00024 em = ~0.006 px at 17pt @ 1.5x).
SIMPLIFY_TOL = 0.004


def fail(message):
    raise SystemExit(f"build_symbols.py: {message}")


# --- Paths: lists of subpaths, each (start, segments, closed), with segments ("L", p),
# ("Q", c, p), or ("C", c1, c2, p).

PATH_TOKEN = re.compile(r"[A-Za-z]|[-+]?(?:\d*\.\d+|\d+)(?:[eE][-+]?\d+)?")
ARGUMENTS = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "S": 4, "Q": 4, "A": 7, "Z": 0}


def arc_segments(start, rx, ry, rotation, large, sweep, end):
    """An SVG elliptical arc as cubic curves."""
    if start == end:
        return []
    if rx == 0 or ry == 0:
        return [("L", end)]
    angle = math.radians(rotation)
    cosine, sine = math.cos(angle), math.sin(angle)
    dx, dy = (start[0] - end[0]) / 2, (start[1] - end[1]) / 2
    x, y = cosine * dx + sine * dy, -sine * dx + cosine * dy
    rx, ry = abs(rx), abs(ry)
    grow = math.sqrt(x * x / (rx * rx) + y * y / (ry * ry))
    if grow > 1:
        rx, ry = rx * grow, ry * grow
    numerator = max(0.0, rx * rx * ry * ry - rx * rx * y * y - ry * ry * x * x)
    factor = math.sqrt(numerator / (rx * rx * y * y + ry * ry * x * x))
    factor = -factor if large == sweep else factor
    cx, cy = factor * rx * y / ry, -factor * ry * x / rx
    middle = ((start[0] + end[0]) / 2, (start[1] + end[1]) / 2)
    center = (cosine * cx - sine * cy + middle[0], sine * cx + cosine * cy + middle[1])
    first = math.atan2((y - cy) / ry, (x - cx) / rx)
    extent = math.atan2((-y - cy) / ry, (-x - cx) / rx) - first
    if sweep and extent < 0:
        extent += 2 * math.pi
    elif not sweep and extent > 0:
        extent -= 2 * math.pi
    count = max(1, math.ceil(abs(extent) / (math.pi / 2) - 1e-9))
    step = extent / count
    handle = 4 / 3 * math.tan(step / 4)

    def place(px, py):
        return (
            center[0] + cosine * rx * px - sine * ry * py,
            center[1] + sine * rx * px + cosine * ry * py,
        )

    segments = []
    for index in range(count):
        a, b = first + step * index, first + step * (index + 1)
        segments.append((
            "C",
            place(math.cos(a) - handle * math.sin(a), math.sin(a) + handle * math.cos(a)),
            place(math.cos(b) + handle * math.sin(b), math.sin(b) - handle * math.cos(b)),
            end if index + 1 == count else place(math.cos(b), math.sin(b)),
        ))
    return segments


def parse_path(data, where):
    tokens = PATH_TOKEN.findall(data)
    subpaths, segments = [], []
    current = start = (0.0, 0.0)
    last_control = None
    command = None
    index = 0

    def finish(closed):
        nonlocal segments
        if segments:
            subpaths.append((start, segments, closed))
        segments = []

    while index < len(tokens):
        if tokens[index].isalpha():
            command = tokens[index]
            index += 1
        upper = command.upper() if command else ""
        if upper not in ARGUMENTS:
            fail(f"{where}: unsupported path command {command!r}")
        count = ARGUMENTS[upper]
        try:
            values = [float(token) for token in tokens[index:index + count]]
        except ValueError:
            values = []
        if len(values) != count:
            fail(f"{where}: truncated path data")
        index += count
        ox, oy = current if command.islower() else (0.0, 0.0)
        control = None
        if upper == "M":
            finish(False)
            current = start = (ox + values[0], oy + values[1])
            command = "l" if command.islower() else "L"
        elif upper == "Z":
            if current != start:
                segments.append(("L", start))
            finish(True)
            current = start
            command = None
        elif upper == "A":
            end = (ox + values[5], oy + values[6])
            segments += arc_segments(current, *values[:3], values[3] != 0, values[4] != 0, end)
            current = end
        elif upper in "LHV":
            if upper == "L":
                current = (ox + values[0], oy + values[1])
            elif upper == "H":
                current = (ox + values[0], current[1])
            else:
                current = (current[0], oy + values[0])
            segments.append(("L", current))
        else:
            points = [(ox + values[i], oy + values[i + 1]) for i in range(0, count, 2)]
            if upper == "S":
                mirrored = current if last_control is None else (
                    2 * current[0] - last_control[0], 2 * current[1] - last_control[1])
                points.insert(0, mirrored)
            elif upper == "Q":
                middle, end = points
                points = [
                    tuple(a + (m - a) * 2 / 3 for a, m in zip(current, middle)),
                    tuple(b + (m - b) * 2 / 3 for b, m in zip(end, middle)),
                    end,
                ]
            segments.append(("C", *points))
            control, current = points[1], points[2]
        last_control = control
    finish(False)
    if not subpaths:
        fail(f"{where}: empty path")
    return subpaths


# --- Geometry helpers & sub-pixel-exact Bezier simplification.

def pt_dist(a, b):
    return math.hypot(a[0] - b[0], a[1] - b[1])


def point_to_seg_dist(p, a, b):
    vx, vy = b[0] - a[0], b[1] - a[1]
    wx, wy = p[0] - a[0], p[1] - a[1]
    len2 = vx * vx + vy * vy
    if len2 <= 1e-12:
        return math.hypot(wx, wy)
    t = max(0.0, min(1.0, (wx * vx + wy * vy) / len2))
    return math.hypot(wx - t * vx, wy - t * vy)


def eval_cubic(p0, p1, p2, p3, t):
    mt = 1.0 - t
    mt2 = mt * mt
    t2 = t * t
    a = mt2 * mt
    b = 3.0 * mt2 * t
    c = 3.0 * mt * t2
    d = t2 * t
    return (
        a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0],
        a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1],
    )


def cubic_tangent_start(p0, p1, p2, p3):
    for q in (p1, p2, p3):
        dx, dy = q[0] - p0[0], q[1] - p0[1]
        d = math.hypot(dx, dy)
        if d > 1e-7:
            return (dx / d, dy / d)
    return None


def cubic_tangent_end(p0, p1, p2, p3):
    for q in (p2, p1, p0):
        dx, dy = p3[0] - q[0], p3[1] - q[1]
        d = math.hypot(dx, dy)
        if d > 1e-7:
            return (dx / d, dy / d)
    return None


def fit_single_cubic(cubics, tol):
    """Fit one cubic Bezier preserving endpoints and G1 end tangents across a smooth cubic run."""
    p0 = cubics[0][0]
    p3 = cubics[-1][3]
    t0 = cubic_tangent_start(*cubics[0])
    t_end = cubic_tangent_end(*cubics[-1])
    if t0 is None or t_end is None:
        return None
    t3 = (-t_end[0], -t_end[1])
    samples = []
    cum = [0.0]
    for cubic in cubics:
        for k in range(1, 7):
            pt = eval_cubic(*cubic, k / 6.0)
            prev = samples[-1] if samples else p0
            cum.append(cum[-1] + pt_dist(prev, pt))
            samples.append(pt)
    total_len = cum[-1]
    if total_len <= 1e-7:
        return None
    ts = [cum[i + 1] / total_len for i in range(len(samples) - 1)]
    pts = samples[:-1]
    c00 = c01 = c11 = r0 = r1 = 0.0
    for pt, t in zip(pts, ts):
        mt = 1.0 - t
        mt2 = mt * mt
        t2 = t * t
        b0 = mt2 * mt
        b1 = 3.0 * mt2 * t
        b2 = 3.0 * mt * t2
        b3 = t2 * t
        ax, ay = b1 * t0[0], b1 * t0[1]
        bx, by = b2 * t3[0], b2 * t3[1]
        dx = pt[0] - ((b0 + b1) * p0[0] + (b2 + b3) * p3[0])
        dy = pt[1] - ((b0 + b1) * p0[1] + (b2 + b3) * p3[1])
        c00 += ax * ax + ay * ay
        c01 += ax * bx + ay * by
        c11 += bx * bx + by * by
        r0 += ax * dx + ay * dy
        r1 += bx * dx + by * dy
    det = c00 * c11 - c01 * c01
    if abs(det) <= 1e-12:
        return None
    alpha = (r0 * c11 - r1 * c01) / det
    beta = (c00 * r1 - c01 * r0) / det
    if alpha <= 0.0 or beta <= 0.0 or alpha > total_len * 2.0 or beta > total_len * 2.0:
        return None
    c1 = (p0[0] + alpha * t0[0], p0[1] + alpha * t0[1])
    c2 = (p3[0] + beta * t3[0], p3[1] + beta * t3[1])
    tol2 = tol * tol
    for pt, t in zip(pts, ts):
        qx, qy = eval_cubic(p0, c1, c2, p3, t)
        ex, ey = qx - pt[0], qy - pt[1]
        if ex * ex + ey * ey <= tol2:
            continue
        mt = 1.0 - t
        dx = 3.0 * (mt * mt * (c1[0] - p0[0]) + 2.0 * mt * t * (c2[0] - c1[0]) + t * t * (p3[0] - c2[0]))
        dy = 3.0 * (mt * mt * (c1[1] - p0[1]) + 2.0 * mt * t * (c2[1] - c1[1]) + t * t * (p3[1] - c2[1]))
        denom = dx * dx + dy * dy
        if denom > 1e-12:
            t2 = max(0.0, min(1.0, t - (ex * dx + ey * dy) / denom))
            qx, qy = eval_cubic(p0, c1, c2, p3, t2)
            ex, ey = qx - pt[0], qy - pt[1]
        if ex * ex + ey * ey > tol2:
            return None
    return ("C", c1, c2, p3)


def reduce_cubic(p0, p1, p2, p3, tol=SIMPLIFY_TOL):
    """Degree-reduce a cubic to a line or quadratic when exact within `tol`."""
    if point_to_seg_dist(p1, p0, p3) <= tol * 0.5 and point_to_seg_dist(p2, p0, p3) <= tol * 0.5:
        return ("L", p3)
    ex = p3[0] - 3.0 * p2[0] + 3.0 * p1[0] - p0[0]
    ey = p3[1] - 3.0 * p2[1] + 3.0 * p1[1] - p0[1]
    if SQRT3_OVER_36 * math.hypot(ex, ey) <= tol:
        q = (
            (3.0 * p1[0] - p0[0] + 3.0 * p2[0] - p3[0]) * 0.25,
            (3.0 * p1[1] - p0[1] + 3.0 * p2[1] - p3[1]) * 0.25,
        )
        return ("Q", q, p3)
    return ("C", p1, p2, p3)


def simplify_subpath(subpath, tol=SIMPLIFY_TOL):
    """Undo FreeType stroker oversubdivision while staying within `tol` of the exact curve."""
    start, segments, closed = subpath
    if not segments:
        return subpath
    items = []
    cur = start
    for seg in segments:
        kind = seg[0]
        end = seg[-1]
        if kind == "L":
            if pt_dist(cur, end) < 1e-5:
                continue
            items.append((cur, seg))
            cur = end
        elif kind == "C":
            p1, p2, p3 = seg[1], seg[2], seg[3]
            if max(pt_dist(cur, p1), pt_dist(cur, p2), pt_dist(cur, p3)) < 1e-5:
                continue
            if point_to_seg_dist(p1, cur, p3) <= tol * 0.5 and point_to_seg_dist(p2, cur, p3) <= tol * 0.5:
                if pt_dist(cur, p3) >= 1e-5:
                    items.append((cur, ("L", p3)))
                    cur = p3
            else:
                items.append((cur, seg))
                cur = p3
        else:
            items.append((cur, seg))
            cur = end
    if not items:
        return subpath

    # Rotate a closed contour to begin at a corner so smooth runs don't split across the seam.
    if closed and len(items) > 1:
        def is_smooth(idx):
            prev_p0, prev_seg = items[(idx - 1) % len(items)]
            cur_p0, cur_seg = items[idx]
            if prev_seg[0] == "L" and cur_seg[0] == "L":
                d1x, d1y = prev_seg[1][0] - prev_p0[0], prev_seg[1][1] - prev_p0[1]
                d2x, d2y = cur_seg[1][0] - cur_p0[0], cur_seg[1][1] - cur_p0[1]
                l1, l2 = math.hypot(d1x, d1y), math.hypot(d2x, d2y)
                return l1 > 1e-7 and l2 > 1e-7 and (d1x * d2x + d1y * d2y) / (l1 * l2) > 0.9995
            if prev_seg[0] == "C" and cur_seg[0] == "C":
                t1 = cubic_tangent_end(prev_p0, prev_seg[1], prev_seg[2], prev_seg[3])
                t2 = cubic_tangent_start(cur_p0, cur_seg[1], cur_seg[2], cur_seg[3])
                return bool(t1 and t2 and (t1[0] * t2[0] + t1[1] * t2[1]) > 0.998)
            return False

        for i in range(len(items)):
            if not is_smooth(i):
                if i > 0:
                    items = items[i:] + items[:i]
                break

    merged = []
    i = 0
    n = len(items)
    while i < n:
        p0, seg = items[i]
        if seg[0] == "L":
            j = i + 1
            pts = [p0, seg[1]]
            while j < n and items[j][1][0] == "L":
                cand_end = items[j][1][1]
                pvx, pvy = pts[-1][0] - pts[-2][0], pts[-1][1] - pts[-2][1]
                nvx, nvy = cand_end[0] - pts[-1][0], cand_end[1] - pts[-1][1]
                if pvx * nvx + pvy * nvy <= 0:
                    break
                if any(point_to_seg_dist(mid, p0, cand_end) > tol * 0.5 for mid in pts[1:]):
                    break
                pts.append(cand_end)
                j += 1
            merged.append((p0, ("L", pts[-1])))
            i = j
        elif seg[0] == "C":
            run = [(p0, seg[1], seg[2], seg[3])]
            j = i + 1
            while j < n and items[j][1][0] == "C":
                prev = run[-1]
                cur_p0, cur_seg = items[j]
                t1 = cubic_tangent_end(*prev)
                t2 = cubic_tangent_start(cur_p0, cur_seg[1], cur_seg[2], cur_seg[3])
                if not t1 or not t2 or (t1[0] * t2[0] + t1[1] * t2[1]) <= 0.998:
                    break
                run.append((cur_p0, cur_seg[1], cur_seg[2], cur_seg[3]))
                j += 1
            pos = 0
            while pos < len(run):
                best_k = 1
                best_seg = ("C", run[pos][1], run[pos][2], run[pos][3])
                for k in range(2, min(len(run) - pos, 8) + 1):
                    fitted = fit_single_cubic(run[pos:pos + k], tol)
                    if fitted is not None:
                        # Keep chordal bow modest so Cairo's 0.1px flattener stays razor-sharp.
                        p_start, p_end = run[pos][0], run[pos + k - 1][3]
                        if max(point_to_seg_dist(fitted[1], p_start, p_end),
                               point_to_seg_dist(fitted[2], p_start, p_end)) <= 1.5:
                            best_k = k
                            best_seg = fitted
                        else:
                            break
                    else:
                        break
                merged.append((run[pos][0], best_seg))
                pos += best_k
            i = j
        else:
            merged.append((p0, seg))
            i += 1

    final_segs = [
        reduce_cubic(p0, seg[1], seg[2], seg[3], tol) if seg[0] == "C" else seg
        for p0, seg in merged
    ]
    return (merged[0][0], final_segs, closed)


# --- Exact analytic contours for circles & rounded rects.
# Outer contours wind CCW in SVG y-down (negative signed area) and inner hole contours wind CW
# (positive signed area), matching FreeType's stroker winding so nonZero union stays identical.

def circle_subpath(cx, cy, r, outer=True):
    n = 8 if r > 4.0 else 4
    step = (-2.0 if outer else 2.0) * math.pi / n
    k = (4.0 / 3.0) * math.tan(abs(step) / 4.0) * (-1.0 if outer else 1.0)
    start = (cx + r, cy)
    segs = []
    for i in range(n):
        a, b = i * step, (i + 1) * step
        p0 = (cx + r * math.cos(a), cy + r * math.sin(a))
        p1 = (cx + r * (math.cos(a) - k * math.sin(a)), cy + r * (math.sin(a) + k * math.cos(a)))
        p2 = (cx + r * (math.cos(b) + k * math.sin(b)), cy + r * (math.sin(b) - k * math.cos(b)))
        p3 = start if i + 1 == n else (cx + r * math.cos(b), cy + r * math.sin(b))
        segs.append(reduce_cubic(p0, p1, p2, p3))
    return (start, segs, True)


def rect_subpath(x, y, w, h, r, outer=True):
    r = max(0.0, min(r, w / 2.0, h / 2.0))
    x0, y0, x1, y1 = x, y, x + w, y + h
    if r <= 1e-6:
        if outer:
            return ((x0, y0), [("L", (x0, y1)), ("L", (x1, y1)), ("L", (x1, y0)), ("L", (x0, y0))], True)
        return ((x0, y0), [("L", (x1, y0)), ("L", (x1, y1)), ("L", (x0, y1)), ("L", (x0, y0))], True)
    k = r * KAPPA
    segs = []
    if outer:
        start = (x0 + r, y0)
        segs.append(("C", (x0 + r - k, y0), (x0, y0 + r - k), (x0, y0 + r)))
        if y1 - r > y0 + r + 1e-6:
            segs.append(("L", (x0, y1 - r)))
        segs.append(("C", (x0, y1 - r + k), (x0 + r - k, y1), (x0 + r, y1)))
        if x1 - r > x0 + r + 1e-6:
            segs.append(("L", (x1 - r, y1)))
        segs.append(("C", (x1 - r + k, y1), (x1, y1 - r + k), (x1, y1 - r)))
        if y1 - r > y0 + r + 1e-6:
            segs.append(("L", (x1, y0 + r)))
        segs.append(("C", (x1, y0 + r - k), (x1 - r + k, y0), (x1 - r, y0)))
        if x1 - r > x0 + r + 1e-6:
            segs.append(("L", (x0 + r, y0)))
    else:
        start = (x0 + r, y0)
        if x1 - r > x0 + r + 1e-6:
            segs.append(("L", (x1 - r, y0)))
        segs.append(("C", (x1 - r + k, y0), (x1, y0 + r - k), (x1, y0 + r)))
        if y1 - r > y0 + r + 1e-6:
            segs.append(("L", (x1, y1 - r)))
        segs.append(("C", (x1, y1 - r + k), (x1 - r + k, y1), (x1 - r, y1)))
        if x1 - r > x0 + r + 1e-6:
            segs.append(("L", (x0 + r, y1)))
        segs.append(("C", (x0 + r - k, y1), (x0, y1 - r + k), (x0, y1 - r)))
        if y1 - r > y0 + r + 1e-6:
            segs.append(("L", (x0, y0 + r)))
        segs.append(("C", (x0, y0 + r - k), (x0 + r - k, y0), (x0 + r, y0)))
    return simplify_subpath((start, segs, True))


def stroke_analytic(geom, sw):
    shape, params = geom
    hw = sw * 0.5
    if shape == "circle":
        cx, cy, r = params
        res = [circle_subpath(cx, cy, r + hw, outer=True)]
        if r - hw > 1e-4:
            res.append(circle_subpath(cx, cy, r - hw, outer=False))
        return res
    if shape == "rect":
        x, y, w, h, r = params
        res = [rect_subpath(x - hw, y - hw, w + sw, h + sw, r + hw, outer=True)]
        if w > sw + 1e-4 and h > sw + 1e-4:
            res.append(rect_subpath(x + hw, y + hw, w - sw, h - sw, max(0.0, r - hw), outer=False))
        return res
    return None


def fill_analytic(geom, outset):
    shape, params = geom
    hw = outset * 0.5 if outset > 0.02 else 0.0
    if shape == "circle":
        cx, cy, r = params
        return [circle_subpath(cx, cy, r + hw, outer=True)]
    if shape == "rect":
        x, y, w, h, r = params
        return [rect_subpath(x - hw, y - hw, w + 2.0 * hw, h + 2.0 * hw, r + hw, outer=True)]
    return None


# --- FreeType's stroker.

class Vector(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


class Outline(ctypes.Structure):
    _fields_ = [
        ("n_contours", ctypes.c_ushort),
        ("n_points", ctypes.c_ushort),
        ("points", ctypes.POINTER(Vector)),
        ("tags", ctypes.POINTER(ctypes.c_ubyte)),
        ("contours", ctypes.POINTER(ctypes.c_ushort)),
        ("flags", ctypes.c_int),
    ]


class Stroker:
    """Turns lines with round caps and joins into outlines. The outlines of all lines wind the same
    way, so overlapping ones fill as one shape under the nonzero rule."""

    def __init__(self):
        name = ctypes.util.find_library("freetype") or "libfreetype.so.6"
        try:
            self.library = ctypes.CDLL(name)
        except OSError as error:
            fail(f"FreeType is needed to outline strokes: {error}")
        self.library.FT_Stroker_Set.argtypes = [
            ctypes.c_void_p, ctypes.c_long, ctypes.c_int, ctypes.c_int, ctypes.c_long]
        self.library.FT_Stroker_Set.restype = None
        self.library.FT_Stroker_Export.restype = None
        self.handle = ctypes.c_void_p()
        self.stroker = ctypes.c_void_p()
        self.call("FT_Init_FreeType", ctypes.byref(self.handle))
        self.call("FT_Stroker_New", self.handle, ctypes.byref(self.stroker))

    def call(self, name, *arguments):
        if getattr(self.library, name)(*arguments) != 0:
            fail(f"{name} failed")

    def stroke(self, subpaths, width):
        result = []
        for start, segments, closed in subpaths:
            self.library.FT_Stroker_Set(self.stroker, round(width / 2 * FIXED), 1, 0, 0)
            vector = lambda point: ctypes.byref(Vector(round(point[0] * FIXED), round(point[1] * FIXED)))
            self.call("FT_Stroker_BeginSubPath", self.stroker, vector(start), ctypes.c_ubyte(not closed))
            for segment in segments:
                self.call(
                    "FT_Stroker_LineTo" if segment[0] == "L" else "FT_Stroker_CubicTo",
                    self.stroker, *(vector(point) for point in segment[1:]))
            self.call("FT_Stroker_EndSubPath", self.stroker)
            points, contours = ctypes.c_uint(), ctypes.c_uint()
            self.call("FT_Stroker_GetCounts", self.stroker, ctypes.byref(points), ctypes.byref(contours))
            outline = Outline()
            storage = (
                (Vector * points.value)(), (ctypes.c_ubyte * points.value)(),
                (ctypes.c_ushort * contours.value)())
            outline.points, outline.tags, outline.contours = storage
            self.library.FT_Stroker_Export(self.stroker, ctypes.byref(outline))
            result += self.contours(outline)
        return result

    @staticmethod
    def contours(outline):
        result, first = [], 0
        for contour in range(outline.n_contours):
            last = outline.contours[contour]
            points = [
                ((outline.points[i].x / FIXED, outline.points[i].y / FIXED), outline.tags[i] & 3)
                for i in range(first, last + 1)]
            first = last + 1
            # Tags: 1 on the curve, 0 a quadratic control, 2 a cubic one. The stroker starts on it.
            if len(points) < 3 or points[0][1] != 1:
                continue
            start = points[0][0]
            segments, controls = [], []
            for point, tag in points[1:] + [points[0]]:
                if tag != 1:
                    controls.append(point)
                    continue
                if len(controls) == 2:
                    segments.append(("C", *controls, point))
                elif len(controls) == 1:
                    segments.append(("Q", controls[0], point))
                else:
                    segments.append(("L", point))
                controls = []
            result.append((start, segments, True))
        return result


# --- Symbols.

def curve_points(start, segment, steps=16):
    """Points along a segment, for its bounds."""
    controls = [start, *segment[1:]]
    if len(controls) == 2:
        return [segment[1]]
    result = []
    for index in range(1, steps + 1):
        t = index / steps
        level = controls
        while len(level) > 1:
            level = [tuple(a + (b - a) * t for a, b in zip(p, q)) for p, q in zip(level, level[1:])]
        result.append(level[0])
    return result


def signed_area(subpath):
    start, segs, _ = subpath
    pts = [start]
    cur = start
    for s in segs:
        if s[0] == "L":
            pts.append(s[1])
        else:
            pts.extend(curve_points(cur, s, 8))
        cur = s[-1]
    area = 0.0
    n = len(pts)
    for i in range(n):
        x1, y1 = pts[i]
        x2, y2 = pts[(i + 1) % n]
        area += x1 * y2 - x2 * y1
    return area * 0.5


def subpath_bbox(subpaths):
    xs, ys = [], []
    for start, segments, _ in subpaths:
        xs.append(start[0])
        ys.append(start[1])
        for segment in segments:
            for pt in segment[1:]:
                xs.append(pt[0])
                ys.append(pt[1])
    return (min(xs), min(ys), max(xs), max(ys))


def bboxes_disjoint(a, b, pad=0.5):
    return a[2] + pad < b[0] or b[2] + pad < a[0] or a[3] + pad < b[1] or b[3] + pad < a[1]


def bounds(layers):
    xs, ys = [], []
    for operation, subpaths in layers:
        if operation == "clear":
            continue
        for start, segments, _ in subpaths:
            current = start
            for segment in segments:
                for x, y in curve_points(current, segment, 16):
                    xs.append(x)
                    ys.append(y)
                current = segment[-1]
    return min(xs), min(ys), max(xs), max(ys)


def draw(elements, stroker, weight, stroke_scale, size):
    """The filled layers of a drawing at a weight, before it is scaled by `size`."""
    line = REGULAR_STROKE * weight * stroke_scale / size
    layers = []

    def add(operation, subpaths, joins=False):
        # Consecutive stroked layers merge (shared winding); consecutive non-overlapping fill/clear
        # layers also merge cleanly without changing compositing or splitting subsequent stroke runs.
        bbox = subpath_bbox(subpaths)
        if layers and layers[-1][0] == operation and layers[-1][2] == joins:
            prev_op, prev_sps, prev_joins, prev_bboxes = layers[-1]
            if joins or all(bboxes_disjoint(bbox, pb) for pb in prev_bboxes):
                prev_sps.extend(subpaths)
                prev_bboxes.append(bbox)
                return
        layers.append((operation, list(subpaths), joins, [bbox]))

    for kind, geom, subpaths, width, gap, filled in elements:
        if kind == "stroke":
            sw = line * width / REGULAR_STROKE
            analytic = stroke_analytic(geom, sw)
            if analytic is not None:
                add("fill", analytic, True)
            else:
                add("fill", [simplify_subpath(s) for s in stroker.stroke(subpaths, sw)], True)
        elif kind == "fill":
            outset = width + (line - REGULAR_STROKE) * FILL_GROWTH * 2
            analytic = fill_analytic(geom, outset)
            if analytic is not None:
                add("fill", analytic, False)
            elif outset > 0.02:
                stroked = [simplify_subpath(s) for s in stroker.stroke(subpaths, outset)]
                if len(subpaths) == 1 and subpaths[0][2] and len(stroked) == 2:
                    areas = [signed_area(c) for c in stroked]
                    orig_area = abs(signed_area(subpaths[0]))
                    outer = [c for c, a in zip(stroked, areas) if a < -orig_area]
                    if len(outer) == 1:
                        add("fill", outer, False)
                        continue
                add("fill", [simplify_subpath(s) for s in subpaths], False)
                add("fill", stroked, True)
            else:
                add("fill", [simplify_subpath(s) for s in subpaths], False)
        else:
            sw = line * width / REGULAR_STROKE + 2 * gap if width > 0 else 0.0
            if geom[0] in ("circle", "rect"):
                if filled:
                    add("clear", fill_analytic(geom, sw if sw > 0.02 else 0.0), False)
                elif sw > 0:
                    add("clear", stroke_analytic(geom, sw), True)
            else:
                if filled and sw > 0.02 and len(subpaths) == 1 and subpaths[0][2]:
                    stroked = [simplify_subpath(s) for s in stroker.stroke(subpaths, sw)]
                    if len(stroked) == 2:
                        areas = [signed_area(c) for c in stroked]
                        orig_area = abs(signed_area(subpaths[0]))
                        outer = [c for c, a in zip(stroked, areas) if a < -orig_area]
                        if len(outer) == 1:
                            add("clear", outer, False)
                            continue
                if filled:
                    add("clear", [simplify_subpath(s) for s in subpaths], False)
                if sw > 0:
                    add("clear", [simplify_subpath(s) for s in stroker.stroke(subpaths, sw)], True)
    return [(operation, subpaths) for operation, subpaths, _, _ in layers]


def read_symbol(path):
    try:
        root = xml.etree.ElementTree.parse(path).getroot()
    except xml.etree.ElementTree.ParseError as error:
        fail(f"{path.name}: {error}")
    elements = []
    for element in root:
        if element.tag in (SVG + "title", SVG + "desc"):
            continue
        kind = element.get("class")
        if kind not in ("stroke", "fill", "clear"):
            fail(f"{path.name}: an element needs the class stroke, fill or clear")
        tag = element.tag.removeprefix(SVG)
        width = float(element.get("stroke-width", root.get("stroke-width", "1.5") if kind != "fill" else "0"))
        filled = element.get("fill", "none") != "none"
        number = lambda name, default="0": float(element.get(name, default))
        if tag == "circle":
            geom = ("circle", (number("cx"), number("cy"), number("r")))
            subpaths = None
        elif tag == "rect":
            x, y, w, h, r = (number(name) for name in ("x", "y", "width", "height", "rx"))
            r = min(r, w / 2, h / 2)
            geom = ("rect", (x, y, w, h, r))
            subpaths = None
        elif tag == "path":
            geom = ("path", None)
            subpaths = parse_path(element.get("d", ""), path.name)
        else:
            fail(f"{path.name}: unsupported element <{tag}>")
        elements.append((kind, geom, subpaths, width, float(element.get("data-gap", "0")), filled))
    if not elements:
        fail(f"{path.name}: nothing is drawn")
    return elements


def path_data(subpaths, origin, unit):
    number = lambda value: f"{value:.4f}".rstrip("0").rstrip(".") if abs(value) >= 5e-5 else "0"
    # Outlines are y up from the alignment rect's bottom left.
    place = lambda point: f"{number((point[0] - origin[0]) * unit)} {number((origin[1] - point[1]) * unit)}"
    parts = []
    for start, segments, _ in subpaths:
        parts.append("M" + place(start))
        previous = place(start)
        for segment in segments:
            points = [place(point) for point in segment[1:]]
            if segment[0] == "L" and points[0] == previous:
                continue
            parts.append(segment[0] + " ".join(points))
            previous = points[-1]
        parts.append("Z")
    return "".join(parts)


def compile_symbol(path, stroker, active_weights):
    elements = read_symbol(path)
    variants = []
    for weight, factor in WEIGHTS.items():
        if weight not in active_weights:
            continue
        for scale, (size, stroke_scale) in SCALES.items():
            layers = draw(elements, stroker, factor, stroke_scale, size)
            left, top, right, bottom = bounds(layers)
            unit = size / UNITS_PER_POINT
            width, height = (right - left) * unit, (bottom - top) * unit
            variants.append({
                "weight": weight,
                "scale": scale,
                "contentSize": [round(width, 4), round(height, 4)],
                "alignmentRect": [0, 0, round(width, 4), round(height, 4)],
                # The drawing's center line lies on the middle of capital letters.
                "baselineOffset": round((bottom - CENTER) * unit - CAP_CENTER, 4),
                "layers": [
                    {
                        "operation": operation,
                        "fillRule": "nonZero",
                        "path": path_data(subpaths, (left, bottom), unit),
                    }
                    for operation, subpaths in layers
                ],
            })
    return {"name": path.stem, "variants": variants}


def write_symbols(names, output, active_weights):
    stroker = Stroker()
    for name in names:
        data = json.dumps(
            compile_symbol(SYMBOLS / f"{name}.svg", stroker, active_weights), separators=(",", ":")
        )
        target = output / f"{name}.json"
        if not target.is_file() or target.read_text() != data:
            target.write_text(data)


def dedup_archive(path):
    """Deduplicate identical glyph payloads in a UIRS v1 archive (100% ResourceArchive-compatible)."""
    data = path.read_bytes()
    header_struct = struct.Struct("<4sHHIIII")
    entry_struct = struct.Struct("<IIBBBBfII")
    if len(data) < header_struct.size:
        fail(f"{path}: truncated archive")
    magic, version, flags, count, table_offset, strings_offset, strings_size = header_struct.unpack_from(data, 0)
    if magic != b"UIRS" or version != 1:
        fail(f"{path}: unsupported archive header")
    strings = data[strings_offset:strings_offset + strings_size]
    data_offset = strings_offset + strings_size
    data_offset += (-data_offset) % 8
    seen = {}
    new_table = bytearray()
    new_data = bytearray()
    for index in range(count):
        noff, nlen, kind, wt, sc, pad, scale, poff, plen = entry_struct.unpack_from(
            data, table_offset + index * entry_struct.size
        )
        payload = data[poff:poff + plen]
        dedup_offset = seen.get(payload)
        if dedup_offset is None:
            dedup_offset = data_offset + len(new_data)
            seen[payload] = dedup_offset
            new_data += payload + b"\0" * ((-len(payload)) % 8)
        new_table += entry_struct.pack(noff, nlen, kind, wt, sc, pad, scale, dedup_offset, plen)
    header = header_struct.pack(magic, version, flags, count, table_offset, strings_offset, strings_size)
    padding = b"\0" * (data_offset - (len(header) + len(new_table) + len(strings)))
    result = bytes(header + new_table + strings + padding + new_data)
    if result != data:
        path.write_bytes(result)


def symbol_names():
    names = json.loads(MANIFEST.read_text())["symbols"]
    drawn = sorted(path.stem for path in SYMBOLS.glob("*.svg"))
    if names != drawn:
        difference = sorted(set(names) ^ set(drawn)) or "the order"
        fail(f"{MANIFEST.name} and Symbols/ disagree about {difference}")
    return names


def parse_weights(spec):
    if spec is None:
        return set(WEIGHTS)
    selected = {item.strip() for item in spec.split(",") if item.strip()}
    unknown = sorted(selected - set(WEIGHTS))
    if not selected or unknown:
        fail(f"invalid --weights {spec!r}")
    return selected


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--weights", help="comma-separated weights to compile (default: all nine)")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--output", type=pathlib.Path, help="directory to write <name>.json files to")
    group.add_argument("--dedup-archive", type=pathlib.Path, help="deduplicate identical payloads in a UIRS archive")
    group.add_argument("--list-inputs", action="store_true", help="print the SVG files, separated by semicolons")
    group.add_argument(
        "--check-manifest", nargs="+", type=pathlib.Path,
        help="fail when a symbol of these resource manifests is not drawn")
    arguments = parser.parse_args()
    if arguments.dedup_archive:
        dedup_archive(arguments.dedup_archive)
        return
    names = symbol_names()
    if arguments.list_inputs:
        sys.stdout.write(";".join(str(SYMBOLS / f"{name}.svg") for name in names))
        return
    if arguments.check_manifest:
        for manifest in arguments.check_manifest:
            missing = sorted(set(json.loads(manifest.read_text()).get("symbols", [])) - set(names))
            if missing:
                fail(f"{manifest} lists symbols that are not drawn: {', '.join(missing)}")
        return
    active_weights = parse_weights(arguments.weights)
    arguments.output.mkdir(parents=True, exist_ok=True)
    workers = min(8, os.cpu_count() or 1)
    batches = [names[index::workers * 2] for index in range(workers * 2)]
    with concurrent.futures.ProcessPoolExecutor(workers) as pool:
        for _ in pool.map(
            write_symbols, batches, [arguments.output] * len(batches), [active_weights] * len(batches)
        ):
            pass


if __name__ == "__main__":
    main()
