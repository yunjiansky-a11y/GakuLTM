# AI 自动生成灯光时间轴

用 AI（任意支持 MCP 的客户端）通过 **GakuAutoTools MCP** 分析 GakuMotion 曲目音频，
自动生成 GakuLTM 灯光时间轴并载入游戏。

```
GakuMotion 曲目 song.wav
   │ analyze_music.py        节拍 / 能量 / 段落
   ▼
analysis.json
   │ generate_lighting.py    每拍关键帧 + 段落配色 + 扫光
   ▼
AI_<曲名>.json
   │ tools/ai_lighting/apply_lighting.py（或 MCP: gaku_gakultm_preset_load）
   ▼
游戏中生效，随 GakuMotion 时间轴播放
```

## 0. 自动打轴的原理

1. **音频分析**（`analyze_music.py`）
   - 降采样到 16 kHz 单声道；短时傅里叶变换得到频谱，计算 **onset 通量**（频谱能量正向差分之和）
   - 对通量做**自相关**找节拍周期 → BPM；再把拍点网格折叠到通量上取平均最强的相位 → `beatOffset`
   - 每个拍点附近取通量均值 → 该拍能量（0..1 归一化）
   - 按 4 拍一小节统计能量，聚成 `low / mid / high` 段落
2. **灯光关键帧生成**（`generate_lighting.py`）
   - 复用基础预设的灯位（rig）与轨道结构
   - 每拍一个关键帧：`intensity = 基础强度 × (0.55 + 1.15 × 该拍能量) ×（小节首拍 1.35 脉冲）`
   - 颜色按段落主题色切换（段落边界交叉淡化）；Side/Back/Top 每两拍做正弦左右扫动
   - 写入预设 `bpm` / `beatOffset`，供插件做节拍相关计算
3. **播放求值**（GakuLTM 插件）
   - 每帧从 GakuMotion 传输层取播放时间（`gakultm.state.motion.time`）
   - 对每条轨道的关键帧做插值 → 写 Light 的 intensity / color / rotation
   - 因此播放、暂停、seek 时灯光都与 GakuMotion 时间轴同轴
4. **AI 闭环**（MCP）
   - GakuAutoTools 把 `gakumotion.*` / `gakultm.*` 暴露成 MCP 工具
   - AI 流程：`motion.list` → 分析音频 → 生成预设 → `gakultm.preset_load` →
     `motion.load/transport` 播放 → 抓帧验证

## 1. 目录与依赖

- `tools/ai_lighting/analyze_music.py` — 音频分析（numpy）
- `tools/ai_lighting/generate_lighting.py` — 生成 GakuLTM 预设
- `tools/ai_lighting/apply_lighting.py` — 安装预设并调用 `gakultm.preset_load`
- `tools/ai_lighting/run_pipeline.py` — 一键流水线
- Python 3.10+、numpy；游戏运行中、GakuAutoTools 可用（默认 `http://127.0.0.1:17170`）

## 2. 一键生成并应用

```bash
cd tools/ai_lighting
python run_pipeline.py --motion SOS --style cyber --name AI_SOS_stage --apply
```

可选 `--base ../../presets/SOS_live.json`（Live 用干净灯预设做底）、`--style cyber|warm`。

生成规则：每拍一个关键帧，亮度跟随该拍能量、小节第一拍加脉冲；Side/Back/Top 每两拍左右扫动；
颜色按 4 拍小节的能量分段（low/mid/high）切换，并在段落边界交叉淡化。

## 3. MCP 接入（AI 直接操作游戏）

GakuAutoTools 自带 stdio MCP server，插件工具自动暴露给 MCP 客户端：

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

GakuLTM 暴露的相关工具（注册名 → MCP 名）：

| 注册名 | MCP 名 | 用途 |
| --- | --- | --- |
| `gakultm.scan` | `gaku_gakultm_scan` | 扫描场景灯 |
| `gakultm.preset_load` | `gaku_gakultm_preset_load` | 载入预设（含 AI 生成的） |
| `gakultm.state` | `gaku_gakultm_state` | 版本 / 轨道数 / GakuMotion 时间轴状态 |
| `gakultm.actor_light` | `gaku_gakultm_actor_light` | 人物附加光 |
| `gakultm.gain` | `gaku_gakultm_gain` | 全局亮度 |
| `screenshot.capture_3d` | `gaku_screenshot_3d` | 抓帧验证 |

AI 典型流程：

1. 读取曲目目录 `song.wav`，运行 `analyze_music.py`
2. 运行 `generate_lighting.py` 生成预设，写入游戏 `plugins/GakuLTM/presets/`
3. MCP 调 `gaku_gakultm_scan` → `gaku_gakultm_preset_load`
4. `gaku_gakultm_state` 确认 track 数；用 `gaku_capture_window` / `gaku_screenshot_3d` 抓不同时间点画面验证变化

## 4. 与 GakuMotion 播放联动（已实测）

- GakuLTM 绑定 GakuMotion 播放时间码：`gakultm.state.motion` 可读到 `connected/time/duration/state`
- 预设关键帧按同一时间轴求值，Live / 摄影棚预览中播放、暂停、seek 灯光都会跟随
- 使用带 **GakuAutoTools Adapter** 的 GakuMotion 构建（**v0.2.0-rc.1 已实测通过**）时，
  MCP 额外暴露：
  - `gaku_motion_list` — 曲目列表
  - `gaku_motion_status` — 播放状态 / 当前时间 / 时长
  - `gaku_motion_load` — 加载曲目（`motion_key`，如 `SOS`）
  - `gaku_motion_transport` — `play` / `pause` / `stop` / `seek` / `speed`
- 实测链路：`motion.load SOS`（131.8s）→ `motion.transport play` → 时间 1.99→5.47s 递增 →
  `seek 20` → 时间 21.98s；同一时刻 `gakultm.state.motion.time`（22.38）与 GakuMotion 一致，
  说明灯光时间轴确实跟随播放时间。

## 4.5 不同摄影棚亮度差异 / 自动增益

同一套预设在不同摄影棚的可见度差别很大：霓虹街区是暗场，灯光很明显；教室、海边等
白天场景本身有烘焙光照，叠加的实时灯相对很弱，看起来像“没效果”。

实测（同一 AI 预设，明亮摄影棚，暂停动作后对比「开灯 vs 关灯」画面平均亮度差）：

| gain | 14 | 40 | 80 | 120 |
| --- | --- | --- | --- | --- |
| 亮度差 delta | 10.1 | 14.1 | 22.3 | 29.4 |

> 灯其实已经创建（`gakultm.state` 里 `created=10, tracks=10`），只是固定 gain 14 是为暗场调的。

`apply_lighting.py` / `run_pipeline.py` 已支持 **`--auto-gain`**：暂停 GakuMotion →
关灯拍基准帧 → 逐档放大 gain 直到「开灯 vs 关灯」亮度差达到目标（默认 25）→ 写回预设。
在明亮摄影棚实测 gain 14 → **35.9**（delta 9.8 → 35.1），灯光立刻可见。

```bash
python run_pipeline.py --motion SOS --name AI_SOS_stage --apply --auto-gain
```

> 接管场景灯只能关掉实时灯，烘焙光照仍在；环境光压暗（ambientIntensity）对烘焙主光也有限，
> 所以亮场景主要靠提高 gain / 自动增益来体现灯光。

## 5. 注意

- 生成的是 GakuLTM 预设 JSON，不会修改 GakuMotion 的曲目/动作数据
- Live 与摄影棚灯光模式不同，Live 请用 `SOS_live.json` 作为 base
- 生成预设不影响原有预设；满意后可另存为正式预设再发布
