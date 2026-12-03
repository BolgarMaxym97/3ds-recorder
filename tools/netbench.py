#!/usr/bin/env python3
"""S1 network spike: drives sysmod/source/parts/netbench.c (a REC_NETBENCH=1 build) from the PC.

    python3 tools/netbench.py <console ip> <label>      e.g. 192.168.1.20 mk7
    ... --quick      5 s a test, 10 s for the long one
    ... --no-rec     leaves the recording test out
    ... --s1b        instead: what limits the speed (socket buffer, ndm, ways to send, packet size), ~9 min

Results: bench-results/S1/<time>_<label>.csv, one row a test, the console's own numbers included.
Standard library only.
"""
import argparse
import csv
import pathlib
import socket
import struct
import threading
import time

PORT = 8077
PKT = 1400


def ask(ip, line, timeout=10):
    with socket.create_connection((ip, PORT), timeout=timeout) as s:
        s.sendall(line.encode() + b"\n")
        out = b""
        try:
            while True:
                part = s.recv(4096)
                if not part:
                    break
                out += part
        except ConnectionResetError:
            pass
    return out.decode(errors="replace").strip()


def gaps(times):
    """Pauses between arrivals: p50 / p95 / max in ms, and how many were 50 / 200 / 500 ms and more."""
    d = sorted((b - a) * 1000 for a, b in zip(times, times[1:]))
    if not d:
        return {}
    return {
        "pc_gap_p50_ms": round(d[len(d) // 2], 1),
        "pc_gap_p95_ms": round(d[int(len(d) * 0.95)], 1),
        "pc_gap_max_ms": round(d[-1], 1),
        "pc_gaps50": sum(x >= 50 for x in d),
        "pc_gaps200": sum(x >= 200 for x in d),
        "pc_gaps500": sum(x >= 500 for x in d),
    }


def windows(arrivals, start, secs):
    """The slowest whole second, KB/s: what a buffer has to carry over."""
    per = [0] * max(1, int(secs))
    for t, n in arrivals:
        i = int(t - start)
        if 0 <= i < len(per):
            per[i] += n
    return {"pc_worst_second_kbps": min(per) // 1024}


def fetch_last(ip, kind):
    """The console's line for the test that has just ended (it may still be finishing it)."""
    text = ""
    for _ in range(8):
        try:
            text = ask(ip, "last")
            if text.startswith("kind=" + kind) or text.startswith("error"):
                break
        except OSError as e:
            text = f"error {e}"
        time.sleep(0.5)
    if not text.startswith("kind=" + kind):
        return {"console_error": text[:200]}
    return dict(p.split("=", 1) for p in text.split() if "=" in p)


def run_tcp(ip, cmd, sec):
    arrivals = []
    with socket.create_connection((ip, PORT), timeout=10) as s:
        s.settimeout(15)
        s.sendall(cmd.encode() + b"\n")
        try:
            while True:
                part = s.recv(65536)
                if not part:
                    break
                arrivals.append((time.monotonic(), len(part)))
        except (TimeoutError, ConnectionResetError) as e:
            print(f"    {type(e).__name__} after {sum(n for _, n in arrivals) // 1024} KB")
    if len(arrivals) < 2:
        return {"pc_kbps": 0}
    start, took = arrivals[0][0], arrivals[-1][0] - arrivals[0][0]
    total = sum(n for _, n in arrivals)
    return {"pc_kbps": int(total / max(took, 0.001) / 1024), **gaps([t for t, _ in arrivals]), **windows(arrivals, start, took)}


def arg(cmd, key, default):
    return next((int(w.split("=")[1]) for w in cmd.split() if w.startswith(key + "=")), default)


def run_udp(ip, cmd, sec):
    pkt = arg(cmd, "pkt", PKT)
    arrivals, seen, done = [], set(), threading.Event()
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2 << 20)
    u.bind(("", 0))
    u.settimeout(0.3)

    def receive():
        while True:
            try:
                data, frm = u.recvfrom(2048)
            except TimeoutError:
                if done.is_set():
                    return
                continue
            if frm[0] == ip and len(data) == pkt:
                arrivals.append((time.monotonic(), len(data)))
                seen.add(struct.unpack_from("<I", data)[0])

    t = threading.Thread(target=receive)
    t.start()
    try:
        ask(ip, f"{cmd} port={u.getsockname()[1]}", timeout=sec + 15)   # closes when the test has ended
    finally:
        done.set()
        t.join()
        u.close()
    if len(arrivals) < 2:
        return {"pc_kbps": 0, "pc_packets": len(seen)}
    start, took = arrivals[0][0], arrivals[-1][0] - arrivals[0][0]
    return {"pc_kbps": int(len(seen) * pkt / max(took, 0.001) / 1024), "pc_packets": len(seen),
            **gaps([x for x, _ in arrivals]), **windows(arrivals, start, took)}


def run(ip, name, cmd, sec):
    print(f"{name}: {cmd}", flush=True)
    row = {"test": name, "cmd": cmd}
    kind = cmd.split()[0]
    try:
        if kind == "tcp":
            row.update(run_tcp(ip, cmd, sec))
        elif kind == "udp":
            row.update(run_udp(ip, cmd, sec))
        else:
            ask(ip, cmd, timeout=sec + 15)
        row.update(fetch_last(ip, kind))
    except OSError as e:
        row["pc_error"] = str(e)
    if kind == "udp" and int(row.get("packets", 0)):
        row["loss_pct"] = round(100 * (1 - row.get("pc_packets", 0) / int(row["packets"])), 1)
    print("    " + ", ".join(f"{k} {row[k]}" for k in (
        "pc_kbps", "pc_worst_second_kbps", "pc_gap_max_ms", "loss_pct", "swaps_top_x10", "swaps_bot_x10", "send_pct", "idle0",
        "idle1", "rec", "rec_top", "rec_dropped", "stopped", "console_error", "pc_error") if k in row), flush=True)
    return row


def configure(ip, soc=384, ndm=1):
    """The console makes its sockets again; True once they are there with these settings."""
    print(f"-- sockets: buffer {soc} KB, ndm {ndm}", flush=True)
    ask(ip, f"cfg soc={soc} ndm={ndm}")
    time.sleep(4)
    for _ in range(12):
        try:
            ask(ip, "last", timeout=4)
            return True
        except OSError:
            time.sleep(2)
    return False


def s1b(ip, go, sec):
    """Each change next to the default, the buffer sizes in turns: the air changes by itself too."""
    for turn in (1, 2):
        for soc in (384, 1024):
            if configure(ip, soc):
                go(f"soc{soc}-{turn}", "tcp kb=4", sec)
    if configure(ip, 1024, 0):
        go("soc1024-ndm0", "tcp kb=4", sec)
    else:
        print("   no answer without ndm: waiting for the defaults")
        time.sleep(50)
    if not configure(ip, 1024):
        return
    go("idle-base", "base idle=1", 10)
    go("idle-tcp", "tcp kb=4 idle=1", 10)
    go("kb1", "tcp kb=1", sec)
    go("kb7", "tcp kb=7", sec)                    # the biggest send soc takes in a static buffer (< 8 KB)
    go("block", "tcp kb=4 block=1", sec)
    go("block16", "tcp kb=16 block=1", sec)
    go("snd64", "tcp kb=4 snd=64", sec)
    go("core0", "tcp kb=4 core=0", sec)
    go("again", "tcp kb=4", sec)
    for pkt in (200, 700, 1400):                  # packets or bytes: which one is the limit?
        go(f"udp-pkt{pkt}", f"udp rate=1200 pkt={pkt}", sec)
    go("last", "tcp kb=4", sec)
    configure(ip)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("ip")
    p.add_argument("label")
    p.add_argument("--quick", action="store_true")
    p.add_argument("--no-rec", action="store_true")
    p.add_argument("--s1b", action="store_true")
    a = p.parse_args()
    sec, long = (5, 10) if a.quick else (30, 120)
    idle = 5 if a.quick else 10
    out = pathlib.Path(__file__).resolve().parent.parent / "bench-results" / "S1"
    out.mkdir(parents=True, exist_ok=True)
    path = out / f"{time.strftime('%Y%m%d_%H%M%S')}_{a.label}.csv"
    rows = []

    def go(name, cmd, s):
        rows.append(run(a.ip, name, f"{cmd} sec={s}", s))
        keys = list(dict.fromkeys(k for r in rows for k in r))
        with open(path, "w", newline="") as f:   # after each test: a console that hangs loses nothing
            w = csv.DictWriter(f, keys)
            w.writeheader()
            w.writerows(rows)
        time.sleep(2)
        return rows[-1]

    ask(a.ip, "last")   # fails at once when the console does not listen; also pauses the replay buffer
    time.sleep(5)
    if a.s1b:
        s1b(a.ip, go, 5 if a.quick else 20)
        print(path)
        return
    go("base", "base", sec)
    go("base-idle", "base idle=1", idle)
    t4 = go("tcp-4k", "tcp kb=4", sec)
    t16 = go("tcp-16k", "tcp kb=16", sec)
    kb = 4 if t4.get("pc_kbps", 0) >= t16.get("pc_kbps", 0) else 16
    go("tcp-idle", f"tcp kb={kb} idle=1", idle)
    go("tcp-prio", f"tcp kb={kb} prio=47", sec)   # 0x2F: above the recording's converter
    go("tcp-long", f"tcp kb={kb}", long)
    go("base-again", "base", sec)                 # the game's scene may have changed meanwhile
    if not a.no_rec:
        print("recording starts")
        ask(a.ip, "rec")
        time.sleep(12)                            # the converter's first seconds are not typical
        try:
            go("rec-base", "base", sec)
            go("rec-tcp", f"tcp kb={kb}", sec)
        finally:
            ask(a.ip, "stop")
            print("recording stopped")
            time.sleep(8)                         # the file is saved
    # last: in HOME (2026-12-03) TCP fell from 228 to 15-80 KB/s in the tests after these
    for rate in (400, 800, 1200, 1600):
        go(f"udp-{rate}", f"udp rate={rate}", sec)
    go("tcp-after-udp", f"tcp kb={kb}", sec)
    print(path)


if __name__ == "__main__":
    main()
