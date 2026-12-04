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

## 4. 与 GakuMotion 播放联动

- GakuLTM 本身已绑定 GakuMotion 的播放时间码（`gakultm.state.motion` 可读到 `connected/time/duration`），
  预设关键帧按同一时间轴求值，因此 Live 中播放/暂停/seek 灯光会跟随。
- 若使用带 **GakuAutoTools Adapter** 的 GakuMotion 构建（v0.2.0-rc.1+，仓库 `crested-ezios/GakuMotion`），
  MCP 里还会出现 `gaku_motion_list` / `gaku_motion_load` / `gaku_motion_transport` 等工具，
  AI 可以自己加载曲目、seek 到指定拍点、播放，再逐步核对灯光。
- 当前本机安装的 GakuMotion 构建未注册 `motion.*` 工具（`/tools` 只能看到 `gakultm.*` 与 `base.*`），
  所以本流程的“载入/播放”需要手动或等 GakuMotion 更新；分析→生成→载入灯光这一段已可全自动。

## 5. 注意

- 生成的是 GakuLTM 预设 JSON，不会修改 GakuMotion 的曲目/动作数据
- Live 与摄影棚灯光模式不同，Live 请用 `SOS_live.json` 作为 base
- 生成预设不影响原有预设；满意后可另存为正式预设再发布
