"""Builds assets/ from the website's own fonts, icons and art, so the app uses exactly the same shapes.

    python tools/make_ui_assets.py path/to/compAInion-web

Needs: fonttools brotli skia-pathops uharfbuzz pillow
"""
import glob, json, re, struct, subprocess, sys
from pathlib import Path

import pathops, uharfbuzz as hb
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.svgLib.path import parse_path
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer
from PIL import Image

web = Path(sys.argv[1])
out = Path(__file__).resolve().parent.parent / "assets"
fonts = {}
for file in glob.glob(str(web / ".next/static/media/*.woff2")):
    font = TTFont(file)
    fonts.setdefault(font["name"].getDebugName(4), []).append((file, len(font.getGlyphOrder()), font.getBestCmap()))

def pick(name, code):
    # The site splits a font by script. The main file is the one with the most characters of those that have this one.
    return max((n, f) for f, n, cmap in fonts[name] if code in cmap)[1]

def tabular(font):
    """Equal-width digits get their own code points (U+E100 on), as the site switches them on for numbers."""
    swaps = {}
    if "GSUB" in font:
        table = font["GSUB"].table
        for record in table.FeatureList.FeatureRecord:
            if record.FeatureTag != "tnum": continue
            for i in record.Feature.LookupListIndex:
                for sub in table.LookupList.Lookup[i].SubTable:
                    sub = getattr(sub, "ExtSubTable", sub)
                    swaps.update(getattr(sub, "mapping", {}))
    cmap = font.getBestCmap()
    for i, ch in enumerate("0123456789.:-+%,"):
        base = cmap.get(ord(ch))
        if not base: continue
        for t in font["cmap"].tables:
            if t.isUnicode(): t.cmap[0xE100 + i] = swaps.get(base, base)
    return len(swaps)

kern = []
def save(name, font):
    font.flavor = None
    path = out / "fonts" / f"{name}.ttf"
    font.save(path)
    return path

def kerning(path):
    """Kerning between every pair of printable ASCII characters, as the browser's text shaper gives it."""
    face = hb.Face(hb.Blob.from_file_path(str(path)))
    font = hb.Font(face)
    def width(text):
        buf = hb.Buffer(); buf.add_str(text); buf.guess_segment_properties()
        hb.shape(font, buf, {"liga": False, "calt": False, "clig": False})
        return sum(p.x_advance for p in buf.glyph_positions)
    single = [width(chr(c)) for c in range(32, 127)]
    return [width(chr(a) + chr(b)) - single[a - 32] - single[b - 32] for a in range(32, 127) for b in range(32, 127)]

for name, weight in (("Geist-Regular", 400), ("Geist-Medium", 500), ("Geist-SemiBold", 600)):
    font = instancer.instantiateVariableFont(TTFont(pick("Geist Regular", 0x2019)), {"wght": weight})
    print(name, "tabular glyphs:", tabular(font))
    path = save(name, font)
    kern += kerning(path)
    save(name + "-Ext", instancer.instantiateVariableFont(TTFont(pick("Geist Regular", 0x159)), {"wght": weight}))
kern += kerning(save("InstrumentSerif-Italic", TTFont(pick("Instrument Serif Italic", 0x2019))))
(out / "fonts" / "kerning.bin").write_bytes(struct.pack(f"<{len(kern)}h", *kern))

# --- Icons: the site's outlines, turned into filled glyphs --------------------------------------
ICONS = """arrow-up-right check chevron-down search x copy folder-open gauge layout-dashboard minus panel-right power rotate-ccw save
settings square square-stack trash-2 arrow-up mic mic-off monitor-speaker volume-2 volume-x box chevrons-left chevrons-right circle-dot
eclipse layers pause play repeat scan-face step-back step-forward sun-medium plus triangle-alert app-window circle-check info keyboard
key-round palette plug shield-check smile audio-lines eye eye-off maximize-2 skip-forward""".split()
FILLED = ["play", "pause", "square", "skip-forward"]
script = "Promise.all(process.argv.slice(1).map(async n=>[n,(await import(`file:///%s/node_modules/lucide-react/dist/esm/icons/${n}.js`)).__iconNode])).then(r=>console.log(JSON.stringify(r)))" % web.as_posix().replace(" ", "%20")
LATER = ["arrow-left", "clipboard-paste", "circle-user-round"] # At the end, so the others keep their code points.
nodes = json.loads(subprocess.run(["node", "--input-type=module", "-e", script, "--", *ICONS, *LATER], capture_output=True, text=True, check=True).stdout)
assert len(nodes) == len(ICONS) + len(LATER)

