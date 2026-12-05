"""The mutation loop of tests/fuzz/run.sh: fuzz.py <work dir> <runs> <seed>. Exit 1 when something new was found."""
import hashlib
import os
import random
import re
import struct
import subprocess
import sys

W, iters, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
HERE = os.path.dirname(os.path.abspath(__file__))
rd = lambda n: open(os.path.join(W, n), 'rb').read()
seeds = {'r3d': [rd('pc.r3d'), rd('voice.r3d')], 'rpl': [rd('pc.rpl')]}
out = os.path.join(W, 'w')
targets = [
    ('prep', 'r3d', lambda f: [f'{W}/prep_asan', f, f'{out}/out', '--inputs', '1']),
    ('prep_rpl', 'rpl', lambda f: [f'{W}/prep_asan', f, f'{out}/out']),
    ('unwrap', 'rpl', lambda f: [f'{W}/unwrap_asan', f, f'{out}/u.r3d']),
    ('conv', 'r3d', lambda f: [f'{W}/r3dconv_asan', '--inputs', '--wav', f'{out}/a.wav', f]),
]
VIDEO_DELTA = (b'R3DX', b'R3DY', b'R3DH', b'R3DQ', b'R3DC')


def headers(b):
    found, at = [], 32
    while at + 16 <= len(b) and len(found) < 4000:
        m, size = struct.unpack_from('<4sI', b, at)
        if not m.startswith(b'R3D') or m == b'R3DE':
            break
        found.append(at)
        at += 16 + ((size + 15) & ~15 if m in VIDEO_DELTA else size)
    return found


def mutate(b, kind):
    b = bytearray(b)
    hs = headers(b) if kind == 'r3d' else []
    for _ in range(random.randint(1, 8)):
        m = random.random()
        if m < 0.35 and hs:   # a record header's field
            o = random.choice(hs) + random.choice([4, 5, 6, 7, 8, 11, 12, 13, 14, 15])
            b[o] = random.choice([0, 0xff, 0x7f, 0x80, random.randrange(256)])
        elif m < 0.5:         # the file / ring header
            b[random.randrange(min(len(b), 600))] = random.randrange(256)
        elif m < 0.8:         # payload bytes
            b[random.randrange(len(b))] = random.randrange(256)
        elif m < 0.9:         # a big value in a len field
            if hs:
                h = random.choice(hs)
                b[h + 4:h + 8] = struct.pack('<I', random.choice([0xffffffff, 0x7ffffff0, 0x10000000, 1, 15, 17, 0x80000]))
        else:                 # cut off
            del b[random.randrange(len(b)):]
            break
    return bytes(b)


random.seed(seed)
os.makedirs(out, exist_ok=True)
os.makedirs(os.path.join(W, 'crash'), exist_ok=True)
env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:abort_on_error=0',
           UBSAN_OPTIONS='print_stacktrace=1:suppressions=' + os.path.join(HERE, 'ubsan.supp'))  # vo-aacenc: third-party
found = {}
for i in range(iters):
    name, kind, cmd = targets[i % len(targets)]
    data = mutate(random.choice(seeds[kind]), kind)
    f = os.path.join(out, 'in.' + kind)
    open(f, 'wb').write(data)
    try:
        p = subprocess.run(cmd(f), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=60, env=env)
        err = p.stderr.decode('utf8', 'replace')
        bad = 'ERROR: AddressSanitizer' in err or 'runtime error' in err or p.returncode < 0
    except subprocess.TimeoutExpired:
        err, bad = 'TIMEOUT', True
    if not bad:
        continue
    line = next((l for l in err.splitlines() if 'ERROR' in l or 'runtime error' in l or 'TIMEOUT' in l), err[-200:])
    frame = next((l.strip() for l in err.splitlines() if l.strip().startswith('#') and 'asan' not in l and 'ubsan' not in l), '')
    key = (name, re.sub(r'0x[0-9a-f]+|-?\d+', 'N', line.split(' on address')[0])[-100:], re.sub(r'0x[0-9a-f]+', '', frame)[-80:])
    if key in found:
        continue
    h = hashlib.md5(data).hexdigest()[:8]
    open(os.path.join(W, 'crash', f'{name}-{h}.{kind}'), 'wb').write(data)
    open(os.path.join(W, 'crash', f'{name}-{h}.txt'), 'w').write(err[-6000:])
    found[key] = h
    print('NEW', name, h, line[-160:], '|', frame[-120:], flush=True)
print(f'fuzz: {iters} runs, {len(found)} new finding(s)')
sys.exit(1 if found else 0)
