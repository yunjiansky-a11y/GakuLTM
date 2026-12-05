# AI 灯光时间轴（GakuMotion × GakuLTM）

用 AI 分析 GakuMotion 曲目音频，自动生成 GakuLTM 灯光时间轴预设，并在游戏内应用。

整条链路：

```
GakuMotion 曲目 (song.wav / info.json)
        │  analyze_music.py        ← 节拍 / 能量 / 段落
        ▼
analysis.json
        │  generate_lighting.py   ← 每拍关键帧 + 段落配色 + 扫光
        ▼
AI_<曲名>.preset.json
        │  apply_lighting.py / run_pipeline.py --apply
        ▼
<游戏>/GakuLoader/plugins/GakuLTM/presets/AI_<曲名>.json → gakultm.preset_load
```

## 原理

1. **分析**：16 kHz 单声道 → STFT 频谱 → onset 通量 → 自相关测 BPM → 折叠求拍点相位 → 每拍能量 → 4 拍小节分段
2. **生成**：复用基础预设灯位；每拍一帧，亮度 = 基础强度 × (0.55 + 1.15×能量) × 小节首拍脉冲；颜色按段落主题；Side/Back/Top 每两拍扫动
3. **播放**：GakuLTM 每帧取 GakuMotion 播放时间，对关键帧插值后写 Light（intensity/color/rotation）
4. **AI 闭环**：GakuAutoTools MCP 暴露 `motion.*` + `gakultm.*`，AI 可 load/seek/play + 载入预设 + 抓帧验证

## 不同摄影棚亮度差异（--auto-gain）

亮场景（教室/海边）有烘焙光照，固定 gain 14 的预设叠加灯光会很弱，看起来“没效果”。
用 `--auto-gain` 自动测光并放大 gain（暂停动作 → 关灯基准 → 逐档放大到可见）：

```bash
python run_pipeline.py --motion SOS --name AI_SOS_stage --apply --auto-gain
```

明亮摄影棚实测：gain 14 → 35.9（开/关灯亮度差 9.8 → 35.1）。

## 依赖

- Python 3.10+，`numpy`
- 游戏在运行，GakuAutoTools 可访问（默认 `http://127.0.0.1:17170`）
- GakuMotion 曲目放在 `<游戏>/GakuLoader/PluginData/gakumotion/motions/<曲目>/`（含 `song.wav`）

## 一键跑

```bash
cd tools/ai_lighting
python run_pipeline.py --motion SOS --style cyber --name AI_SOS_stage --apply
```

输出：
- `out/AI_SOS_stage.analysis.json`（BPM、拍点、能量、段落）
- `out/AI_SOS_stage.preset.json`（GakuLTM 预设）
- 游戏内已载入该预设（`--apply`）

## 分步跑

```bash
python analyze_music.py --motion-dir "E:/.../motions/SOS" --out sos.analysis.json
python generate_lighting.py --analysis sos.analysis.json --base ../../presets/SOS_stage.json \
    --style cyber --name AI_SOS_stage --out AI_SOS_stage.json
python apply_lighting.py --preset AI_SOS_stage.json --name AI_SOS_stage
```

- `--style cyber|warm`：主题配色
- `--base`：基础预设（复用灯位结构；摄影棚用 `SOS_stage.json`，Live 用 `SOS_live.json`）

## 生成规则

| 轨道 | 行为 |
| --- | --- |
| Key | 亮度跟随每拍能量，小节第一拍额外脉冲 |
| Side / Back / Top | 每两拍左右扫动（rot），颜色按段落主题 |
| Floor | 段落主题色 + 能量亮度 |
| Face | 暖色恒定补光 |

段落由 4 拍一小节的能量统计聚成 `low / mid / high`，配色在段落边界交叉淡化。

## 通过 MCP 让 AI 直接操作（GakuAutoTools）

GakuAutoTools 自带 stdio MCP server，把插件注册的 AutoTools 暴露给任何 MCP 客户端：

```json
{
  "mcpServers": {
    "gaku-autotools": {
      "command": "python",
      "args": ["<path-to-GakuAutoTools>/python/gaku_mcp_server.py"],
      "env": { "GAKU_AUTOTOOLS_PORT": "17170" }
    }
  }
}
```

暴露的相关工具（注册名 → MCP 名）：

| 注册名 | MCP 名 | 用途 |
| --- | --- | --- |
| `gakultm.scan` | `gaku_gakultm_scan` | 扫描场景灯 |
| `gakultm.preset_load` | `gaku_gakultm_preset_load` | 载入预设 |
| `gakultm.state` | `gaku_gakultm_state` | 插件状态（版本/轨道数） |
| `gakultm.actor_light` | `gaku_gakultm_actor_light` | 人物附加光 |
| `motion.status` | `gaku_motion_status` | 播放状态 / 当前时间 / 时长 |
| `motion.list` | `gaku_motion_list` | 曲目列表 |
| `motion.load` | `gaku_motion_load` | 加载曲目 |
| `motion.transport` | `gaku_motion_transport` | 播放/暂停/seek/倍速 |
| `diag.face` | `gaku_diag_face` | 表情诊断 |

AI 典型流程：

1. `gaku_motion_list` → 找曲目 key
2. 读曲目目录 `song.wav`，跑 `analyze_music.py` + `generate_lighting.py`
3. 写预设到 plugin presets 目录，`gaku_gakultm_preset_load` 载入
4. `gaku_motion_load` + `gaku_motion_transport play` → 跟随播放验证
5. `gaku_capture_window` 抓帧对比不同时间点的灯光

## 实测记录（v0.2.0-rc.1）

GakuMotion v0.2.0-rc.1 已注册 `motion.*` AutoTools 工具，实测通过：

- `motion.load SOS` → 时长 131.8s
- `motion.transport play` → 时间 1.99 → 5.47s 递增
- `motion.transport seek 20` → 时间 21.98s
- 同时 `gakultm.state.motion` = `{"connected":true,"state":"playing","time":22.38,"duration":131.8}`，
  灯光时间轴与播放时间同步

## 注意

- 生成的是 GakuLTM 预设 JSON，不会改动 GakuMotion 的曲目/动作数据
- Live 与摄影棚灯光模式不同，Live 请用 `SOS_live.json` 作为 base
- 生成预设不影响原有预设；确认满意后再考虑保存为正式预设
