#!/usr/bin/env python3
"""把生成的灯光预设装进游戏并载入（通过 GakuAutoTools HTTP）。

用法:
  python apply_lighting.py --preset AI_SOS_stage.json --name AI_SOS_stage
  python apply_lighting.py --preset AI_SOS_stage.json --name AI_SOS_stage --auto-gain

--auto-gain：不同摄影棚的场景亮度差异很大（霓虹街区很暗、教室/白天场景很亮），
预设里固定的 gain 在亮场景会“几乎看不出灯光”。开启后会自动比较「载入预设」与
「关闭预设灯」两帧的亮度差，把 gain 放大到灯光可见为止（写入预设并生效）。

默认路径:
  游戏根目录   $GAKU_GAME_ROOT 或 E:/学偶/gakumas
  预设目录     <游戏根>/GakuLoader/plugins/GakuLTM/presets
  AutoTools    http://127.0.0.1:17170
"""
import argparse
import json
import os
import subprocess
import urllib.request
from pathlib import Path

DEFAULT_GAME_ROOT = Path(os.environ.get("GAKU_GAME_ROOT", r"E:/学偶/gakumas"))
DEFAULT_URL = os.environ.get("GAKU_AUTOTOOLS_URL", "http://127.0.0.1:17170")

CAPTURE_CANDIDATES = [
    Path(__file__).resolve().parents[3] / "gakultm" / "tools" / "capture_win.ps1",
    Path(__file__).resolve().parents[2] / "tools" / "capture_win.ps1",
    Path(os.environ.get("GAKU_CAPTURE_PS1", "")) if os.environ.get("GAKU_CAPTURE_PS1") else None,
]


def call(base_url: str, name: str, arguments=None, timeout: float = 30.0):
    body = json.dumps({"name": name, "arguments": arguments or {}}).encode("utf-8")
    req = urllib.request.Request(base_url.rstrip("/") + "/call", data=body,
                                 headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def plugin_presets_dir(game_root: Path) -> Path:
    return game_root / "GakuLoader" / "plugins" / "GakuLTM" / "presets"


def capture_frame(out_png: Path) -> bool:
    for candidate in CAPTURE_CANDIDATES:
        if candidate and Path(candidate).exists():
            out_png.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run(
                ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                 "-File", str(candidate), "-Out", str(out_png)],
                check=False, capture_output=True, timeout=40,
            )
            return out_png.exists()
    return False


def frame_luma(path: Path):
    """返回画面中央区域的平均亮度（0-255）。"""
    try:
        import numpy as np
        from PIL import Image
    except Exception:  # noqa: BLE001
        return None
    a = np.asarray(Image.open(path).convert("L")).astype(float)
    h, w = a.shape
    return float(a[int(h * 0.2):int(h * 0.85), int(w * 0.2):int(w * 0.8)].mean())


