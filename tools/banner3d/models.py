"""The HOME Menu banner's 3D model: an open console filming, and the name; made from code.

HOME Menu does not smooth polygon edges, so the shapes are pictures with soft edges, stood in space:
each part is a stack of layers (its side colour, then its face on top), which gives it thickness.
One mesh with one 256x256 texture atlas, because that is what the banner's CGFX holds.

About 26 units wide and 10 high, z towards the viewer (build.py scales it). Texture coordinates
are in atlas pixels from the top left.

    python3 tools/banner3d/models.py OUT.html     -> the atlas as a page, for a browser to draw
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

ATLAS = 256
# x, y, w, h in the atlas
LID = (0, 0, 150, 84)
DECK = (0, 84, 150, 84)
LABEL = (0, 168, 165, 88)
LABEL_BACK = (152, 0, 103, 55)     # its dark shape, for the thickness
SIDE = (152, 57, 103, 58)          # a part's plain shape

Vec = tuple[float, float, float]


class Frame:
    """A placement: rotations (degrees, about x, then y), then a move; then its parent's."""

    def __init__(self, at: Vec = (0, 0, 0), rx: float = 0, ry: float = 0, parent: "Frame | None" = None) -> None:
        self.at, self.rx, self.ry, self.parent = at, math.radians(rx), math.radians(ry), parent

    def place(self, v: Vec) -> Vec:
        x, y, z = v
        y, z = y * math.cos(self.rx) - z * math.sin(self.rx), y * math.sin(self.rx) + z * math.cos(self.rx)
        x, z = x * math.cos(self.ry) + z * math.sin(self.ry), -x * math.sin(self.ry) + z * math.cos(self.ry)
        out = (x + self.at[0], y + self.at[1], z + self.at[2])
        return self.parent.place(out) if self.parent else out


class Mesh:
    def __init__(self) -> None:
        self.verts: list[list[float]] = []
        self.tris: list[int] = []

    def picture(self, f: Frame, w: float, h: float, rect: tuple[int, int, int, int], z: float = 0.0) -> None:
        """A picture from the atlas, centred, facing +z."""
        x, y, rw, rh = rect
        first = len(self.verts)
        for px, py, u, v in ((-w, -h, 0, 1), (w, -h, 1, 1), (w, h, 1, 0), (-w, h, 0, 0)):
            self.verts.append([*f.place((px / 2, py / 2, z)), x + 0.5 + u * (rw - 1), y + 0.5 + v * (rh - 1)])
        self.tris += [first, first + 1, first + 2, first, first + 2, first + 3]

    def block(self, f: Frame, w: float, face: tuple[int, int, int, int], side: tuple[int, int, int, int],
              depth: float, layers: int) -> None:
        """A thick picture: from the back, its own dark rim, the side colour, the face."""
        h = w * face[3] / face[2]
        self.picture(f, w, h, face, z=-depth)
        for i in range(1, layers):
            self.picture(f, w, h, side, z=-depth + depth * i / layers)
        self.picture(f, w, h, face)


def build() -> Mesh:
    """Drawn in this order, far to near: the soft edges blend with what is behind them."""
    m = Mesh()
    base = Frame((-5.7, -0.6, 0), rx=6, ry=13)
    m.block(Frame((0, 2.75, -0.3), rx=-9, parent=base), 11.4, LID, SIDE, 0.8, 9)
    m.block(Frame((0, -2.0, 2.0), rx=-52, parent=base), 11.4, DECK, SIDE, 0.95, 14)
    label = Frame((6.6, 0.1, 1.2), ry=-6)
    m.block(label, 12.2, LABEL, LABEL_BACK, 0.6, 7)
    return m


SCENE = ('<rect width="104" height="62" fill="url(#sky)"/><circle cx="73" cy="34" r="9.5" fill="#fff0b8"/>'
         '<path d="M0 47L23 24L45 45L64 31L104 52V62H0Z" fill="#6a3f86"/><path d="M0 56Q32 43 60 54T104 52V62H0Z" fill="#37245c"/>'
         '<path d="M8 17V8H18M86 8H96V17M96 45V54H86M18 54H8V45" fill="none" stroke="#fff" stroke-width="3"/>'
         '<circle cx="18" cy="18" r="4.6" fill="#ff3b3f" stroke="#fff" stroke-width="1.2"/>')


