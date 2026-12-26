#!/usr/bin/env python3
"""Writes every "Sunrise bar" product logo, into this repository and a Chromium checkout.

    python3 scripts/chromium/app-icon.py --fork /data/chromium-160/src
    python3 scripts/chromium/source-layout.py --fork /data/chromium-160/src export

The art is app-icon/icon-main.svg (48 px and up) and app-icon/icon-small.svg (below).
Each image keeps the size and PNG colour type (palette or RGBA) of the file it replaces;
.ico files keep their list of entries. Needs only python3: the renderer below
reads the few SVG shapes the artwork uses (rect, circle, vertical gradients).
"""
import argparse
import functools
import os
import re
import struct
import sys
import xml.etree.ElementTree as ET
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ART = os.path.join(HERE, "app-icon")
MAIN_FROM = 48  # the small art is used for every size below this
NS = "{http://www.w3.org/2000/svg}"


# --- rendering ------------------------------------------------------------------------------

def rgb(text):
    text = text.lstrip("#")
    if len(text) == 3:
        text = "".join(c * 2 for c in text)
    return tuple(int(text[i:i + 2], 16) for i in (0, 2, 4))


def rounded_rect(x, y, w, h, r):
    def distance(px, py):
        qx = abs(px - x - w / 2) - (w / 2 - r)
        qy = abs(py - y - h / 2) - (h / 2 - r)
        return (max(qx, 0) ** 2 + max(qy, 0) ** 2) ** 0.5 + min(max(qx, qy), 0) - r
    return distance, (x, y, x + w, y + h)


def circle(cx, cy, r, bottom=None):
    """A circle, optionally cut off below the line y = bottom."""
    def distance(px, py):
        d = ((px - cx) ** 2 + (py - cy) ** 2) ** 0.5 - r
        return d if bottom is None else max(d, py - bottom)
    return distance, (cx - r, cy - r, cx + r, cy + r if bottom is None else bottom)


def load_art(name, scale=1.0, dx=0.0, dy=0.0):
    """[(shape, paint)] in the SVG's 1024 unit square, then scaled and moved; paint(y) is the
    colour."""
    root = ET.parse(os.path.join(ART, name)).getroot()
    gradients = {}
    for g in root.iter(NS + "linearGradient"):
        first, last = [rgb(s.get("stop-color")) for s in g.findall(NS + "stop")]
        gradients[g.get("id")] = (first, last)
    layers = []
    for el in root:
        a = el.get
        if el.tag == NS + "rect":
            x, y, w, h, r = (float(a(k)) * scale for k in ("x", "y", "width", "height", "rx"))
            shape = rounded_rect(x + dx, y + dy, w, h, r)
        elif el.tag == NS + "circle":
            x, y, r = (float(a(k)) * scale for k in ("cx", "cy", "r"))
            shape = circle(x + dx, y + dy, r)
        else:
            continue
        fill = a("fill")
        if fill.startswith("url(#"):
            first, last = gradients[fill[5:-1]]
            top, bottom = shape[1][1], shape[1][3]

            def paint(y, first=first, last=last, top=top, bottom=bottom):
                t = min(1.0, max(0.0, (y - top) / (bottom - top)))
                return tuple(p + (q - p) * t for p, q in zip(first, last))
        else:
            colour = rgb(fill)

            def paint(y, colour=colour):
                return colour
        layers.append((shape, paint))
    return layers


def rasterise(layers, size, units):
    """RGBA bytes (not premultiplied) of a size x size picture of a units x units drawing.
    A shape whose paint is None cuts a transparent hole."""
    canvas = [0.0] * (size * size * 4)  # premultiplied, 0..255 colour and 0..1 alpha
    step = units / size
    half = step * 0.7072
    n = 8
    offsets = [(i + 0.5) / n * step for i in range(n)]
    for (distance, (x0, y0, x1, y1)), paint in layers:
        for row in range(max(0, int(y0 / step)), min(size, int(y1 / step) + 1)):
            cy = (row + 0.5) * step
            colour = paint(cy) if paint else None
            for col in range(max(0, int(x0 / step)), min(size, int(x1 / step) + 1)):
                d = distance((col + 0.5) * step, cy)
                if d >= half:
                    continue
                if d <= -half:
                    a = 1.0
                else:
                    a = sum(distance(col * step + ox, row * step + oy) <= 0
                            for oy in offsets for ox in offsets) / (n * n)
                    if not a:
                        continue
                i = (row * size + col) * 4
                over = (*colour, 1.0) if colour else (0.0, 0.0, 0.0, 0.0)
                for c in range(4):
                    canvas[i + c] = over[c] * a + canvas[i + c] * (1 - a)
    out = bytearray(size * size * 4)
    for i in range(0, len(out), 4):
        a = canvas[i + 3]
        if a:
            for c in range(3):
                out[i + c] = min(255, int(canvas[i + c] / a + 0.5))
            out[i + 3] = int(a * 255 + 0.5)
    return bytes(out)


