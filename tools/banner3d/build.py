"""The HOME Menu banner (ExeFS:/banner) from the 3D model, its atlas and the sound.

    python3 tools/banner3d/build.py ATLAS.png SOUND.wav OUT.bnr [--still]

base.cgfx is the header part (DATA) of bannertool's one-quad banner model: one mesh, one material,
one texture, a skeleton of one bone, no animation. Its structures stay where they are; here the
mesh and the texture are replaced, the material gets depth writes and an alpha test, and a
skeletal animation (CANM) that floats the model up and down is put after them. Field offsets and values were
checked against system titles' banners (2026-12-03). --still leaves the animation out.

Container: CBMD, as 3ds-ua's tools/cbmd.py writes it (the CWAV on a 32-byte boundary).
"""

from __future__ import annotations

import math
import struct
import sys
import wave
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
import models  # noqa: E402
from lz11 import compress  # noqa: E402

CGFX_MAX = 0x80000            # HOME Menu's buffer (3ds-ua docs/banner-ua.md)
# 26 units are ~256 pixels on the top screen. HOME Menu cuts the corners of anything much bigger: at 1.3
# the console lost its two left ones (O3DS 2026-12-03)
SCALE, LIFT = 1.02, 0.2
BOB, BOB_FRAMES, BOB_TIMES, BOB_KEYS = 0.4, 600, 4, 64   # units up and down; 600 frames: as every system title's
STRIDE = 20                   # position, texture coordinates: five floats

# base.cgfx
IMAG_AT = 0x14F8
DATA_SIZE, SKEL_ANIMS = 0x18, 0x64
S_COMMON, S_SKELETAL, S_BONE = 0x1068, 0x1077, 0x10B9
M_DEPTH_FLAGS, M_ALPHA_TEST, M_HASHES = 0x9D0, 0xD10, range(0xB58, 0xB8C, 4)
SKELETON, BONE, BONE_SIZE, SHAPE_BONE = 0xED8, 0xF2C, 0xE0, 0xDE8
GROUP_COUNT, GROUP_MEMBER = 0x260, 0x2A4
BOX_CENTRE, BOX_SIZE = 0xD98, 0xDC8
INDEX_TYPE, INDEX_BYTES, INDEX_AT = 0xE08, 0xE10, 0xE14
VERTEX_BYTES, VERTEX_AT = 0xE48, 0xE4C
T_HEIGHT, T_WIDTH, T_GL_FORMAT, T_GL_TYPE, T_FORMAT = 0x1024, 0x1028, 0x102C, 0x1030, 0x1040
T_DATA_HEIGHT, T_DATA_WIDTH, T_DATA_BYTES, T_DATA_AT, T_BITS = 0x1048, 0x104C, 0x1050, 0x1054, 0x105C


