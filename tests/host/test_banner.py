"""The committed HOME Menu banner, read back: a wrong offset in it can take HOME Menu down.

    python3 tests/host/test_banner.py [banner.bnr]
"""

import math
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from lz11 import decompress  # noqa: E402

path = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "app/assets/banner.bnr"
d = path.read_bytes()


def u(b, at):
    return struct.unpack_from("<I", b, at)[0]


def rel(b, at):
    to = (at + u(b, at)) & 0xFFFFFFFF
    assert u(b, at) and to < len(b), f"offset at {at:#x} leads out of the file"
    return to


def text(b, at):
    return b[at:b.index(b"\0", at)].decode()


def dict_items(b, at):
    """Each entry found the way HOME Menu does: by walking the tree with its name."""
    assert b[at:at + 4] == b"DICT"
    n = u(b, at + 8)
    assert u(b, at + 4) == 0x1C + 16 * n
    node = [struct.unpack_from("<iHH", b, at + 12 + 16 * i) for i in range(n + 1)]
    out = {}
    for i in range(1, n + 1):
        where = at + 12 + 16 * i
        name = text(b, rel(b, where + 8))
        prev, cur = 0, node[0][1]
        while node[cur][0] & 0xFFFFFFFF < node[prev][0] & 0xFFFFFFFF:
            bit = node[cur][0]
            byte = name.encode()[bit >> 3] if bit >> 3 < len(name) else 0
            prev, cur = cur, node[cur][1 + (byte >> (bit & 7) & 1)]
        assert cur == i, f"{name}: the tree leads to {cur}"
        out[name] = rel(b, where + 12)
    return out


# container
assert d[:4] == b"CBMD" and not any(d[12:0x84])
cwav = u(d, 0x84)
assert cwav % 32 == 0
c = decompress(d[u(d, 8):cwav])
assert c[:4] == b"CGFX" and u(c, 0x0C) == len(c) < 0x80000
imag = 0x14 + u(c, 0x18)
assert c[imag:imag + 4] == b"IMAG" and imag + u(c, imag + 4) == len(c)

# sound
w = d[cwav:]
assert w[:4] == b"CWAV" and u(w, 12) == len(w)
info, data = u(w, 0x18), u(w, 0x24)
assert w[info:info + 4] == b"INFO" and w[data:data + 4] == b"DATA" and data + u(w, data + 4) == len(w)
rate, frames = u(w, info + 12), u(w, info + 20)
# what HOME Menu asks of a banner's own sound, else it plays its stock chirp (tools/banner3d/build.py)
assert w[info + 8] in (0, 1, 2) and w[info + 9] == 0 and frames <= 3 * rate and u(w, info + 0x1C) == 2
assert w[info + 8] == 1
for ch in range(2):
    c_at = info + 0x1C + u(w, info + 0x24 + 8 * ch)
    start = data + 8 + u(w, c_at + 4)
    assert u(w, c_at) == 0x1F00 and start % 32 == 0 and start + frames * 2 <= len(w) and any(w[start:start + 4000])

# mesh
assert list(dict_items(c, rel(c, 0x20))) == ["COMMON"]
n, v = u(c, 0xE10) // 2, u(c, 0xE48) // 20
assert u(c, 0xE08) == 0x1403 and n % 3 == 0
idx, vtx = rel(c, 0xE14), rel(c, 0xE4C)
assert imag + 8 <= idx and idx + 2 * n <= vtx and vtx % 4 == 0
tris = struct.unpack_from(f"<{n}H", c, idx)
verts = [struct.unpack_from("<5f", c, vtx + 20 * i) for i in range(v)]
assert max(tris) == v - 1
assert all(0 <= t <= 1 for p in verts for t in p[3:])
centre, size = struct.unpack_from("<3f", c, 0xD98), struct.unpack_from("<3f", c, 0xDC8)
assert all(abs(p[i] - centre[i]) <= size[i] / 2 + 1e-3 for p in verts for i in range(3))

# texture
tex = dict_items(c, rel(c, 0x28))["COMMON1"]
at = rel(c, 0x1054)
assert c[tex:tex + 8] == c[0x100C:0x1014] and at % 128 == 0 and vtx + 20 * v <= at
assert u(c, 0x1050) == u(c, 0x1024) * u(c, 0x1028) * 4 and at + u(c, 0x1050) == len(c)

# animation
keys = []
if u(c, 0x64):
    a = dict_items(c, rel(c, 0x68))["COMMON"]
    assert c[a:a + 4] == b"CANM" and text(c, rel(c, a + 12)) == "SkeletalAnimation"
    bones = dict_items(c, rel(c, a + 28))
    m = bones["root"]
    skeleton = dict_items(c, rel(c, 0xED8 + 0x18))
    group = dict_items(c, rel(c, 0x264))
    root, bone = skeleton["root"], skeleton["banner"]
    assert u(c, 0xED8 + 0x14) == 2 and set(group) == set(skeleton) and u(c, 0x260) == 2
    # HOME Menu turns every banner: the model's bone (billboard mode 5) does not follow; the root floats
    assert rel(c, 0xED8 + 0x1C) == root and u(c, root + 8) == 0 and u(c, root + 12) == 0xFFFFFFFF and u(c, root + 0xD4) == 0
    assert rel(c, root + 0x14) == bone and rel(c, bone + 0x10) == root
    assert u(c, bone + 8) == 1 and u(c, bone + 12) == 0 and u(c, bone + 0xD4) == 5 and u(c, 0xDE8) == 1
    assert all(text(c, rel(c, b)) == n for n, b in skeleton.items())
    assert all(text(c, rel(c, g + 4)) == text(c, rel(c, g + 8)) == text(c, rel(c, g + 0x28)) == n for n, g in group.items())
    assert set(bones) <= set(skeleton) and u(c, m + 16) == 5
    curve = rel(c, m + 20 + 4 * 8)
    seg = rel(c, curve + 20)
    assert u(c, m) == 0x02FF0000 and u(c, seg + 8) == 0x68
    keys = [struct.unpack_from("<3f", c, seg + 20 + 12 * i) for i in range(u(c, seg + 12))]
    assert seg + 20 + 12 * len(keys) <= imag
    length = struct.unpack_from("<f", c, a + 20)[0]
    assert length == 600 and keys[0][0] == 0 and keys[-1][0] == length and all(p[0] < q[0] for p, q in zip(keys, keys[1:]))
    assert abs(keys[0][1] - keys[-1][1]) < 1e-5 and abs(keys[0][2] - keys[-1][2]) < 1e-5   # no jump
    assert max(abs(k[1]) for k in keys) < 1   # units: the model stays on the screen

print(f"banner ok: {v} vertices, {n // 3} triangles, {len(keys)} animation keys, "
      f"sound {frames / rate:.2f} s, {len(d)} bytes, CGFX {len(c)}")
