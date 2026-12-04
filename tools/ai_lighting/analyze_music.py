#!/usr/bin/env python3
"""分析 GakuMotion 曲目音频，输出 BPM / 拍点 / 能量 / 段落，供 AI 灯光生成使用。

用法:
  python analyze_music.py --motion-dir "E:/.../motions/SOS" --out analysis.json
  python analyze_music.py --wav "E:/.../SONG.wav" --out analysis.json

输出 JSON:
  {
    "source": "...",
    "duration": 128.8,
    "bpm": 136.2,
    "beatOffset": 0.015,
    "beats": [0.015, 0.455, ...],
    "beatEnergy": [0.32, 0.51, ...],          # 与 beats 等长，归一化 0..1
    "sections": [{"start":0,"end":16.5,"level":"low","energy":0.2}, ...]
  }
"""
import argparse
import json
import math
import wave
from pathlib import Path

import numpy as np


def load_wav_mono(path: Path, target_sr: int = 16000):
    w = wave.open(str(path), "rb")
    sr, ch, sw, n = w.getframerate(), w.getnchannels(), w.getsampwidth(), w.getnframes()
    raw = w.readframes(n)
    w.close()
    if sw == 2:
        a = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
    elif sw == 4:
        a = np.frombuffer(raw, dtype="<i4").astype(np.float32) / 2147483648.0
    else:
        a = np.frombuffer(raw, dtype=np.uint8).astype(np.float32) / 128.0 - 1.0
    if ch > 1:
        a = a.reshape(-1, ch).mean(axis=1)
    # 降采样到 target_sr（简单抽取，够做节拍分析）
    step = max(1, int(round(sr / target_sr)))
    return a[::step], sr // step


def onset_flux(a: np.ndarray, sr: int):
    win = max(64, int(sr * 0.046))
    hop = max(16, int(sr * 0.0116))
    frames = 1 + max(0, (len(a) - win) // hop)
    idx = np.arange(win)[None, :] + hop * np.arange(frames)[:, None]
    spec = np.abs(np.fft.rfft(a[idx] * np.hanning(win)[None, :], axis=1))
    spec = np.log1p(spec * 10.0)
    flux = np.concatenate([[0.0], np.maximum(0.0, np.diff(spec, axis=0)).sum(axis=1)])
    flux = (flux - flux.mean()) / (flux.std() + 1e-9)
    return flux, sr / hop


def estimate_tempo(flux: np.ndarray, fps: float):
    """自相关估计 BPM，再用网格折叠估计拍点相位。"""
    n = len(flux)
    x = flux - flux.mean()
    ac = np.fft.irfft(np.abs(np.fft.rfft(x, 2 * n)) ** 2)[:n]
    ac = ac / (ac[0] + 1e-9)
    min_lag = int(fps * 60.0 / 200.0)
    max_lag = int(fps * 60.0 / 60.0)
    seg = ac[min_lag:max_lag]
    lag = int(np.argmax(seg)) + min_lag
    # 抛物线插值细化
    if 0 < lag < len(ac) - 1:
        y0, y1, y2 = ac[lag - 1], ac[lag], ac[lag + 1]
        denom = (y0 - 2 * y1 + y2)
        if abs(denom) > 1e-9:
            lag = lag + 0.5 * (y0 - y2) / denom
    bpm = 60.0 * fps / lag
    beat = 60.0 / bpm
    duration = n / fps
    # 相位：把拍点网格折叠到 flux 上，取平均最强的相位
    best_phase, best_score = 0.0, -1e9
    for phase in np.arange(0.0, beat, 0.005):
        ts = np.arange(phase, duration - 0.03, beat)
        fi = np.clip((ts * fps).astype(int), 0, n - 1)
        if len(fi) < 8:
            continue
        score = float(flux[fi].mean())
        if score > best_score:
            best_score, best_phase = score, float(phase)
    return float(bpm), best_phase, duration


def beat_energy(flux: np.ndarray, fps: float, beats: np.ndarray, duration: float):
    out = []
    for t in beats:
        lo = int(max(0, (t - 0.05) * fps))
        hi = int(min(len(flux), (t + 0.12) * fps))
        out.append(float(flux[lo:hi].mean()) if hi > lo else 0.0)
    arr = np.asarray(out, dtype=np.float32)
    lo, hi = np.percentile(arr, 5), np.percentile(arr, 95)
    arr = np.clip((arr - lo) / (hi - lo + 1e-9), 0.0, 1.0)
    return arr.tolist()


def detect_sections(beats, energies, bpm):
    """按 4 拍一小节统计能量，粗分 low/mid/high 段落。"""
    beat = 60.0 / bpm
    bars = []
    for i in range(0, len(beats), 4):
        chunk = energies[i:i + 4]
        bars.append(float(np.mean(chunk)) if chunk else 0.0)
    if not bars:
        return []
    med = float(np.median(bars))
    levels = ["low" if b < med * 0.8 else ("high" if b > med * 1.2 else "mid") for b in bars]
    sections = []
    for i, lvl in enumerate(levels):
        start = beats[i * 4]
        end = beats[min(len(beats) - 1, (i + 1) * 4)] if (i + 1) * 4 < len(beats) else (beats[-1] + beat)
        if sections and sections[-1]["level"] == lvl:
            sections[-1]["end"] = round(float(end), 3)
        else:
            sections.append({"start": round(float(start), 3), "end": round(float(end), 3),
                             "level": lvl, "energy": round(bars[i], 3)})
    # 合并过短段落（<2 小节）
    merged = []
    for s in sections:
        if merged and (s["end"] - s["start"]) < beat * 4 * 2 and len(merged) >= 1:
            merged[-1]["end"] = s["end"]
        else:
            merged.append(s)
    return merged


def analyze(wav_path: Path, target_sr: int = 16000):
    a, sr = load_wav_mono(wav_path, target_sr)
    flux, fps = onset_flux(a, sr)
    bpm, phase, duration = estimate_tempo(flux, fps)
    beat = 60.0 / bpm
    beats = np.arange(phase, duration - 0.03, beat)
    energies = beat_energy(flux, fps, beats, duration)
    sections = detect_sections(list(beats), energies, bpm)
    return {
        "source": str(wav_path),
        "duration": round(float(duration), 3),
        "bpm": round(float(bpm), 2),
        "beatOffset": round(float(phase), 3),
        "beats": [round(float(t), 3) for t in beats],
        "beatEnergy": [round(float(e), 4) for e in energies],
        "sections": sections,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--motion-dir", help="GakuMotion 曲目目录（含 song.wav）")
    ap.add_argument("--wav", help="直接指定 wav")
    ap.add_argument("--out", required=True, help="输出 analysis.json")
    args = ap.parse_args()
    if args.motion_dir:
        wav = Path(args.motion_dir) / "song.wav"
    elif args.wav:
        wav = Path(args.wav)
    else:
        ap.error("需要 --motion-dir 或 --wav")
    if not wav.exists():
        ap.error(f"找不到音频: {wav}")
    analysis = analyze(wav)
    Path(args.out).write_text(json.dumps(analysis, ensure_ascii=False, indent=1), encoding="utf-8")
    print(json.dumps({"out": args.out, "bpm": analysis["bpm"], "duration": analysis["duration"],
                      "beats": len(analysis["beats"]), "sections": len(analysis["sections"])},
                     ensure_ascii=False))


if __name__ == "__main__":
    main()