def atlas_svg(font: str) -> str:
    """The atlas as an SVG; `font` is a URL of Inter ExtraBold."""
    def at(rect: tuple[int, int, int, int], art: str, box: str | None = None) -> str:
        x, y, w, h = rect
        return f'<svg x="{x}" y="{y}" width="{w}" height="{h}" viewBox="{box or f"0 0 {w} {h}"}">{art}</svg>'

    body = '<rect x="3.5" y="3.5" width="143" height="77" rx="13" fill="url(#body)" stroke="#1f232a" stroke-width="4"/>' \
           '<path d="M16 8H134" stroke="#fff" stroke-width="2" stroke-linecap="round" opacity=".9"/>'
    lid = body + '<rect x="17" y="8.5" width="116" height="69" rx="6" fill="#1f232a"/>' \
                 '<svg x="23" y="12" width="104" height="62">' + SCENE + '</svg>'
    buttons = "".join(f'<circle cx="{x}" cy="{y + 1.4}" r="4.6" fill="#1f232a"/><circle cx="{x}" cy="{y}" r="4.6" fill="{c}"/>'
                      for x, y, c in ((129, 22, "#4f8cff"), (129, 40, "#ffc233"), (120, 31, "#3ecf7a"), (138, 31, "#ff4d4f")))
    deck = body + '<rect x="39" y="9" width="72" height="66" rx="6" fill="#1f232a"/><rect x="44" y="14" width="62" height="56" rx="3" fill="#333c4a"/>' \
                  '<circle cx="75" cy="36" r="15" fill="none" stroke="#fff" stroke-width="4"/><circle cx="75" cy="36" r="9" fill="#ff3b3f"/>' \
                  '<rect x="52" y="59" width="46" height="5" rx="2.5" fill="#5f6b7a"/><rect x="52" y="59" width="27" height="5" rx="2.5" fill="#ff3b3f"/>' \
                  '<circle cx="22" cy="28" r="10.5" fill="#1f232a"/><circle cx="22" cy="26.6" r="8.6" fill="#9aa6b4"/><circle cx="22" cy="26.6" r="5" fill="#b9c3cf"/>' \
                  '<path d="M18.5 47h7v6h6v7h-6v6h-7v-6h-6v-7h6z" fill="#1f232a"/>' + buttons
    side = '<rect x="3.5" y="3.5" width="143" height="77" rx="13" fill="#8a95a3" stroke="#8a95a3" stroke-width="4"/>'
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{ATLAS}" height="{ATLAS}" viewBox="0 0 {ATLAS} {ATLAS}">',
           f'<style>@font-face{{font-family:L;src:url("{font}")}}text{{font-family:L;font-weight:800;text-anchor:middle}}</style>',
           '<defs><linearGradient id="sky" x2="0" y2="1"><stop stop-color="#3a7bff"/><stop offset=".55" stop-color="#ff9ec0"/><stop offset="1" stop-color="#ffc46b"/></linearGradient>'
           '<linearGradient id="body" x2="0" y2="1"><stop stop-color="#ffffff"/><stop offset="1" stop-color="#cfd7e0"/></linearGradient></defs>',
           at(LID, lid), at(DECK, deck), at(SIDE, side, "0 0 150 84")]
    for rect, fill, edge in ((LABEL, "#ffffff", "#1f232a"), (LABEL_BACK, "#12151a", "#12151a")):
        out.append(at(rect, f'<g fill="{fill}" stroke="{edge}" stroke-width="8" stroke-linejoin="round">'
                            '<text x="90" y="42" font-size="46" paint-order="stroke">3DS</text>'
                            '<text x="90" y="84" font-size="38" textLength="166" paint-order="stroke">Recorder</text></g>', "0 0 180 96"))
    return "".join(out) + "</svg>"


def main() -> None:
    font = (Path(__file__).resolve().parents[2] / "build/fonts/Inter-800.ttf").as_uri()
    Path(sys.argv[1]).write_text("<!doctype html><style>html,body{margin:0;background:transparent}svg{display:block}</style>" + atlas_svg(font))


if __name__ == "__main__":
    main()
