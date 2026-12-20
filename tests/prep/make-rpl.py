"""A recording's last part as a replay clip, the way the recorder leaves it (r3d_format.h R3dRingInfo).

    make-rpl.py in.r3d out.rpl [ring KB] [start ms]
"""
import struct
import sys

# endUs: when the clip was saved, just after its last record (the recorder's clock, not the largest time in it)

src = open(sys.argv[1], "rb").read()
ring = int(sys.argv[3]) * 1024 if len(sys.argv) > 3 else len(src) * 6 // 10 // 16 * 16
VIDEO = {b"R3DF", b"R3DX", b"R3DY", b"R3DH", b"R3DQ", b"R3DC", b"R3DD"}
at, recs = 32, []
while at + 16 <= len(src):
    magic, size, us, screen = struct.unpack_from("<4sIIB", src, at)
    if magic == b"R3DE" or not magic.startswith(b"R3D"):
        break
    recs.append((at, magic, us, screen))
    at += 16 + (size + 15 & ~15 if magic in VIDEO - {b"R3DF"} else size)
stream = src[:at]
low = max(32, len(stream) - ring)
want = int(sys.argv[4]) * 1000 if len(sys.argv) > 4 else 0
first = next(r for r in recs if r[0] >= low and r[2] >= want and r[1] in VIDEO and (r[3] & 0x40 or r[1] == b"R3DF"))
data = bytearray(b"\xA5" * ring)
for i in range(max(0, len(stream) - ring), len(stream), 4096):
    for j in range(i, min(i + 4096, len(stream))):
        data[j % ring] = stream[j]
off = 512 * 1024
head = struct.pack("<IIIIQQQII", 0x52443352, 1, off, first[2], ring, first[0], len(stream), recs[-1][2] + 50000, 0) + src[:32]
open(sys.argv[2], "wb").write(head + bytes(off - len(head)) + data)
print(f"clip from {first[2] / 1e6:.2f} s, ring {ring // 1024} KB, stream {len(stream) // 1024} KB, starts {'before' if first[0] % ring > len(stream) % ring else 'after'} the ring's end")
