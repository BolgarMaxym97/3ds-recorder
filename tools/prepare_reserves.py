#!/usr/bin/env python3
"""Prepare optional one-use Old 3DS recording reserves on a mounted SD.

Write every byte on the host. Publish the header last, so a disconnected
card cannot leave a partial file looking ready. Never replace a recording.
"""
import argparse
import os
from pathlib import Path
import shutil
import struct

MIB = 1 << 20
# ~60 s at 3.2 MiB/s plus room for bursts. Oversized FAT tails took
# over seven seconds to release on a short take. Longer takes can grow.
PLAN = ((0xEE000, 0, 224), (0xEE000, 1, 128), (0x1B5100, 0, 240), (0x1B5100, 1, 192))


def prepare(root, plan=PLAN):
    directory = root / '3ds' / 'recorder' / 'recordings'
    if not directory.is_dir() or directory.resolve() != root.resolve() / '3ds/recorder/recordings':
        raise ValueError('Expected the recorder directory on the SD')
    todo = []
    for title, slot, mb in plan:
        path = directory / f'.reserve218-{title:08X}-{slot}.tmp'
        tag = struct.pack('<8sIIII', b'R3DPOOL1', title, slot, mb, mb ^ 0xffffffff)
        if path.is_symlink():
            raise ValueError(path)
        if path.exists():
            with path.open('rb') as stream:
                if path.stat().st_size != mb * MIB or stream.read(len(tag)) != tag:
                    raise FileExistsError(path)
                stream.seek(-len(tag), 2)
                if stream.read() != tag:
                    raise ValueError(path)
        else:
            todo.append((path, mb, tag))
    if shutil.disk_usage(directory).free < (1024 + sum(mb for _, mb, _ in todo)) * MIB:
        raise OSError('Keep at least 1 GiB free after preparation')
    block = bytes(MIB)
    for path, mb, tag in todo:
        with path.open('xb', buffering=0) as stream:
            for _ in range(mb):
                if stream.write(block) != MIB:
                    raise OSError('short reserve write')
            stream.seek(-len(tag), 2)
            if stream.write(tag) != len(tag):
                raise OSError('short footer')
            os.fsync(stream.fileno())
            stream.seek(0)
            if stream.write(tag) != len(tag):
                raise OSError('short header')
            os.fsync(stream.fileno())
        print(path.name, mb, 'MiB', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sd', type=Path)
    parser.add_argument('--shared', type=int, choices=(1, 2), default=0,
                        help='also prepare this many 384 MiB fallback files for other extended-memory games')
    parser.add_argument('--regular', action='store_true',
                        help='also prepare a 512 MiB normal-mode file for the foreground-preparation trial')
    parser.add_argument('--title', action='append', default=[], metavar='TITLE:SLOT:MIB',
                        help='dedicated regular title, e.g. 001BFB00:0:192 (repeatable)')
    args = parser.parse_args()
    extra = []
    for spec in args.title:
        try:
            raw, slot, mb = spec.split(':')
            item = int(raw,16), int(slot), int(mb)
        except ValueError:
            parser.error('expected a hex title, slot and MiB separated by colons')
        if not (0 < item[0] < 0xfffffffe and item[1] in (0,1) and 128 <= item[2] <= 512):
            parser.error('use slot 0 or 1, 128-512 MiB and a non-reserved title')
        if any(t[:2] == item[:2] for t in (*PLAN,*extra)):
            parser.error('duplicate reservation')
        extra.append(item)
    prepare(args.sd, PLAN + tuple(extra) + (((0xfffffffe, 0, 512),) if args.regular else ()) + tuple((0xffffffff, i, 384) for i in range(args.shared)))
