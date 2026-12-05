#!/usr/bin/env python3
"""AI 灯光时间轴一键流水线：GakuMotion 曲目 -> 音频分析 -> 生成预设 -> 安装并载入。

用法:
  python run_pipeline.py --motion SOS --style cyber --name AI_SOS_stage --base ../../presets/SOS_stage.json
  python run_pipeline.py --motion Hoshim --style warm --name AI_Hoshim --apply

会输出（默认在 out/ 下）:
  out/<name>.analysis.json
  out/<name>.preset.json
并（--apply 时）把预设安装到游戏 plugin presets 目录并调用 gakultm.preset_load。
"""
import argparse
import json
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import analyze_music  # noqa: E402
import generate_lighting  # noqa: E402
import apply_lighting  # noqa: E402

DEFAULT_MOTIONS = Path(r"E:/学偶/gakumas/GakuLoader/PluginData/gakumotion/motions")


def find_motion_dir(key: str, motions_root: Path) -> Path:
    if not motions_root.exists():
        raise SystemExit(f"曲目目录不存在: {motions_root}")
    candidates = []
    for d in motions_root.iterdir():
        if not d.is_dir():
            continue
        info = d / "info.json"
        title = ""
        if info.exists():
            try:
                title = json.loads(info.read_text(encoding="utf-8")).get("title", "")
            except Exception:  # noqa: BLE001
                title = ""
        if d.name == key or title == key or key.lower() in d.name.lower() or key.lower() in title.lower():
            candidates.append((d.name == key or title == key, d))
    if not candidates:
        raise SystemExit(f"找不到曲目: {key}（{motions_root}）")
    candidates.sort(key=lambda x: (not x[0], x[1].name))
    return candidates[0][1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--motion", required=True, help="GakuMotion 曲目名（目录名或 info.json 标题）")
    ap.add_argument("--motions-root", default=str(DEFAULT_MOTIONS))
    ap.add_argument("--base", default=str(HERE.parent.parent / "presets" / "SOS_stage.json"))
    ap.add_argument("--style", default="cyber", choices=sorted(generate_lighting.STYLES.keys()))
    ap.add_argument("--name", default=None)
    ap.add_argument("--out-dir", default=str(HERE / "out"))
    ap.add_argument("--apply", action="store_true", help="安装到游戏并载入")
    ap.add_argument("--auto-gain", action="store_true", help="按当前摄影棚亮度自动放大 gain")
    ap.add_argument("--url", default=apply_lighting.DEFAULT_URL)
    args = ap.parse_args()

    motion_dir = find_motion_dir(args.motion, Path(args.motions_root))
    wav = motion_dir / "song.wav"
    if not wav.exists():
        raise SystemExit(f"曲目缺少 song.wav: {motion_dir}")
    name = args.name or f"AI_{motion_dir.name}_{args.base and Path(args.base).stem}"
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    t0 = time.time()
    analysis = analyze_music.analyze(wav)
    analysis_path = out_dir / f"{name}.analysis.json"
    analysis_path.write_text(json.dumps(analysis, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"[1/3] analyzed {motion_dir.name}: bpm={analysis['bpm']} duration={analysis['duration']}s "
          f"beats={len(analysis['beats'])} sections={len(analysis['sections'])} ({time.time()-t0:.1f}s)")

    # 直接复用 generate_lighting 的函数逻辑
    preset = json.loads(Path(args.base).read_text(encoding="utf-8"))
    colors = generate_lighting.section_colors(analysis, args.style)
    rigs = {r.get("name"): r for r in preset.get("rig", [])}
    tracks = []
    for track in preset.get("tracks", []):
        rig = rigs.get(track.get("name"), {})
        role = generate_lighting.track_role(track.get("name", ""), "key")
        base_rotation = rig.get("rotation", [0, 0, 0])
        if not isinstance(base_rotation, list) or len(base_rotation) != 3:
            base_rotation = [0, 0, 0]
        new_track = dict(track)
        new_track["keys"] = generate_lighting.build_track_keys(track, analysis, colors, role, base_rotation)
        new_track["color"] = generate_lighting.color_at(colors, 0.0, role)
        tracks.append(new_track)
    preset["name"] = name
    preset["bpm"] = analysis["bpm"]
    preset["beatOffset"] = analysis["beatOffset"]
    preset["style"] = args.style
    preset["tracks"] = tracks
    preset_path = out_dir / f"{name}.preset.json"
    preset_path.write_text(json.dumps(preset, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"[2/3] generated {preset_path} (tracks={len(tracks)}, keys/track={len(tracks[0]['keys']) if tracks else 0})")

    if args.apply:
        presets_dir = apply_lighting.plugin_presets_dir(Path(apply_lighting.DEFAULT_GAME_ROOT))
        presets_dir.mkdir(parents=True, exist_ok=True)
        target = presets_dir / (name + ".json")
        target.write_text(json.dumps(preset, ensure_ascii=False, indent=1), encoding="utf-8")
        try:
            print("[3/3] scan:", apply_lighting.call(args.url, "gakultm.scan"))
            print("[3/3] load:", apply_lighting.call(args.url, "gakultm.preset_load", {"name": name}))
            if args.auto_gain:
                info = apply_lighting.auto_gain(preset, target, name, args.url)
                print("[3/3] auto-gain:", json.dumps(info, ensure_ascii=False))
            state = apply_lighting.call(args.url, "gakultm.state")
            print("[3/3] state:", {k: state.get(k) for k in ("version", "tracks", "beams")})
        except Exception as e:  # noqa: BLE001
            raise SystemExit(f"AutoTools 调用失败（游戏是否在运行？）: {e}")
    else:
        print(f"[3/3] skipped apply; use --apply to install (preset dir: {apply_lighting.plugin_presets_dir(Path(apply_lighting.DEFAULT_GAME_ROOT))})")


if __name__ == "__main__":
    main()
