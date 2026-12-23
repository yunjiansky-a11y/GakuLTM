"""Build the Windows x64 plugin into dist without touching the game."""
import shutil
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parent
plugins = root / "dist" / "GakuLoader" / "plugins"
plugins.mkdir(parents=True,exist_ok=True)
subprocess.run([sys.executable, "-m", "ziglang", "c++", "-target", "x86_64-windows-gnu",
                "-std=c++20", "-O2", "-shared", "-s", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
                "-Iinclude", "-o", str(plugins / "GakuLTM.dll"), "src/GakuLTM.cpp", "src/GkArtNet.cpp", "-lws2_32",
                "-lkernel32", "-luser32"],check=True,cwd=root)
shutil.copytree(root / "ui", plugins / "GakuLTM.UI", dirs_exist_ok=True)
shutil.copytree(root / "presets", root / "dist" / "presets", dirs_exist_ok=True)
for name in ("README.md","LICENSE","GakuMotion-LICENSE.txt"):
    shutil.copy2(root / name,root / "dist" / name)
