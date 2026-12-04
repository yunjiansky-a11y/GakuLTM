#!/usr/bin/env python3
"""把生成的灯光预设装进游戏并载入（通过 GakuAutoTools HTTP）。

用法:
  python apply_lighting.py --preset AI_SOS_stage.json --name AI_SOS_stage [--no-load]

默认路径:
  游戏根目录   $GAKU_GAME_ROOT 或 E:/学偶/gakumas
  预设目录     <游戏根>/GakuLoader/plugins/GakuLTM/presets
  AutoTools    http://127.0.0.1:17170
"""
import argparse
import json
import os
import shutil
import urllib.request
from pathlib import Path

DEFAULT_GAME_ROOT = Path(os.environ.get("GAKU_GAME_ROOT", r"E:/学偶/gakumas"))
DEFAULT_URL = os.environ.get("GAKU_AUTOTOOLS_URL", "http://127.0.0.1:17170")


def call(base_url: str, name: str, arguments=None, timeout: float = 30.0):
    body = json.dumps({"name": name, "arguments": arguments or {}}).encode("utf-8")
    req = urllib.request.Request(base_url.rstrip("/") + "/call", data=body,
                                 headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def plugin_presets_dir(game_root: Path) -> Path:
    return game_root / "GakuLoader" / "plugins" / "GakuLTM" / "presets"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preset", required=True, help="生成的预设 JSON")
    ap.add_argument("--name", required=True, help="安装后的预设名（不含 .json）")
    ap.add_argument("--game-root", default=str(DEFAULT_GAME_ROOT))
    ap.add_argument("--url", default=DEFAULT_URL)
    ap.add_argument("--no-load", action="store_true", help="只复制，不调用 preset_load")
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
        print("state:", {k: call(args.url, "gakultm.state").get(k) for k in ("version", "tracks", "beams")})
    except Exception as e:  # noqa: BLE001
        raise SystemExit(f"AutoTools 调用失败（游戏是否在运行？）: {e}")


if __name__ == "__main__":
    main()