def auto_gain(preset: dict, preset_path: Path, name: str, url: str,
              target_delta: float = 25.0, max_gain: float = 200.0) -> dict:
    """测量灯光对画面的实际贡献，迭代放大 gain 直到在当前场景里明显可见。

    做法：暂停 GakuMotion（避免人物动作污染帧差）→ 关灯拍一张基准帧 →
    开预设灯逐档放大 gain 并测「与关灯帧的平均亮度差」，差值达到 target 即停。
    """
    import time as _time
    import numpy as np
    from PIL import Image

    def cap(tag: str) -> Path:
        out = preset_path.parent / f"_autogain_{name}_{tag}.png"
        if not capture_frame(out):
            raise RuntimeError("找不到 capture_win.ps1，无法自动测光")
        return out

    def diff_luma(a_path: Path, b_path: Path) -> float:
        a = np.asarray(Image.open(a_path).convert("L")).astype(float)
        b = np.asarray(Image.open(b_path).convert("L")).astype(float)
        h, w = a.shape
        h0, h1, w0, w1 = int(h * 0.2), int(h * 0.85), int(h * 0.2), int(w * 0.8)
        return float(np.abs(a[h0:h1, w0:w1] - b[h0:h1, w0:w1]).mean())

    motion_resume = False
    try:
        if call(url, "motion.status").get("playback") == 1:
            call(url, "motion.transport", {"action": "pause"})
            motion_resume = True
            _time.sleep(0.8)
    except Exception:  # noqa: BLE001
        pass

    base_gain = float(preset.get("gain") or 14.0)
    call(url, "gakultm.preset_load", {"name": name})
    _time.sleep(1.0)
    call(url, "gakultm.reset")
    _time.sleep(1.2)
    off = cap("off")

    gain = base_gain
    measured = {}
    result = {"baseGain": base_gain, "targetDelta": target_delta}
    for attempt in range(4):
        call(url, "gakultm.preset_load", {"name": name})
        _time.sleep(0.8)
        call(url, "gakultm.gain", {"value": round(gain, 1)})
        _time.sleep(1.2)
        on = cap(f"on_{attempt}")
        delta = diff_luma(on, off)
        measured[round(gain, 1)] = round(delta, 2)
        if delta >= target_delta:
            break
        scale = min(3.0, max(1.3, target_delta / max(delta, 0.5)))
        gain = min(max_gain, gain * scale)
    result["measured"] = measured
    result["finalGain"] = round(gain, 1)
    if abs(gain - base_gain) > 0.05:
        preset["gain"] = round(gain, 1)
        preset_path.write_text(json.dumps(preset, ensure_ascii=False, indent=1), encoding="utf-8")
        call(url, "gakultm.gain", {"value": round(gain, 1)})
        _time.sleep(0.8)
        final = cap("final")
        result["deltaAfter"] = round(diff_luma(final, off), 2)
    else:
        result["deltaAfter"] = result["measured"][round(base_gain, 1)]
    if motion_resume:
        try:
            call(url, "motion.transport", {"action": "play"})
        except Exception:  # noqa: BLE001
            pass
    result["ok"] = True
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preset", required=True, help="生成的预设 JSON")
    ap.add_argument("--name", required=True, help="安装后的预设名（不含 .json）")
    ap.add_argument("--game-root", default=str(DEFAULT_GAME_ROOT))
    ap.add_argument("--url", default=DEFAULT_URL)
    ap.add_argument("--no-load", action="store_true", help="只复制，不调用 preset_load")
    ap.add_argument("--auto-gain", action="store_true", help="按场景亮度自动放大 gain")
    ap.add_argument("--target-delta", type=float, default=25.0)
    ap.add_argument("--max-gain", type=float, default=200.0)
    args = ap.parse_args()

    preset = json.loads(Path(args.preset).read_text(encoding="utf-8"))
    presets_dir = plugin_presets_dir(Path(args.game_root))
    if not presets_dir.exists():
        raise SystemExit(f"预设目录不存在: {presets_dir}")
    target = presets_dir / (args.name + ".json")
    preset["name"] = args.name
    target.write_text(json.dumps(preset, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"installed: {target} (tracks={len(preset.get('tracks', []))}, bpm={preset.get('bpm')})")
    if args.no_load:
        return
    try:
        print("scan:", call(args.url, "gakultm.scan"))
        print("load:", call(args.url, "gakultm.preset_load", {"name": args.name}))
        if args.auto_gain:
            info = auto_gain(preset, target, args.name, args.url,
                             target_delta=args.target_delta, max_gain=args.max_gain)
            print("auto-gain:", json.dumps(info, ensure_ascii=False))
        print("state:", {k: call(args.url, "gakultm.state").get(k) for k in ("version", "tracks", "gain", "beams")})
    except Exception as e:  # noqa: BLE001
        raise SystemExit(f"AutoTools 调用失败（游戏是否在运行？）: {e}")


if __name__ == "__main__":
    main()
