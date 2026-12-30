#!/usr/bin/env python3
"""Compile the SVG symbols of UiUi's Linux build into symbol outlines.

Every `Symbols/<name>.svg` is one drawing of a symbol at regular weight and medium scale. This
script draws it in nine weights and three scales, turns the strokes into filled outlines with
FreeType's stroker, and writes `<name>.json` in the format script/resources/build_resources.py
compiles.

A drawing is 24 units tall, 17 units to the point size, with its optical center on the line
y = 12, which sits at half the height of capital letters. The elements are path, circle and rect,
drawn in order:

    class="stroke"  a line whose width follows the weight; 1.5 units at regular
    class="fill"    a filled shape; its own stroke-width rounds the corners
    class="clear"   erases what is below: the shape when it is filled, and its line, which
                    follows the weight and is `data-gap` units wider on both sides

Usage:
    build_symbols.py --output <directory>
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


def fail(message):
    raise SystemExit(f"build_symbols.py: {message}")


# --- Paths: lists of subpaths, each (start, segments, closed), with segments ("L", p) or
# ("C", c1, c2, p).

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


def element_path(element, where):
    tag = element.tag.removeprefix(SVG)
    number = lambda name, default="0": float(element.get(name, default))
    if tag == "path":
        return parse_path(element.get("d", ""), where)
    if tag == "circle":
        x, y, r = number("cx"), number("cy"), number("r")
        return parse_path(f"M{x - r} {y}A{r} {r} 0 0 1 {x + r} {y}A{r} {r} 0 0 1 {x - r} {y}Z", where)
    if tag == "rect":
        x, y, w, h, r = (number(name) for name in ("x", "y", "width", "height", "rx"))
        r = min(r, w / 2, h / 2)
        return parse_path(
            f"M{x + r} {y}H{x + w - r}A{r} {r} 0 0 1 {x + w} {y + r}V{y + h - r}"
            f"A{r} {r} 0 0 1 {x + w - r} {y + h}H{x + r}A{r} {r} 0 0 1 {x} {y + h - r}"
            f"V{y + r}A{r} {r} 0 0 1 {x + r} {y}Z", where)
    return fail(f"{where}: unsupported element <{tag}>")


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

def curve_points(start, segment):
    """Points along a segment, for its bounds."""
    controls = [start, *segment[1:]]
    if len(controls) == 2:
        return [segment[1]]
    result = []
    for index in range(1, 9):
        t = index / 8
        level = controls
        while len(level) > 1:
            level = [tuple(a + (b - a) * t for a, b in zip(p, q)) for p, q in zip(level, level[1:])]
        result.append(level[0])
    return result


def bounds(layers):
    xs, ys = [], []
    for operation, subpaths in layers:
        if operation == "clear":
            continue
        for start, segments, _ in subpaths:
            current = start
            for segment in segments:
                for x, y in curve_points(current, segment):
                    xs.append(x)
                    ys.append(y)
                current = segment[-1]
    return min(xs), min(ys), max(xs), max(ys)


def draw(elements, stroker, weight, stroke_scale, size):
    """The filled layers of a drawing at a weight, before it is scaled by `size`."""
    line = REGULAR_STROKE * weight * stroke_scale / size
    layers = []

    def add(operation, subpaths, joins=False):
        # Lines next to each other are one layer; every other shape is its own.
        if joins and layers and layers[-1][0] == operation and layers[-1][2]:
            layers[-1][1].extend(subpaths)
        else:
            layers.append((operation, list(subpaths), joins))

    for kind, subpaths, width, gap, filled in elements:
        if kind == "stroke":
            add("fill", stroker.stroke(subpaths, line * width / REGULAR_STROKE), True)
        elif kind == "fill":
            add("fill", subpaths)
            outset = width + (line - REGULAR_STROKE) * FILL_GROWTH * 2
            if outset > 0.02:
                add("fill", stroker.stroke(subpaths, outset), True)
        else:
            if filled:
                add("clear", subpaths)
            if width > 0:
                add("clear", stroker.stroke(subpaths, line * width / REGULAR_STROKE + 2 * gap), True)
    return [(operation, subpaths) for operation, subpaths, _ in layers]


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
        width = float(element.get("stroke-width", root.get("stroke-width", "1.5") if kind != "fill" else "0"))
        filled = element.get("fill", "none") != "none"
        elements.append((
            kind, element_path(element, path.name), width, float(element.get("data-gap", "0")), filled))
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


def compile_symbol(path, stroker):
    elements = read_symbol(path)
    variants = []
    for weight, factor in WEIGHTS.items():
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


def write_symbols(names, output):
    stroker = Stroker()
    for name in names:
        data = json.dumps(compile_symbol(SYMBOLS / f"{name}.svg", stroker), separators=(",", ":"))
        target = output / f"{name}.json"
        if not target.is_file() or target.read_text() != data:
            target.write_text(data)


def symbol_names():
    names = json.loads(MANIFEST.read_text())["symbols"]
    drawn = sorted(path.stem for path in SYMBOLS.glob("*.svg"))
    if names != drawn:
        difference = sorted(set(names) ^ set(drawn)) or "the order"
        fail(f"{MANIFEST.name} and Symbols/ disagree about {difference}")
    return names


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--output", type=pathlib.Path, help="directory to write <name>.json files to")
    group.add_argument("--list-inputs", action="store_true", help="print the SVG files, separated by semicolons")
    group.add_argument(
        "--check-manifest", nargs="+", type=pathlib.Path,
        help="fail when a symbol of these resource manifests is not drawn")
    arguments = parser.parse_args()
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
    arguments.output.mkdir(parents=True, exist_ok=True)
    workers = min(8, os.cpu_count() or 1)
    batches = [names[index::workers * 2] for index in range(workers * 2)]
    with concurrent.futures.ProcessPoolExecutor(workers) as pool:
        for _ in pool.map(write_symbols, batches, [arguments.output] * len(batches)):
            pass


if __name__ == "__main__":
    main()
