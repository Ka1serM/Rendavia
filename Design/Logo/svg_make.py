import json, os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from svg_fit import fit_loop, path_d, num as f

src, out = sys.argv[1], sys.argv[2]
mark = len(sys.argv) > 3 and sys.argv[3] == "mark"
data = json.load(open(src))


def path_of(part):
    return "".join(path_d(fit_loop(l)) for l in data[part]["loops"])


R = path_of("body")
D = path_of("dot")
b, dt = data["body"], data["dot"]
T = 56.0
X0 = (64 - T) / 2
RX = 13.0
PAD = 2.3

if mark:
    xs = [x for loop in b["loops"] for x, _ in loop]
    ys = [y for loop in b["loops"] for _, y in loop]
    box = (min(xs) - PAD, min(ys) - PAD, max(xs) - min(xs) + 2 * PAD, max(ys) - min(ys) + 2 * PAD)
else:
    box = (0, 0, 64, 64)

def use(ref, **attrs):
    extra = "".join(f' {k.replace("_", "-")}="{v}"' for k, v in attrs.items())
    return f'<use href="#{ref}" xlink:href="#{ref}"{extra}/>'


def soft_shadow(ref, dy, colour, opacity, spread, steps):
    layer = f(1 - (1 - opacity) ** (1 / steps))
    widths = [2 * spread * (i + 0.5) / steps for i in range(steps)]
    layers = "".join(use(ref, stroke_width=f(w), opacity=layer) for w in widths)
    return f'<g transform="translate(0 {f(dy)})" fill="{colour}" stroke="{colour}" stroke-linejoin="round">{layers}</g>'


def glyph_shadow(ref, dy, colour, opacity, spread, steps):
    return "" if mark else f"\n  {soft_shadow(ref, dy, colour, opacity, spread, steps)}"


tile_defs = "" if mark else f'''    <rect id="tile-shape" width="{f(T)}" height="{f(T)}" x="{f(X0)}" y="{f(X0)}" rx="{f(RX)}"/>
    <linearGradient id="tile" x1="0" x2="0" y1="{f(X0 + T)}" y2="{f(X0)}" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="#f1efeb"/><stop offset="1" stop-color="#fdfcfc"/>
    </linearGradient>
    <linearGradient id="rim" x1="0" x2="0" y1="{f(X0)}" y2="{f(X0 + T)}" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="#fff" stop-opacity="1"/>
      <stop offset=".45" stop-color="#fff" stop-opacity=".45"/>
      <stop offset=".8" stop-color="#fff" stop-opacity="0"/>
      <stop offset="1" stop-color="#fff" stop-opacity=".6"/>
    </linearGradient>
    <clipPath id="clip-tile">{use("tile-shape")}</clipPath>
'''

tile = "" if mark else f'''
  {soft_shadow("tile-shape", 1, "#000", 0.15, 3.5, 7)}
  {use("tile-shape", fill="url(#tile)")}
  <g clip-path="url(#clip-tile)" fill="none">
    {use("tile-shape", stroke="#000", stroke_opacity=".05", stroke_width="1")}
    {use("tile-shape", stroke="url(#rim)", stroke_width="1.5", opacity=".8")}
  </g>'''

svg = f'''<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="{f(box[2])}" height="{f(box[3])}" viewBox="{" ".join(f(v) for v in box)}">
  <defs>
{tile_defs}    <path id="r" fill-rule="evenodd" d="{R}"/>
    <path id="dot" d="{D}"/>
    <linearGradient id="orange" x1="0" x2="0" y1="{f(b["y_bottom"])}" y2="{f(b["y_top"])}" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="#f36f1a"/><stop offset="1" stop-color="#faae20"/>
    </linearGradient>
    <linearGradient id="blue" x1="0" x2="0" y1="{f(dt["y_bottom"])}" y2="{f(dt["y_top"])}" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="#1c9af5"/><stop offset="1" stop-color="#20c2fa"/>
    </linearGradient>
    <linearGradient id="glyph-rim" x1="0" x2="0" y1="{f(b["y_top"])}" y2="{f(b["y_bottom"])}" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="#fff" stop-opacity=".8"/>
      <stop offset=".35" stop-color="#fff" stop-opacity=".12"/>
      <stop offset=".8" stop-color="#fff" stop-opacity="0"/>
      <stop offset="1" stop-color="#fff" stop-opacity=".15"/>
    </linearGradient>
    <linearGradient id="dot-rim" x1="0" x2="0" y1="{f(dt["y_top"])}" y2="{f(dt["y_bottom"])}" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="#fff" stop-opacity=".8"/>
      <stop offset=".5" stop-color="#fff" stop-opacity=".05"/>
      <stop offset="1" stop-color="#fff" stop-opacity=".2"/>
    </linearGradient>
    <clipPath id="clip-r">{use("r", clip_rule="evenodd")}</clipPath>
    <clipPath id="clip-dot">{use("dot")}</clipPath>
  </defs>{tile}{glyph_shadow("r", 1.1, "#5a2a00", 0.2, 1.1, 5)}
  {use("r", fill="url(#orange)")}
  <g clip-path="url(#clip-r)">{use("r", fill="none", stroke="url(#glyph-rim)", stroke_width="1.1", opacity=".5")}</g>{glyph_shadow("dot", 0.8, "#003a66", 0.2, 0.9, 4)}
  {use("dot", fill="url(#blue)")}
  <g clip-path="url(#clip-dot)">{use("dot", fill="none", stroke="url(#dot-rim)", stroke_width="1", opacity=".5")}</g>
</svg>
'''
open(out, "w").write(svg)
print(len(svg), "bytes")