@functools.lru_cache(maxsize=None)
def icon(size):
    return rasterise(load_art("icon-main.svg" if size >= MAIN_FROM else "icon-small.svg"),
                     size, 1024.0)


def webstore(size):
    """The Web Store icon: a shopping bag with the mark on it (drawn on 512 units)."""
    side = 272
    art = "icon-main.svg" if size * side / 512 >= MAIN_FROM else "icon-small.svg"
    bag = [(rounded_rect(22, 55, 468, 413, 24), lambda y: rgb("#eeeeee")),
           (rounded_rect(182, 97, 150, 46, 23), None)]  # the bag's handle hole
    return rasterise(bag + load_art(art, side / 1024, (512 - side) / 2, 180), size, 512.0)


# The one-colour glyph: a dome (half sun) over the bar, with a gap so both read without colour.
# (centre x, dome base y, dome radius), (bar x, y, width, height, corner radius)
GLYPH_24 = ((12, 12, 7), (2, 14, 20, 5, 2.5))
GLYPH_16 = ((8, 8, 5), (1, 10, 14, 3, 1.5))


def glyph(size, colour, geometry=GLYPH_24, units=24.0):
    (cx, base, r), bar = geometry
    paint = lambda y: colour
    return rasterise([(circle(cx, base, r, base), paint), (rounded_rect(*bar), paint)], size, units)


def glyph_path(geometry=GLYPH_24):
    (cx, base, r), (x, y, w, h, c) = geometry
    return (f"M{cx - r} {base}a{r} {r} 0 0 1 {2 * r} 0Z"
            f"M{x + c} {y}h{w - 2 * c}a{c} {c} 0 0 1 0 {h}h{-(w - 2 * c)}a{c} {c} 0 0 1 0 {-h}Z")


# --- image files ----------------------------------------------------------------------------

def chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data
            + struct.pack(">I", zlib.crc32(kind + data)))


