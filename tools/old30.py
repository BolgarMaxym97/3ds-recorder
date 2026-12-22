#!/usr/bin/env python3
"""Summarize completed Old30 trials from recorder.log or a Wrangler JSON array of rec_log rows."""
import argparse
import collections
import json
import re
from pathlib import Path


def sessions(path):
    if path.suffix == ".json":
        for batch in json.loads(path.read_text()):
            by_install = collections.defaultdict(list)
            for row in sorted(batch["results"], key=lambda r: r["id"]):
                by_install[row["install_id"]].append(row["rec_log"] or "")
            yield from ("\n".join(parts) for parts in by_install.values())
    else:
        yield path.read_text(errors="replace")


def trials(text):
    windows = {}
    for line in text.splitlines():
        if "old30 trial:" in line or "recorder started (build" in line or "recording started (" in line:
            windows = {}
        match = re.search(r"old30 window (\d+) ([A-F]) (.*)", line)
        if match:
            number, mode, data = match.groups()
            fields = dict(re.findall(r"(\w+)=([0-9/]+)", data))
            windows[int(number)] = (mode, fields)
        if "old30 trial complete" in line:
            if sorted(windows) == list(range(1, 13)) and ''.join(windows[i][0] for i in range(1, 13)) == 'ABCDEFDCEBFA':
                yield windows
            windows = {}


def summarize(windows):
    print("mode    sec    swaps T/B     fps T/B      gap50 T/B    drops  audioLoss   KiB/s")
    for mode in "ABCDEF":
        rows = [row for tag, row in windows.values() if tag == mode]

        def total(key, screen=0):
            return sum(int(row[key].split("/")[screen]) for row in rows)

        sec = total("ms") / 1000
        if sec <= 0:
            raise ValueError("Invalid duration")
        rates = [total(key, sc) / sec for key in ("swaps", "frames") for sc in (0, 1)]
        print(f"{mode:4} {sec:6.2f}  {rates[0]:5.1f}/{rates[1]:4.1f}   {rates[2]:5.1f}/{rates[3]:4.1f}"
              f"    {total('gap50'):4}/{total('gap50', 1):<4} {total('drops'):6} {total('audioLoss'):10}"
              f" {total('KB') / sec:7.0f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    args = parser.parse_args()
    count = 0
    for session in sessions(args.file):
        for trial in trials(session):
            try:
                summarize(trial)
                count += 1
            except (KeyError, IndexError, ValueError) as exc:
                print(f"Incomplete trial skipped ({exc})")
    if not count:
        raise SystemExit("No complete Old30 trial in this log.")


if __name__ == "__main__":
    main()