def read_png(path: Path) -> tuple[int, int, bytes]:
    """An 8-bit RGB or RGBA PNG, not interlaced, as RGBA rows from the top."""
    data = path.read_bytes()
    at, idat, width, height, channels = 8, b"", 0, 0, 0
    while at < len(data):
        size, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + size]
        if kind == b"IHDR":
            width, height, depth, colour, _, _, lace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or colour not in (2, 6) or lace:
                raise ValueError(f"{path}: unsupported PNG")
            channels = 4 if colour == 6 else 3
        elif kind == b"IDAT":
            idat += body
        at += size + 12
    raw, stride = zlib.decompress(idat), width * channels
    out, prev = bytearray(), bytes(stride)
    for y in range(height):
        kind, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = row[i - channels] if i >= channels else 0
            b, c = prev[i], prev[i - channels] if i >= channels else 0
            if kind == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                add = a if pa <= pb and pa <= pc else b if pb <= pc else c
            else:
                add = (0, a, b, (a + b) // 2)[kind]
            row[i] = (row[i] + add) & 255
        for x in range(width):
            px = row[x * channels:(x + 1) * channels]
            out += px if channels == 4 else px + b"\xff"
        prev = bytes(row)
    return width, height, bytes(out)


def tile(width: int, height: int, rgba: bytes) -> bytes:
    """RGBA8 as the GPU reads it: 8x8 tiles in Morton order, bytes A B G R."""
    out = bytearray()
    for ty in range(0, height, 8):
        for tx in range(0, width, 8):
            for i in range(64):
                x = tx + ((i & 1) | (i >> 1 & 2) | (i >> 2 & 4))
                y = ty + ((i >> 1 & 1) | (i >> 2 & 2) | (i >> 3 & 4))
                at = (y * width + x) * 4
                out += rgba[at:at + 4][::-1]
    return bytes(out)


def canm(at: int, root_name: int) -> bytes:
    """The root bone floated up and down, around and around; `at`: where it goes in the file."""
    out = bytearray()

    def u32(*values: int) -> None:
        out.extend(struct.pack(f"<{len(values)}I", *(v & 0xFFFFFFFF for v in values)))

    def f32(*values: float) -> None:
        out.extend(struct.pack(f"<{len(values)}f", *values))

    def rel(target: int) -> None:
        u32(target - (at + len(out)))

    out += b"CANM"
    u32(0x05000000)
    rel(S_COMMON)
    rel(S_SKELETAL)
    u32(1)                                # loops
    f32(BOB_FRAMES)
    u32(1, 12, 0, 0)                      # one bone: its DICT is 12 bytes on; no user data
    out += make_dict(at + len(out), [(b"root", root_name, at + len(out) + 0x2C)])
    u32(0x02FF0000)                       # of the ten curves only number 8, the move along y, is there
    rel(root_name)
    rel(root_name)
    u32(0, 5)                             # 5: a transform
    u32(0, 0, 0, 0, 0, 0, 0, 0, 8, 0)     # the curve comes right after the ten
    f32(0, BOB_FRAMES)
    u32(0, 4, 1, 4)                       # one segment, right after
    f32(0, BOB_FRAMES)
    u32(0x68, BOB_KEYS + 1)              # Hermite keys: frame, value, slope
    f32(1 / BOB_FRAMES)
    for i in range(BOB_KEYS + 1):
        a = 2 * math.pi * BOB_TIMES * i / BOB_KEYS
        f32(BOB_FRAMES * i / BOB_KEYS, -BOB * math.cos(a), BOB * math.sin(a) * 2 * math.pi * BOB_TIMES / BOB_FRAMES)
    return bytes(out)


def dict_tree(names: list[bytes]) -> list[list]:
    """A DICT's Patricia tree: [bit, left, right, name], entry 0 the root (the same as in all 89
    DICTs of the system titles' banners)."""
    nodes: list[list] = [[0xFFFFFFFF, 0, 0, b""]]

    def bit(name: bytes, at: int) -> int:
        return name[at >> 3] >> (at & 7) & 1 if at >> 3 < len(name) else 0

    def walk(name: bytes, stop: int = -1) -> tuple[int, int]:
        prev, cur = 0, nodes[0][1]
        while nodes[cur][0] < nodes[prev][0] and nodes[cur][0] > stop:
            prev, cur = cur, nodes[cur][1 + bit(name, nodes[cur][0])]
        return prev, cur

    for name in names:
        near = nodes[walk(name)[1]][3]
        at = max(map(len, names)) * 8 - 1
        while bit(near, at) == bit(name, at):
            at -= 1
        prev, cur = walk(name, at)
        new = len(nodes)
        nodes.append([at, cur, new, name] if bit(name, at) else [at, new, cur, name])
        nodes[prev][1 + (bit(name, nodes[prev][0]) if prev else 0)] = new
    return nodes


def make_dict(at: int, entries: list[tuple[bytes, int, int]]) -> bytes:
    """A DICT placed at `at`; entries: name, where the name is, where the value is."""
    nodes = dict_tree([e[0] for e in entries])
    out = b"DICT" + struct.pack("<II", 0x1C + 16 * len(entries), len(entries))
    for i, (bit, left, right, _) in enumerate(nodes):
        name = value = 0
        if i:
            here = at + 12 + 16 * i
            name, value = entries[i - 1][1] - (here + 8), entries[i - 1][2] - (here + 12)
        out += struct.pack("<IHHii", bit, left, right, name, value)
    return out


def two_bones(c: bytearray) -> int:
    """HOME Menu turns every banner once in 600 frames (EUR 11.17, code at 0x24e654). A bone with
    billboard mode 5 stays as it is (bannertool's only bone: O3DS 2026-12-03); one under a root with
    mode 1 turned all the same. Nor can such a bone turn by itself. So, as in the banner of title
    0004001000022300 (locator1, pTitle1), the model's bone keeps mode 5 and hangs on a root that the
    animation floats up and down. Returns where the root's name is."""
    def put(where: int, value: int) -> None:
        struct.pack_into("<I", c, where, value & 0xFFFFFFFF)

    root_name = len(c)
    c.extend(b"root\0\0\0\0")
    # the root: the model's bone copied, moved to where the animation begins
    root = len(c)
    c.extend(c[BONE:BONE + BONE_SIZE])
    put(root, root_name - root)
    put(root + 4, 0x19C)                              # locator1's flags
    put(root + 0x14, BONE - (root + 0x14))            # its child
    for y, value in ((0x3C, -BOB), (0x60, -BOB), (0xC0, BOB)):   # the move, the local matrix, the inverse one
        struct.pack_into("<f", c, root + y, value)
    put(root + 0xD4, 0)                               # no billboard
    # the model's bone: number 1, under the root
    put(BONE + 8, 1)
    put(BONE + 0x0C, 0)
    put(BONE + 0x10, root - (BONE + 0x10))
    struct.pack_into("<f", c, BONE + 0xC0, BOB - 1)   # the inverse of both moves
    put(BONE + 0xD4, 5)
    put(SHAPE_BONE, 1)
    # the skeleton's list
    at = len(c)
    c.extend(make_dict(at, [(b"root", root_name, root), (b"banner", S_BONE, BONE)]))
    put(SKELETON + 0x14, 2)
    put(SKELETON + 0x18, at - (SKELETON + 0x18))
    put(SKELETON + 0x1C, root - (SKELETON + 0x1C))
    # what a skeletal animation may move: both
    member = len(c)
    c.extend(c[GROUP_MEMBER:GROUP_MEMBER + 0x30])
    for where in (4, 8, 0x28):
        put(member + where, root_name - (member + where))
    at = len(c)
    c.extend(make_dict(at, [(b"root", root_name, member), (b"banner", S_BONE, GROUP_MEMBER)]))
    put(GROUP_COUNT, 2)
    put(GROUP_COUNT + 4, at - (GROUP_COUNT + 4))
    return root_name


def build_cgfx(mesh: models.Mesh, atlas: tuple[int, int, bytes], still: bool = False) -> bytes:
    c = bytearray((HERE / "base.cgfx").read_bytes())
    assert len(c) == IMAG_AT

    def put(where: int, value: int) -> None:
        struct.pack_into("<I", c, where, value)

    if not still:
        root_name = two_bones(c)
        head = len(c)
        c += make_dict(head, [(b"COMMON", S_COMMON, head + 0x2C)])
        put(SKEL_ANIMS, 1)
        put(SKEL_ANIMS + 4, head - (SKEL_ANIMS + 4))
        c += canm(len(c), root_name)
    c += bytes(-(len(c) + 8) % 16)        # the vertex data starts on 16 bytes
    imag = len(c)
    put(DATA_SIZE, imag - 0x14)

    width, height, rgba = atlas
    indices = struct.pack(f"<{len(mesh.tris)}H", *mesh.tris)
    verts = b"".join(struct.pack("<5f", x * SCALE, y * SCALE + LIFT, z * SCALE, u / width, 1 - v / height)
                     for x, y, z, u, v in mesh.verts)
    c += b"IMAG" + bytes(4)
    put(INDEX_TYPE, 0x1403)               # 16-bit
    put(INDEX_BYTES, len(indices))
    put(INDEX_AT, len(c) - INDEX_AT)
    c += indices + bytes(-len(indices) % 16)
    put(VERTEX_BYTES, len(verts))
    put(VERTEX_AT, len(c) - VERTEX_AT)
    c += verts
    c += bytes(-len(c) % 128)

    # the box holds the model at any turn about y
    reach = max(math.hypot(x, z) for x, _, z, _, _ in mesh.verts) * SCALE
    low, high = (f(v[1] for v in mesh.verts) * SCALE + LIFT for f in (min, max))
    struct.pack_into("<3f", c, BOX_CENTRE, 0, (low + high) / 2, 0)
    struct.pack_into("<3f", c, BOX_SIZE, 2 * reach, high - low, 2 * reach)

    pixels = tile(width, height, rgba)
    for where, value in ((T_HEIGHT, height), (T_WIDTH, width), (T_DATA_HEIGHT, height), (T_DATA_WIDTH, width),
                         (T_GL_FORMAT, 0x6752), (T_GL_TYPE, 0x1401), (T_FORMAT, 0), (T_BITS, 32),
                         (T_DATA_BYTES, len(pixels)), (T_DATA_AT, len(c) - T_DATA_AT)):
        put(where, value)
    c += pixels

    put(M_DEPTH_FLAGS, 3)                 # test and write
    put(M_ALPHA_TEST, 0x0861)             # on, "greater than 8": the label's clear parts write no depth
    for where in M_HASHES:                # the material is no longer bannertool's: nor are its hashes
        value, = struct.unpack_from("<I", c, where)
        if value:
            put(where, value ^ 0x33D5EC0D)

    put(imag + 4, len(c) - imag)
    put(0x0C, len(c))
    if len(c) >= CGFX_MAX:
        raise ValueError(f"the CGFX is {len(c)} bytes, HOME Menu takes under {CGFX_MAX}")
    return bytes(c)


def build_cwav(path: Path) -> bytes:
    """The mono WAV as PCM16 in two channels, played once. HOME Menu (EUR 11.17, code at 0x26b274)
    plays a banner's own sound only when it has exactly two channels, no loop and at most 3 s;
    any other gets HOME's stock chirp, as bannertool's mono ones do (2026-12-03)."""
    with wave.open(str(path), "rb") as w:
        if w.getnchannels() != 1 or w.getsampwidth() != 2 or w.getnframes() > 3 * w.getframerate():
            raise ValueError(f"{path}: 16-bit mono, 3 s at most")
        rate, count, pcm = w.getframerate(), w.getnframes(), w.readframes(w.getnframes())
    pcm += bytes(-len(pcm) % 32)
    info = b"INFO" + struct.pack("<IBBHIIII", 0x60, 1, 0, 0, rate, 0, count, 0)
    info += struct.pack("<IIIII", 2, 0x7100, 0x14, 0x7100, 0x28)        # two channels, from the count on
    for ch in range(2):
        info += struct.pack("<IIIiI", 0x1F00, 0x18 + ch * len(pcm), 0, -1, 0)   # its samples in DATA; no ADPCM
    info += bytes(0x60 - len(info))
    data = b"DATA" + struct.pack("<I", 0x20 + 2 * len(pcm)) + bytes(0x18) + pcm + pcm
    head = b"CWAV" + struct.pack("<HHIIHH", 0xFEFF, 0x40, 0x02010000, 0x40 + len(info) + len(data), 2, 0)
    head += struct.pack("<III", 0x7000, 0x40, len(info)) + struct.pack("<III", 0x7001, 0x40 + len(info), len(data))
    return head + bytes(0x40 - len(head)) + info + data


def build_banner(cgfx: bytes, cwav: bytes) -> bytes:
    out = bytearray(0x88)
    out[:4] = b"CBMD"
    struct.pack_into("<I", out, 8, len(out))
    out += compress(cgfx)
    out += bytes(-len(out) % 32)
    struct.pack_into("<I", out, 0x84, len(out))
    return bytes(out) + cwav


def main() -> None:
    args = [a for a in sys.argv[1:] if a != "--still"]
    cgfx = build_cgfx(models.build(), read_png(Path(args[0])), "--still" in sys.argv)
    banner = build_banner(cgfx, build_cwav(Path(args[1])))
    Path(args[2]).write_bytes(banner)
    print(f"{args[2]}: {len(banner)} bytes, CGFX {len(cgfx)}")


if __name__ == "__main__":
    main()