def shape(tag, a):
    path = pathops.Path(); pen = path.getPen()
    num = lambda k, d=0: float(a.get(k, d))
    if tag == "path": parse_path(a["d"], pen)
    elif tag == "line": pen.moveTo((num("x1"), num("y1"))); pen.lineTo((num("x2"), num("y2"))); pen.endPath()
    elif tag in ("polyline", "polygon"):
        v = [float(n) for n in re.split(r"[\s,]+", a["points"].strip())]; pts = list(zip(v[::2], v[1::2]))
        pen.moveTo(pts[0]); [pen.lineTo(p) for p in pts[1:]]; pen.closePath() if tag == "polygon" else pen.endPath()
    elif tag == "circle" or tag == "ellipse":
        r = num("r"); parse_path(f"M{num('cx') - r} {num('cy')}a{r} {r} 0 1 0 {2 * r} 0a{r} {r} 0 1 0 {-2 * r} 0Z", pen)
    elif tag == "rect":
        x, y, w, h = num("x"), num("y"), num("width"), num("height"); r = min(num("rx", a.get("ry", 0)), w / 2, h / 2)
        parse_path(f"M{x + r} {y}h{w - 2 * r}a{r} {r} 0 0 1 {r} {r}v{h - 2 * r}a{r} {r} 0 0 1 {-r} {r}h{-(w - 2 * r)}a{r} {r} 0 0 1 {-r} {-r}v{-(h - 2 * r)}a{r} {r} 0 0 1 {r} {-r}Z", pen)
    else: raise SystemExit(f"Unknown shape {tag}")
    return path

def merged(parts, minus=()):
    path = None
    for part in parts:
        part.convertConicsToQuads(0.005)
        part.simplify(fix_winding=True)
        part.convertConicsToQuads(0.005)
        path = part if path is None else pathops.op(path, part, pathops.PathOp.UNION, fix_winding=True)
    for part in minus:
        part.convertConicsToQuads(0.005)
        path = pathops.op(path, part, pathops.PathOp.DIFFERENCE, fix_winding=True)
    return path

def outlined(parts, fill=False, width=2.0):
    pieces = []
    for tag, a in parts:
        line = shape(tag, a); line.stroke(width, pathops.LineCap.ROUND_CAP, pathops.LineJoin.ROUND_JOIN, 4)
        pieces.append(line)
        if fill: pieces.append(shape(tag, a))
    return merged(pieces)

def solid(d, minus=()):
    return merged([shape("path", {"d": d})], [shape("rect", a) for a in minus])

glyphs, order, cmap, names = {}, [".notdef"], {}, []
def add(name, path, box=24.0):
    scale = 1000 / box
    pen = TTGlyphPen(None); quad = Cu2QuPen(pen, 0.6, reverse_direction=True)
    from fontTools.pens.transformPen import TransformPen
    path.draw(TransformPen(quad, (scale, 0, 0, -scale, 0, 1000)))
    glyph = "i" + re.sub(r"\W", "_", name)
    glyphs[glyph] = pen.glyph(); order.append(glyph); cmap[0xE000 + len(names)] = glyph; names.append(name)

for name, parts in nodes[:len(ICONS)]: add(name, outlined(parts))
for name in FILLED: add(name + "-fill", outlined(dict(nodes)[name], True))
eye = {"y": 8.6, "width": 2.5, "height": 6, "rx": 1.25}
add("logo", solid("M12 1.5a10.5 10.5 0 1 1-4.7 19.9L2 22.5l1.2-5A10.5 10.5 0 0 1 12 1.5Z", [{"x": 7.6, **eye}, {"x": 13.9, **eye}]))
add("folder-back", solid("M4 13a5 5 0 015-5h10c4 0 4 5 8 5h16a5 5 0 015 5v21a5 5 0 01-5 5H9a5 5 0 01-5-5Z"), 52)
add("folder-front", solid("M3 25a4 4 0 014-4h13c4 0 4-3 8-3h17a4 4 0 014 4l-1.6 17a6 6 0 01-6 5H10.6a6 6 0 01-6-5Z"), 52)
for name, parts in nodes[len(ICONS):]: add(name, outlined(parts))
glyphs[".notdef"] = TTGlyphPen(None).glyph()
fb = FontBuilder(1000, isTTF=True)
fb.setupGlyphOrder(order); fb.setupCharacterMap(cmap); fb.setupGlyf(glyphs)
fb.setupHorizontalMetrics({g: (1000, glyphs[g].xMin if glyphs[g].numberOfContours else 0) for g in order})
fb.setupHorizontalHeader(ascent=1000, descent=0); fb.setupNameTable({"familyName": "compAInion Icons", "styleName": "Regular"})
fb.setupOS2(sTypoAscender=1000, sTypoDescender=0, usWinAscent=1000, usWinDescent=0); fb.setupPost()
fb.save(out / "fonts" / "Icons.ttf")
enum = lambda n: "".join(p.capitalize() for p in n.split("-"))
header = "// Written by tools/make_ui_assets.py from the website's icons (Lucide, ISC license).\n#pragma once\n\nnamespace ui {\n\nenum class Icon : unsigned short {\n    None = 0,\n"
header += "".join(f"    {enum(n)} = 0x{0xE000 + i:X},\n" for i, n in enumerate(names)) + "};\n\n} // namespace ui\n"
(out.parent / "src" / "ui" / "icons.hpp").write_text(header)

# --- Art ----------------------------------------------------------------------------------------
Image.open(web / "public/art/hills.webp").convert("RGB").save(out / "art/hills.png", optimize=True)
Image.open(web / "public/art/cissia.webp").convert("RGBA").save(out / "art/cissia.png", optimize=True)
for f in ("hills.png", "cissia.png"): print(f, Image.open(out / "art" / f).size)
print(len(names), "icons")
