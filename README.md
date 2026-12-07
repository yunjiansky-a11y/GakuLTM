# GakuLTM 灯光台

《学园偶像大师》PC 端的自定义灯光插件（GakuLoader 插件）。

用于在**偶像摄影（摄影棚）**和 **Live 场景**中放置、编排灯光，加载/保存预设，并跟随
[GakuMotion](https://github.com/crested-ezios/GakuMotion) 的演出时间轴联动变化。

> **当前推荐版本：`v0.9.95`**（见 [Releases](../../releases)）
>
> - 自动打轴：跟随 GakuMotion 时间轴打关键帧，拖动菱形实时跟手
> - 多人 Live：按角色显示真实姓名，每人主光/轮廓光可独立开关与调光
> - Blender 互换：点光/聚光预设可双向导入导出
> - 完整说明：[`releases/v0.9.95/RELEASE_NOTES.md`](releases/v0.9.95/RELEASE_NOTES.md)
> - 旧版本（`v0.8.2-photo` / `v0.9.84-wip` 等）仅作归档

---

## 功能

- **自定义灯光**：摄影棚里创建 / 克隆灯光，调节颜色、强度、范围、角度
- **预设系统**：一键载入整套灯位与关键帧动画，支持自己保存预设
- **跟随时间轴**：读取 GakuMotion 的 GakuMotion 时间轴（`gkclip` / `gkcamera`）时间码，
  让灯光按段落、按节拍变化（见下方「与 GakuMotion 联动」）
- **人物附加光**：让预设灯光补到人物身上，强度和色调可调
- **场景灯接管 / 压暗环境光**：控制原有舞台灯，避免原生光照盖过自建灯
- **键盘控制 / 试亮**：快速调整与预览
- 摄影棚与 Live 使用不同的灯光模式，Live 下不会克隆舞台光束导致过曝

---

## 快速开始

1. 退出游戏。
2. 到 **[Releases](../../releases)** 下载 `GakuLTM_v0.9.84-wip.zip`。
3. 解压，把 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到：
   ```
   <游戏目录>\GakuLoader\plugins\
   ```
4. 启动游戏，进入 **偶像摄影（摄影棚）**。
5. 打开 GakuLTM 面板 → **重新扫描** → 预设 → 载入 `SOS_studio.json`。

依赖：**GakuLoader v1+**、**WebView2 Evergreen Runtime**。

---

## 与 GakuMotion 联动

[GakuMotion](https://github.com/crested-ezios/GakuMotion) 是运行在 GakuLoader 上的
演出/编舞插件，负责在游戏里播放自定义歌曲与运镜。GakuLTM 读取它的时间轴状态，
让灯光和运镜同步：

- 时间轴由 GakuMotion 驱动（播放 / 暂停 / 跳转），GakuLTM 跟随同一时间码
- 灯光预设里的关键帧轨道（`tracks`）按时间轴求值，实现扫光、呼吸、颜色渐变等
- 自定义曲目放在 GakuMotion 的 motions 目录（`info.json` / `song.wav` / `motion.gkclip` / `camera.gkcamera`）
- 想让灯光跟着某首歌的节拍走，可以按曲目的 BPM / 拍点烘焙关键帧（见 `tools/` 下的脚本说明）

> GakuMotion 与本插件是相互独立的插件，可以只用 GakuLTM 手动打光，也可以配合 GakuMotion 做整场演出灯光。

---

## AI 自动生成灯光时间轴

配合 **GakuAutoTools MCP**，AI 可以自动完成「分析 GakuMotion 曲目音频 → 生成灯光时间轴 → 载入游戏」：

- 复用 `tools/ai_lighting/` 下的脚本：`analyze_music.py`（BPM/拍点/能量/段落）、`generate_lighting.py`（每拍关键帧 + 段落配色 + 扫光）、`apply_lighting.py`（安装并载入）
- 一键流程：`python run_pipeline.py --motion SOS --style cyber --name AI_SOS_stage --apply`
- MCP 工具（GakuAutoTools `gaku_mcp_server.py`）：`gaku_gakultm_scan`、`gaku_gakultm_preset_load`、`gaku_gakultm_state`、`gaku_capture_window` 等
- 详细流程与 MCP 配置见 [docs/AI_LIGHTING.md](docs/AI_LIGHTING.md)

> 已实测：AI 生成预设可在游戏内载入并按时间轴变化；`gakultm.state` 可读取 GakuMotion 播放时间。
> `motion.*` MCP 工具需要带 GakuAutoTools Adapter 的 GakuMotion 构建（v0.2.0-rc.1+）。

---

## 预设一览（v0.9.84）

| 文件 | 用途 |
| --- | --- |
| `SOS_studio.json` | 摄影棚推荐预设（8 灯 + 人物附加光） |
| `SOS_live.json` | Live 推荐预设（干净自建灯模式） |
| `SOS_stage.json` | 舞台灯位版本（10 灯） |
| `SOS_studio_legacy.json` | 旧格式兼容 |

预设放在 `<游戏目录>\GakuLoader\plugins\GakuLTM\presets\`，也可以自己保存 / 编辑 JSON。

---

## 面板说明

| 控件 | 作用 |
| --- | --- |
| 重新扫描 | 扫描场景现有灯光，作为克隆 / 参考模板 |
| 显示灯位 | 显示灯位标记，方便摆灯 |
| 接管场景灯 | 接管游戏原有灯光 |
| 压暗环境光 | 降低环境光，让自建灯更明显 |
| 人物打光 | 开关人物附加光，调节强度 / 轮廓光 |
| 预设 | 载入 / 保存 / 删除预设 |
| 亮度× | 全局亮度倍率 |
| 试亮 | 临时点亮选中灯，便于观察 |

---

## 版本说明

| Release | 定位 |
| --- | --- |
| **`v0.9.84-wip`** | **最新可用版（推荐，唯一）** |
| `v0.9.74-beams-wip` | 光柱实验版（归档，不推荐日常使用） |
| `v0.9.58-wip` / `v0.9.55-wip` / `v0.9.54-wip` / `v0.9.53-wip` | 历史版本（归档） |
| `v0.9.38-wip` / `v0.8.2-photo` | 古早版本（仅供参考） |

> 0.9.75 ~ 0.9.83 之间的过渡版本均已撤销，请勿使用。

各版本详细更新说明见 [`releases/`](releases/) 目录，或对应 Release 页面。

---

## 光柱（实验功能，未包含在可用版）

光柱做了多轮尝试（圆柱 + 加法材质、渲染帧更新、按节拍烘焙旋转），但观感仍未达到
Live 原生体积光水平，且存在颜色串染问题，因此：

- **不包含在 v0.9.84-wip 中**（预设不创建光柱、面板无光柱控件）
- 实验代码与实验预设归档在 `v0.9.74-beams-wip`，仅供研究参考

---

## 已知问题

- Live 场景仍在持续调试，极端场景下可能出现灯光数量 / 曝光差异
- 光柱功能为实验性，暂无可用版本
- 面板显示旧界面时，关闭面板再打开即可加载新 UI

---

## 仓库与 Release 的分工

- **仓库（本页）**：README、LICENSE、各版本发布说明（`releases/`）、脚本工具等文本内容
- **Release 附件**：完整 zip（DLL + UI + 预设），二进制文件不进 git

---

## 许可与免责

- [MIT](LICENSE)
- 仅供离线 / 单人摄影使用；客户端修改可能违反游戏用户协议
- 与 Bandai Namco、QualiArts 无关，不包含游戏本体资源
- 按现状（AS IS）提供，不提供任何保证

---

相关插件：[GakuMotion](https://github.com/crested-ezios/GakuMotion)（演出 / 编舞时间轴）