def quantise(pixels, limit=256):
    """Median cut: ([rgba, ...], [index per pixel])."""
    counts = {}
    for p in pixels:
        counts[p] = counts.get(p, 0) + 1
    boxes = [list(counts)]

    def spread(box):
        # (how much splitting the box is worth, its widest channel)
        width, channel = max((max(p[c] for p in box) - min(p[c] for p in box), c)
                             for c in range(4))
        return width * sum(counts[p] for p in box) ** 0.5, channel

    spreads = [spread(boxes[0])]
    while len(boxes) < limit:
        at = max(range(len(boxes)), key=lambda i: spreads[i][0])
        worth, channel = spreads[at]
        if not worth:
            break
        box = sorted(boxes[at], key=lambda p: p[channel])
        total, seen, cut = sum(counts[p] for p in box), 0, 1
        for cut, p in enumerate(box, 1):
            seen += counts[p]
            if seen * 2 >= total:
                break
        cut = min(cut, len(box) - 1)
        boxes[at:at + 1] = [box[:cut], box[cut:]]
        spreads[at:at + 1] = [spread(box[:cut]), spread(box[cut:])]
    palette, lookup = [], {}
    for index, box in enumerate(boxes):
        weight = sum(counts[p] for p in box)
        palette.append(tuple((sum(p[c] * counts[p] for p in box) + weight // 2) // weight
                             for c in range(4)))
        for p in box:
            lookup[p] = index
    return palette, [lookup[p] for p in pixels]


def png(width, height, rgba, palette=False):
    head = struct.pack(">IIBBBBB", width, height, 8, 3 if palette else 6, 0, 0, 0)
    extra = b""
    if palette:
        colours, indexes = quantise([rgba[i:i + 4] for i in range(0, len(rgba), 4)])
        extra = (chunk(b"PLTE", b"".join(bytes(c[:3]) for c in colours))
                 + chunk(b"tRNS", bytes(c[3] for c in colours)))
        rows = bytes(indexes)
        stride = width
    else:
        rows = rgba
        stride = width * 4
    raw = b"".join(b"\0" + rows[y * stride:(y + 1) * stride] for y in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + extra
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def placed(width, height, side, left, top, picture):
    """A transparent width x height canvas with the side x side picture at (left, top)."""
    out = bytearray(width * height * 4)
    for y in range(side):
        at = ((top + y) * width + left) * 4
        out[at:at + side * 4] = picture[y * side * 4:(y + 1) * side * 4]
    return bytes(out)


def xpm(size, name):
    rgba = icon(size)
    pixels = [tuple(rgba[i:i + 3]) if rgba[i + 3] >= 128 else None
              for i in range(0, len(rgba), 4)]
    opaque = [p + (255,) for p in pixels if p]
    palette, indexes = quantise([bytes(p) for p in opaque], 90)
    chars = ".+@#$%&*=-;>,')!~{]^/(_:<[}|1234567890abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
    keys = iter(indexes)
    cells = [chars[next(keys)] if p else " " for p in pixels]
    lines = [f'"{size} {size} {len(palette) + 1} 1",', '" \tc None",']
    lines += [f'"{chars[i]}\tc #{c[0]:02X}{c[1]:02X}{c[2]:02X}",' for i, c in enumerate(palette)]
    lines += ['"' + "".join(cells[y * size:(y + 1) * size]) + '",' for y in range(size)]
    lines[-1] = lines[-1][:-1] + "};"
    return (f"/* XPM */\nstatic char * {name}[] = {{\n" + "\n".join(lines) + "\n").encode()


def ico_image(width, rgba, as_png):
    if as_png:
        return png(width, width, rgba)
    xor = bytearray()
    mask = bytearray()
    for y in range(width - 1, -1, -1):
        bits = bytearray((width + 31) // 32 * 4)
        for x in range(width):
            r, g, b, a = rgba[(y * width + x) * 4:(y * width + x) * 4 + 4]
            xor += bytes((b, g, r, a))
            if not a:
                bits[x // 8] |= 0x80 >> (x % 8)
        mask += bits
    head = struct.pack("<IiiHHIIiiII", 40, width, width * 2, 1, 32, 0,
                       len(xor) + len(mask), 0, 0, 0, 0)
    return head + bytes(xor) + bytes(mask)


def ico(old):
    count = struct.unpack("<H", old[4:6])[0]
    entries, blobs = [], []
    offset = 6 + 16 * count
    for i in range(count):
        w, h, colours, reserved, planes, bpp, _, at = struct.unpack(
            "<BBBBHHII", old[6 + 16 * i:22 + 16 * i])
        if bpp != 32 or w != h:
            raise SystemExit("unexpected .ico entry")
        width = w or 256
        blob = ico_image(width, icon(width), old[at:at + 4] == b"\x89PNG")
        entries.append(struct.pack("<BBBBHHII", w, h, colours, reserved, planes, bpp,
                                   len(blob), offset))
        offset += len(blob)
        blobs.append(blob)
    return old[:6] + b"".join(entries + blobs)


def argb(size):
    """The "ARGB" icon data macOS uses at 16 and 32 px: four run-length coded colour planes."""
    rgba = icon(size)
    out = bytearray(b"ARGB")
    for channel in (3, 0, 1, 2):
        plane = rgba[channel::4]
        plain, at = bytearray(), 0

        def flush():
            for i in range(0, len(plain), 128):
                out.extend(bytes((len(plain[i:i + 128]) - 1,)) + plain[i:i + 128])
            plain.clear()

        while at < len(plane):
            run = 1
            while run < 130 and plane[at:at + 1] == plane[at + run:at + run + 1]:
                run += 1
            if run >= 3:
                flush()
                out += bytes((run + 125, plane[at]))
            else:
                plain += plane[at:at + run]
            at += run
        flush()
    return bytes(out)


# The entries Apple's iconutil writes. The older "icp4" and "icp5" PNG entries for 16 and 32 px
# are not shown properly for an app bundle.
ICNS = ((b"ic04", 16), (b"ic11", 32), (b"ic05", 32), (b"ic12", 64), (b"ic07", 128),
        (b"ic13", 256), (b"ic08", 256), (b"ic14", 512), (b"ic09", 512), (b"ic10", 1024))


def icns():
    body = b""
    for kind, size in ICNS:
        data = argb(size) if kind in (b"ic04", b"ic05") else png(size, size, icon(size))
        body += kind + struct.pack(">I", len(data) + 8) + data
    return b"icns" + struct.pack(">I", len(body) + 8) + body


# --- the files ------------------------------------------------------------------------------

THEME = "chrome/app/theme/"
RES = "components/resources/"

# Square PNGs that show the whole icon.
SQUARE = (
    [THEME + f"chromium/product_logo_{s}.png" for s in (16, 24, 48, 64, 128, 256)]
    + [THEME + f"chromium/linux/product_logo_{s}.png" for s in (24, 48, 64, 128, 256)]
    + [THEME + f"default_{p}_percent/chromium/{n}"
       for p in (100, 200) for n in ("product_logo_16.png", "product_logo_32.png")]
    + [THEME + f"default_100_percent/chromium/linux/product_logo_{s}.png" for s in (16, 32)]
    + [RES + f"default_{p}_percent/chromium/favicon_product.png" for p in (100, 200)]
)
# Logos that had the Chromium wordmark beside them: the mark alone, at the right-hand end.
WIDE = (
    [THEME + f"default_{p}_percent/chromium/product_logo_name_22{v}.png"
     for p in (100, 200) for v in ("", "_white")]
    + [RES + f"default_{p}_percent/chromium/product_logo{v}.png"
       for p in (100, 200) for v in ("", "_white")]
)
# The Web Store icon, which carried the Chromium logo (new tab page shortcut, app lists).
WEBSTORE = [THEME + f"default_{p}_percent/chromium/webstore_icon{n}.png"
            for p in (100, 200) for n in ("", "_16", "_32")]
NTP_FAVICON = [THEME + f"default_{p}_percent/common/favicon_ntp.png" for p in (100, 200)]
# Windows tiles: the mark in the middle of a larger transparent square.
TILES = {THEME + "chromium/win/tiles/Logo.png": 0.46, THEME + "chromium/win/tiles/SmallLogo.png": 0.75}
SVG_LOGOS = [THEME + "chromium/product_logo.svg", THEME + "chromium/product_logo_animation.svg"]
MONO_ICONS = [
    "components/vector_icons/chromium/product.icon",
    "chrome/app/vector_icons/chrome_product.icon",
    "components/omnibox/browser/vector_icons/chrome_product.icon",
    "ui/message_center/vector_icons/chrome_product.icon",
]
COLOUR_ICON = "components/vector_icons/chromium/product_refresh.icon"
ICONSETS = [
    "ui/webui/resources/cr_elements/icons.html.ts",
    "chrome/browser/resources/settings/icons.html.ts",
]


def png_info(data):
    width, height, _, colour_type = struct.unpack(">IIBB", data[16:26])
    return width, height, colour_type == 3


def vector_icon(old, body):
    header = old.split("CANVAS_DIMENSIONS")[0]
    return header + body


def canvas_of(old):
    sizes = [int(s) for s in re.findall(r"CANVAS_DIMENSIONS, (\d+)", old)]
    if len(sizes) != 1:
        raise SystemExit("expected one canvas in a vector icon")
    return sizes[0]


def mono_body(size):
    (cx, base, r), (x, y, w, h, c) = {16: GLYPH_16, 24: GLYPH_24}[size]
    return (f"CANVAS_DIMENSIONS, {size},\n"
            f"MOVE_TO, {cx - r}, {base},\n"
            f"ARC_TO, {r}, {r}, 0, 0, 1, {cx + r}, {base},\n"
            "CLOSE,\n"
            f"ROUND_RECT, {x}, {y}, {w}, {h}, {c}\n")


# The small art on a 24 unit canvas, in flat colours (vector icons have no gradients).
COLOUR_BODY = """CANVAS_DIMENSIONS, 24,
PATH_COLOR_ARGB, 0xFF, 0x4A, 0x2C, 0xA2,
ROUND_RECT, 0.75, 0.75, 22.5, 22.5, 4.875,
NEW_PATH,
PATH_COLOR_ARGB, 0xFF, 0xFF, 0x9E, 0x50,
CIRCLE, 12, 11.25, 6.375,
NEW_PATH,
PATH_COLOR_ARGB, 0xFF, 0xFF, 0xFF, 0xFF,
ROUND_RECT, 3.75, 13.5, 16.5, 4.5, 2.25
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--fork", required=True, help="the Chromium checkout (.../src)")
    fork = parser.parse_args().fork

    def put(path, data):
        try:
            with open(path, "rb") as f:
                if f.read() == data:
                    return
        except FileNotFoundError:
            pass
        with open(path, "wb") as f:
            f.write(data)
        print("wrote", path)

    def old(rel):
        with open(os.path.join(fork, rel), "rb") as f:
            return f.read()

    def new(rel, data):
        put(os.path.join(fork, rel), data)

    put(os.path.join(HERE, "cloudchromium-icon.png"), png(512, 512, icon(512)))

    for rel in SQUARE:
        width, height, palette = png_info(old(rel))
        assert width == height, rel
        new(rel, png(width, height, icon(width), palette))
    for rel in WEBSTORE:
        width, height, palette = png_info(old(rel))
        new(rel, png(width, height, webstore(width), palette))
    for rel in WIDE:
        width, height, palette = png_info(old(rel))
        new(rel, png(width, height,
                     placed(width, height, height, width - height, 0, icon(height)), palette))
    for rel, share in TILES.items():
        width, height, palette = png_info(old(rel))
        side = round(width * share)
        at = (width - side) // 2
        new(rel, png(width, height, placed(width, height, side, at, at, icon(side)), palette))

    # macOS menu bar template image: one colour, the shape is the alpha channel.
    rel = THEME + "chromium/product_logo_22_mono.png"
    width, height, palette = png_info(old(rel))
    new(rel, png(width, height, glyph(width, (0x22, 0x22, 0x22)), palette))

    # The new tab page's tab icon, in the grey of the other built-in page icons.
    for rel in NTP_FAVICON:
        width, height, palette = png_info(old(rel))
        new(rel, png(width, height, glyph(width, (0x3C, 0x40, 0x43), GLYPH_16, 16.0), palette))

    rel = THEME + "chromium/linux/product_logo_32.xpm"
    new(rel, xpm(32, "linux_icon_chromium_32_xpm"))
    rel = THEME + "chromium/win/chromium.ico"
    new(rel, ico(old(rel)))
    rel = THEME + "chromium/mac/app.icns"
    new(rel, icns())

    with open(os.path.join(ART, "icon-main.svg"), "rb") as f:
        svg = f.read().rstrip(b"\n") + b"\n"
    for rel in SVG_LOGOS:
        new(rel, svg)

    # The white mark in dark-mode page toolbars.
    new("ui/webui/resources/images/chrome_logo_dark.svg",
        ('<svg width="24" height="24" viewBox="0 0 24 24" fill="#fff" '
         f'xmlns="http://www.w3.org/2000/svg"><path d="{glyph_path()}"/></svg>\n').encode())
    # The address box suggestion icon (used as a mask).
    new("ui/webui/resources/cr_components/searchbox/icons/chrome_product_cr23.svg",
        ('<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">'
         f'<path d="{glyph_path(GLYPH_16)}"/></svg>').encode())

    for rel in MONO_ICONS:
        text = old(rel).decode()
        new(rel, vector_icon(text, mono_body(canvas_of(text))).encode())
    new(COLOUR_ICON, vector_icon(old(COLOUR_ICON).decode(), COLOUR_BODY).encode())

    symbol = f'<g id="chrome-product" viewBox="0 0 24 24"><path d="{glyph_path()}"></path></g>'
    for rel in ICONSETS:
        text, count = re.subn(r'<g id="chrome-product"[^>]*>.*?</g>', symbol,
                              old(rel).decode(), flags=re.S)
        if not count:
            raise SystemExit(f"no chrome-product symbol in {rel}")
        new(rel, text.encode())


if __name__ == "__main__":
    sys.exit(main())
