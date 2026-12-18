#!/usr/bin/env python3
"""Compare MK7 controls and capture windows from recorder.log or D1 rec_log JSON."""
import argparse
import re
from pathlib import Path
from old30 import sessions


def runs(text):
    rows = []
    for line in text.splitlines():
        if "recorder started (build" in line:
            rows = []
        if "pace30 " not in line:
            continue
        body = line.split("pace30 ", 1)[1]
        label = re.match(r"(before|after|\d+ (?:probe|stock|adaptive)) ", body)
        if not label:
            continue
        tag = label[1]
        if tag == "before":
            rows = []
        elif not rows:
            continue
        fields = dict(re.findall(r"(\w+)=([0-9/]+)", body))
        if not {"ms", "swaps", "late12", "polls", "stall25"} <= fields.keys():
            rows = []
            continue
        rows.append((tag, fields))
        if tag == "after":
            if [tag for tag, _ in rows[:6]] == [
                "before", "0 probe", "1 stock", "2 adaptive", "3 adaptive", "4 stock"
            ]:
                yield rows
            rows = []


def rate(row, key, screen=0):
    return int(row[key].split("/")[screen]) * 1000 / int(row["ms"])


def report(rows):
    controls = [rows[0][1], rows[-1][1]]
    hz = [rate(r, "swaps") for r in controls]
    ref = sum(hz) / 2
    comparable = min(hz) >= 55 and max(hz)-min(hz) <= 2 and all(
        int(r["late12"]) <= 5 and rate(r, "polls") >= 200 for r in controls)
    print("phase          core   game T/B     capture T/B   top vs idle   stall25 T   late12   loss")
    for tag, r in rows:
        timing = rate(r, "late12") <= 0.8 and rate(r, "polls") >= 200
        game = rate(r, "swaps")
        diff = f"{100*(game/ref-1):+.2f}%" if comparable and timing and game >= 45 and tag not in (
            "before", "after", "0 probe") else "n/a"
        frames = f"{rate(r,'frames'):4.1f}/{rate(r,'frames',1):4.1f}" if "frames" in r else "-"
        mixed = int(r.get("switches", tag == "0 probe")) > 0
        core = "mixed" if mixed else r.get("core", "-")
        if tag == "0 probe" and not mixed:
            tag = "0 initial"
        print(f"{tag:14} {core:5} {game:4.1f}/{rate(r,'swaps',1):4.1f}    {frames:>9}    "
              f"{diff:>9}   {r['stall25'].split('/')[0]:>9}   {r['late12']:>6}   {r.get('loss','-'):>4}")
    print("PDC swaps only. Compare like scenes and check race timer against video timestamps.")
    if not comparable:
        print("Controls unreliable or different. No slowdown estimate.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    found = False
    for text in sessions(parser.parse_args().log):
        for rows in runs(text):
            report(rows)
            found = True
    if not found:
        parser.error("No complete pace30 race with both controls and all four windows")
