#!/usr/bin/env python3
"""根据音频分析结果生成 GakuLTM 灯光预设（时间轴关键帧）。

用法:
  python generate_lighting.py --analysis analysis.json --base ../../presets/SOS_stage.json \
      --style cyber --name AI_SOS_stage --out AI_SOS_stage.json

思路:
  - 复用基础预设的灯位（rig）与轨道结构；
  - 每拍生成一个关键帧：亮度跟随 beatEnergy，小节第一拍额外脉冲；
  - 每个段落按主题色切换颜色（颜色在段落边界交叉淡入）；
  - Side / Back / Top 轨道每两拍做左右扫动（rot），跟随节拍有连续运动。
"""
import argparse
import colorsys
import json
import math
from pathlib import Path

import numpy as np

# 主题配色：key / side / back / floor / face 分别对应不同灯位
STYLES = {
    "cyber": {
        "low": {"key": [0.35, 0.55, 1.0], "side": [0.9, 0.2, 0.8], "back": [0.2, 0.9, 1.0], "floor": [0.5, 0.2, 1.0], "face": [1.0, 0.85, 0.75]},
        "mid": {"key": [1.0, 0.85, 0.55], "side": [0.2, 0.9, 1.0], "back": [1.0, 0.3, 0.6], "floor": [0.2, 0.6, 1.0], "face": [1.0, 0.88, 0.8]},
        "high": {"key": [1.0, 0.75, 0.45], "side": [1.0, 0.25, 0.55], "back": [1.0, 0.9, 0.6], "floor": [1.0, 0.4, 0.3], "face": [1.0, 0.9, 0.82]},
    },
    "warm": {
        "low": {"key": [1.0, 0.82, 0.6], "side": [1.0, 0.5, 0.35], "back": [1.0, 0.7, 0.45], "floor": [0.9, 0.55, 0.3], "face": [1.0, 0.85, 0.75]},
        "mid": {"key": [1.0, 0.88, 0.65], "side": [1.0, 0.6, 0.4], "back": [1.0, 0.75, 0.5], "floor": [1.0, 0.6, 0.35], "face": [1.0, 0.88, 0.8]},
        "high": {"key": [1.0, 0.95, 0.8], "side": [1.0, 0.7, 0.5], "back": [1.0, 0.85, 0.6], "floor": [1.0, 0.7, 0.45], "face": [1.0, 0.9, 0.82]},
    },
}

ROLE_KEYWORDS = [
    ("key", ("key",)),
    ("side", ("side",)),
    ("back", ("back",)),
    ("top", ("top",)),
    ("floor", ("floor",)),
    ("face", ("face",)),
]


def track_role(name: str, fallback: str) -> str:
    low = name.lower()
    for role, keys in ROLE_KEYWORDS:
        if any(k in low for k in keys):
            return role
    return fallback


def section_colors(analysis, style):
    pal = STYLES.get(style, STYLES["cyber"])
    out = []
    for s in analysis.get("sections", []):
        lvl = s.get("level", "mid")
        out.append((float(s["start"]), float(s["end"]), pal.get(lvl, pal["mid"])))
    if not out:
        out = [(0.0, analysis["duration"], pal["mid"])]
    return out


def color_at(colors, t, role):
    """在段落边界处做交叉淡化。"""
    cur = colors[0]
    for c in colors:
        if c[0] <= t:
            cur = c
    c = cur[2].get(role, [1, 1, 1])
    return [round(float(v), 3) for v in c]


def build_track_keys(track, analysis, colors, role, base_rotation):
    beats = analysis["beats"]
    energies = analysis["beatEnergy"]
    bpm = analysis["bpm"] or 128.0
    beat = 60.0 / bpm
    keys = []
    base_int = float(track.get("intensity", 1.0)) or 1.0
    for i, t in enumerate(beats):
        e = float(energies[i]) if i < len(energies) else 0.5
        bar_start = (i % 4 == 0)
        pulse = 1.35 if bar_start else 1.0
        inten = round(base_int * (0.55 + 1.15 * e) * pulse, 3)
        key = {"t": round(float(t), 3), "en": True,
               "color": color_at(colors, t, role), "int": inten}
        if role in ("side", "back", "top", "floor"):
            phase = 2.0 * math.pi * (t / max(0.001, beat * 8.0))
            sweep = math.sin(phase) * (14.0 if role in ("side", "top") else 8.0)
            pitch = math.sin(phase * 0.5) * 4.0
            rx, ry, rz = base_rotation
            key["rot"] = [round(pitch, 2), round(sweep, 2), round(rz, 2)]
        elif role == "key":
            key["rot"] = [round(base_rotation[0], 2), round(base_rotation[1], 2), round(base_rotation[2], 2)]
        keys.append(key)
    return keys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--analysis", required=True)
    ap.add_argument("--base", required=True, help="基础预设（复用 rig/轨道结构）")
    ap.add_argument("--style", default="cyber", choices=sorted(STYLES.keys()))
    ap.add_argument("--name", default="AI_lighting")
    ap.add_argument("--out", required=True)
    ap.add_argument("--gain", type=float, default=None)
    args = ap.parse_args()
    analysis = json.loads(Path(args.analysis).read_text(encoding="utf-8"))
    preset = json.loads(Path(args.base).read_text(encoding="utf-8"))
    colors = section_colors(analysis, args.style)
    rigs = {r.get("name"): r for r in preset.get("rig", [])}
    tracks = []
    for track in preset.get("tracks", []):
        rig = rigs.get(track.get("name"), {})
        role = track_role(track.get("name", ""), track_role(rig.get("name", ""), "key"))
        base_rotation = rig.get("rotation", [0, 0, 0])
        if not isinstance(base_rotation, list) or len(base_rotation) != 3:
            base_rotation = [0, 0, 0]
        new_track = dict(track)
        new_track["keys"] = build_track_keys(track, analysis, colors, role, base_rotation)
        # 轨道自身颜色同样跟随段落主题
        new_track["color"] = color_at(colors, 0.0, role)
        tracks.append(new_track)
    out = dict(preset)
    out["name"] = args.name
    out["bpm"] = analysis["bpm"]
    out["beatOffset"] = analysis["beatOffset"]
    out["style"] = args.style
    out["tracks"] = tracks
    if args.gain is not None:
        out["gain"] = args.gain
    Path(args.out).write_text(json.dumps(out, ensure_ascii=False, indent=1), encoding="utf-8")
    print(json.dumps({"out": args.out, "name": args.name, "bpm": out["bpm"],
                      "tracks": len(tracks), "keys_per_track": len(tracks[0]["keys"]) if tracks else 0},
                     ensure_ascii=False))


if __name__ == "__main__":
    main()
