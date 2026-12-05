#!/usr/bin/env python3
"""Read-only GakuLTM log analyser: crashes / perf windows / scene changes / log rate.

Usage (Windows bundled python):
    python tests/analyze_stability_log.py
    python tests/analyze_stability_log.py --log "E:/.../GakuLTM.log" --tail-sessions 3

It only reads the log file; it never touches the running game.
"""
from __future__ import annotations

import argparse
import re
import statistics
import sys
from collections import Counter
from pathlib import Path

DEFAULT_LOG = Path(r"E:/学偶/gakumas/GakuLoader/plugins/GakuLTM.log")
LINE_RE = re.compile(r"^(\d\d:\d\d:\d\d)\.(\d+) \[LTM\] (.*)$")
KV_RE = re.compile(r"(\w+)=(-?[\d.]+)")

PERF_KEYS = (
    "tickGapP95Ms",
    "tickGapP99Ms",
    "tickGapMaxMs",
    "tickWorkP95Ms",
    "tickWorkP99Ms",
    "tickWorkMaxMs",
    "beamTotalMs",
)


def parse(path: Path):
    rows = []  # (time, message)
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = LINE_RE.match(raw)
        if m:
            rows.append((f"{m.group(1)}.{m.group(2)}", m.group(3)))
    return rows


def split_sessions(rows):
    sessions, cur = [], []
    for t, msg in rows:
        cur.append((t, msg))
        if msg == "runtime ready":
            sessions.append(cur)
            cur = []
    if cur:
        sessions.append(cur)
    return sessions


def pct(values, p):
    if not values:
        return 0.0
    values = sorted(values)
    idx = max(0, min(len(values) - 1, int(round(p * (len(values) - 1)))))
    return values[idx]


def report_perf(session):
    windows = []
    for _t, msg in session:
        if msg.startswith("perf window"):
            windows.append({k: float(v) for k, v in KV_RE.findall(msg)})
    print(f"  perf windows: {len(windows)}")
    if not windows:
        return
    for key in PERF_KEYS:
        vals = [w[key] for w in windows if key in w]
        if not vals:
            continue
        print(
            f"    {key:<14} n={len(vals):3d} median={statistics.median(vals):9.3f} "
            f"p90={pct(vals, 0.9):9.3f} max={max(vals):9.3f}"
        )


def report_crash(rows):
    crash_idx = [i for i, (_t, msg) in enumerate(rows) if "CRASH" in msg]
    print(f"\n[crashes] total={len(crash_idx)}")
    for idx in crash_idx:
        t = rows[idx][0]
        ctx = [m for _tt, m in rows[max(0, idx - 8):idx] if "panel method" not in m]
        print(f"  {t}  last-context:")
        for line in ctx[-4:]:
            print(f"    {line[:140]}")


def report_scene(session):
    changes = [(t, m) for t, m in session if m.startswith("scene changed")]
    print(f"\n[scene changes in session] {len(changes)}")
    for t, m in changes[:12]:
        print(f"  {t}  {m[:120]}")
    if len(changes) > 12:
        print(f"  ... {len(changes) - 12} more")


def report_log_rate(session):
    per_min = Counter(t[:5] for t, _m in session)
    print("\n[lines per minute in session]")
    for minute in sorted(per_min):
        print(f"  {minute}  {per_min[minute]}")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--log", default=str(DEFAULT_LOG), help="path to GakuLTM.log")
    ap.add_argument("--tail-sessions", type=int, default=1, help="how many recent sessions to print in detail")
    args = ap.parse_args(argv)

    path = Path(args.log)
    if not path.is_file():
        print(f"log not found: {path}", file=sys.stderr)
        return 2
    rows = parse(path)
    print(f"log: {path}  lines={len(rows)}  last={rows[-1][0] if rows else '-'}")
    report_crash(rows)
    sessions = split_sessions(rows)
    print(f"\nsessions: {len(sessions)}")
    for session in sessions[-max(1, args.tail_sessions):]:
        start = session[0][0]
        print(f"\n=== session starting {start} ({len(session)} lines) ===")
        report_perf(session)
        report_scene(session)
        report_log_rate(session)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
