# GakuLTM 灯光台

《学园偶像大师》PC 端的自定义灯光插件（GakuLoader 插件）。在**偶像摄影（摄影棚）**和 **Live 场景**里放置、编排灯光，按 [GakuMotion](https://github.com/crested-ezios/GakuMotion) 的演出时间轴自动变化，并能与 Blender 双向互换灯光预设。

## v0.12.0-beta.2 · 月之龟实体摇头灯测试版

[源码、构建与测试说明](releases/moonaim-preview/README.md) · [转轴解算测试](releases/moonaim-preview/tests/pivot.py)

新增 GakuStage 2.0 时间轴、Art-Net 本机接收和 QLC+ 配接导出。月之龟摇头灯会尝试绑定水平与俯仰轴，未匹配时沿用光束模式。游戏内绑定和真实控台联动仍待验证。下方 v0.10.0 和目录内旧版 ZIP 保留作历史下载。

感谢 [GakuMotion #18](https://github.com/crested-ezios/GakuMotion/pull/18) 的设备及 Art-Net 实现。多人角色名按实例 ID 匹配，相关接口贡献见 [@yunjiansky-a11y 的 GakuMotion #19](https://github.com/crested-ezios/GakuMotion/pull/19)。

## [v0.10.0-beta.2 · 灯光台 UI 重排与原生灯架联动](https://github.com/yunjiansky-a11y/GakuLTM/releases/tag/v0.10.0-beta.2)

[下载 Windows 完整插件](https://github.com/yunjiansky-a11y/GakuLTM/releases/download/v0.10.0-beta.2/GakuLTM-v0.10.0-beta.2-Windows.zip) · [源码与示例](releases/moonaim-preview/)

这次更新把舞台灯光的操作集中到 **舞台、灯具、编排、播放** 四页。用 GakuStage 挂载舞台后，可以直接在 GakuLTM 接管原生灯、导入编排，再跟随 GakuMotion 播放。

## 主要更新

- **面板重排**　舞台页查看挂载和接管状态，灯具页选灯调光，编排页管理轨道，播放页控制时间轴和场景。常用的接管和释放操作放在一起。
- **原生灯接管**　支持一键接管当前舞台开放的灯具、单灯控制和全部释放。面板列出的数量只统计可接管灯具，不代表场景里的所有发光对象。
- **导入 JSON 并接管**　按当前舞台的灯具路径重新绑定实例，保留无关轨道。批量接管失败时尝试释放本次新增的灯具。合并后最多 256 条轨道。
- **灯架联动**　GakuStage 提供舞台和灯位，GakuLTM 驱动灯光，GakuMotion 提供播放时间。月之龟舞台额外支持原生摇头灯与 PAR 体积光分组联动、角色追光和约 90° 水平扫光。
- **渐变与性能**　调整关键帧插值和亮度变化，优先通过缓存的灯具 ID 定位光束。角色位置不可用时按预设转动。

## 安装和使用

1. 下载下方 Assets 中的 **GakuLTM-v0.10.0-beta.2-Windows.zip**。完全退出游戏，备份旧 DLL 和 UI 文件夹。
2. 把压缩包里的 `GakuLTM.dll` 和整个 `GakuLTM.UI` 一起复制到 `GakuLoader/plugins/`。保留已有的用户预设。GakuStage 和 GakuMotion 需另行安装。
3. 打开 GakuStage 挂载舞台，等待灯具就绪。打开 GakuLTM 的「舞台」页，选择「一键接管原生灯」。已有编排可直接在「编排」页选择「导入 JSON 并接管」。
4. 开启时间轴跟随，在 GakuMotion 播放。换舞台前先停止播放并释放灯具。需要回退时，退出游戏并恢复备份。

## 示例和已知限制

`examples/moonaim/` 附带 SOS（131.8 秒）与长版（266.3 秒）两份示例，仅适配月之龟 `env_3d_live_hmsz001-00-noon`。其他舞台请使用各自的灯位编排。

Beta 2 修正了插件和面板版本号。请同时更新 DLL 与 UI，重启后核对顶部版本号。已检查编译、导出符号、示例灯位匹配及压缩包完整性。角色追踪精度、帧率、换台稳定性仍待实机验证。

---

> **稳定版本：`v0.9.95`** → [Releases](../../releases)
>
> - **自动打轴**：跟随 GakuMotion 时间轴打关键帧，拖动菱形实时跟手
> - **多人 Live**：按角色显示真实姓名，每人主光/轮廓光可独立开关与调光
> - **Blender 互换**：点光/聚光预设可双向导入导出
> - 详细说明：[`releases/v0.9.95/RELEASE_NOTES.md`](releases/v0.9.95/RELEASE_NOTES.md)
> - 旧版本（`v0.8.2-photo`、`v0.9.84-wip` 等）仅作归档

---

## 安装

准备：

- Windows 10/11 + 游戏 PC 版
- **GakuLoader v1.1.0 或更新**（需要 `*.web-panel/v1` 面板接口）
- WebView2 Evergreen Runtime
- GakuMotion 可选：不装也能手动拖播放头打点，只是不会自动走时间

步骤：

1. 完全退出游戏。
2. 从 [Releases](../../releases) 下载 `GakuLTM-v0.9.95.zip`。
3. 解压，把 `GakuLTM.dll` 和 `GakuLTM.UI/` 放进 `<游戏目录>\GakuLoader\plugins\`。
4. 启动游戏，按 `F1` 选择 **GakuLTM 灯光台**。

```
GakuLoader\plugins\
├─ GakuLTM.dll
├─ GakuLTM.UI\        (index.html / style.css / app.js)
└─ GakuLTM\presets\   (自动创建，预设放这里)
```

---

## 快速开始

1. 进入已加载歌曲的 Live 场景，等 GakuMotion 面板出现时间（没有 GakuMotion 也可跳过）。
2. 打开面板，等左侧扫描出场景灯光。
3. 把要控制的灯「加入」灯组；场景里没有合适的灯时用「＋ 新建灯光」复制一盏场景灯当模板。
4. 打开顶部 **跟随时间轴**。
5. 摆好灯 → **在播放头打点**；继续挪灯、改色、改亮度，再打下一个点。
6. 满意后「预设 → 保存」，下次同一场景直接载入。

---

## 自动打轴

### 时钟

- 优先读 GakuMotion 原生时钟 `gakumotion.clock/v1`；读不到时回退 `gakumotion.web-panel/v1`（约 400 ms 一次）。
- 播放中灯光严格跟随 `player.time`；暂停定格；跳转或循环立即对齐。
- 手动预览：不依赖 GakuMotion，拖播放头即预览，打点照常。

### 打点

| 方式 | 用途 |
| --- | --- |
| 在播放头打点 | 先摆好灯再记录，连续打点形成节奏 |
| 抓当前值 | 用「此刻场景里灯的真实姿态」覆盖选中的关键帧 |
| 双击轨道空白 | 在指定时间直接插入一个点 |

关键帧包含 **开关 / 位置 XYZ / 朝向 XYZ / 颜色 / 亮度**；位置、颜色、亮度线性插值，旋转用四元数球面插值。

### 时间轴操作

| 操作 | 效果 |
| --- | --- |
| 拖标尺 / 轨道空白 | 移动播放头并实时预览 |
| 拖菱形 | 改关键帧时间（实时跟手，松手写入） |
| 右键菱形 | 删除关键帧 |
| Ctrl + 滚轮 | 横向缩放；普通滚轮横向滚动 |
| 下方编辑器 | 精确改时间、开关、位置、朝向、颜色、亮度 |

拖动期间有两层保护：轨道轮询延后，回包不会替换正在编辑的内容；新时间自动避让同时间戳的既有键（同一时间戳只保留最后一条，否则会静默丢帧）。

### 批量与自动化

- **预设**：整组灯 + 关键帧存成 `GakuLTM\presets\*.json`，可复用、可进版本库。
- **AutoTools**（`http://127.0.0.1:17170/call`）：
  `gakultm.preset_load`、`gakultm.preset_save`、`gakultm.preview`、`gakultm.tracks_state`、
  `gakultm.actor_rig_state`、`gakultm.actor_rig_control`、`gakultm.state`。
- **AI 生成时间轴**：`tools/ai_lighting/` 下 `analyze_music.py`（BPM/拍点/段落）→
  `generate_lighting.py`（每拍关键帧 + 配色 + 扫光）→ `apply_lighting.py`（安装并载入），
  详见 [`docs/AI_LIGHTING.md`](docs/AI_LIGHTING.md)。

预设约束：最多 64 轨、每轨 4096 个关键帧、文件 ≤ 4 MiB；载入按当前灯位上限检查，超限**整份拒绝**且不破坏已有灯光状态。

---

## 与 Blender 互换

`GakuLTM_v0441/blender_route/` 提供导入/导出脚本，支持**点光 / 聚光**、固定灯位与锥角，以及旋转、颜色、强度、开关动画。

导入游戏预设到 Blender：

```powershell
blender.exe -b --factory-startup --python-exit-code 1 `
  -P GakuLTM_v0441/blender_route/sos_ltm_exchange.py -- import `
  --preset "GakuLoader\plugins\GakuLTM\presets\MySong.json" --out "D:\work\MySong.blend"
```

导出回游戏：

```powershell
# 已导入并标记的灯组
blender.exe -b --factory-startup --python-exit-code 1 `
  -P GakuLTM_v0441/blender_route/sos_ltm_exchange.py -- export --out "D:\work\MySong.json"

# 普通工程里选中的自建点光/聚光
blender.exe -b --factory-startup --python-exit-code 1 `
  -P GakuLTM_v0441/blender_route/sos_ltm_exchange.py -- export --selected --out "D:\work\MySong.json"
```

把 JSON 放进 `GakuLoader\plugins\GakuLTM\presets\`，再从面板「预设」载入。

边界条件：

- 灯组最多 **32 盏**（与游戏自建灯硬上限一致）；游戏默认灯位预算 24，载入仍按当前预算检查。
- 灯具位置与锥角在同一预设内必须**静态**；动画只支持旋转、颜色、强度、开关。
- 不支持绝对世界坐标关键帧（需要场景相关原点换算）。
- 超过 4096 关键帧或 4 MiB 会直接报错并保留原文件。
- 同一时间戳的重复关键帧，游戏与 Blender 统一保留**最后一条**。

自检：`blender.exe -b --factory-startup --python-exit-code 1 -P GakuLTM_v0441/blender_route/check_generic_exchange.py`

---

## 人物打光与多人 Live

- **人物打光**：接管人物光照 Volume 的附加光强度，让场景灯与自建灯叠加到人物身上；关闭即恢复原生打光。
- **多人独立补光**：给每个识别到的角色各配一套 Key/Rim 灯（最多 4 人），卡片显示真实姓名与编号（如「花海咲季 · #5」）。
  - 身份用 Unity 实例 ID 对齐 GakuMotion 的 `actorInstanceId`，姓名取同一处 `displayName`；解析不到显示「未知角色 · #N」。
  - 每人的主光、轮廓光可分别开关与调光（0–20），互不影响；被关掉的灯仍归原角色，不会被当成空闲灯位复用。
  - 角色退场需连续 1.5 秒收不到回调才释放其灯组，避免漏帧误删。

> 为什么灯不照人物：学偶人物不是靠 Unity 实时灯照亮的，而是 Volume 上的 `VL.Rendering.VLActorParameter`（toon 光照）。新建 Spot/Point 默认只照舞台与道具，必须在面板里开启「人物打光」才会叠加到人物。

---

## 灯轨找不到灯时

面板会直接写原因：`等待创建该灯` / `当前场景没有该灯` / `同名灯不唯一，未自动绑定` / `灯位已满，无法创建`。

绑定优先按完整路径匹配，只在同名候选唯一时回退到名称；晚出现的灯会在后续帧自动重绑，不需要手动重新扫描；**关键帧始终保留**。

---

## 预设

| 文件 | 用途 |
| --- | --- |
| `SOS_studio.json` | 摄影棚示例（8 灯 + 人物附加光） |
| `SOS_live.json` | Live 示例（干净自建灯模式） |
| `SOS_stage.json` | 舞台灯位示例（10 灯） |
| `SOS_studio_legacy.json` | 旧格式兼容 |

预设是可读 JSON（`rig` 定义灯具，`tracks` 定义关键帧），可以直接手改或脚本生成。

---

## 构建（开发者）

```powershell
# 编译 DLL + 面板资源，并跑原生离线检查
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1

# 安装到插件目录
powershell -NoProfile -ExecutionPolicy Bypass -File install.ps1 -PluginsDir "E:\学偶\gakumas\GakuLoader\plugins"
```

- 编译器：Zig（`build.ps1 -Zig <path>`）或 MinGW g++
- 离线检查：`build.ps1 -Test`（当前 373 项）；面板源码断言 `python tests/preset_regression.py`
- 发布：`publish.ps1 -Version vX.Y.Z -Zip <zip>`（需先 `gh auth login`）

仓库结构：

```
GakuLTM_v0441/     插件源码、面板、测试、Blender 脚本、开发记录
releases/          各版本的发布说明
docs/              使用与开发文档
tools/             辅助脚本（AI 灯光生成、打包等）
publish.ps1        一键发布
```

---

## 已知问题

- **MMD 材质接管默认停用**：本构建下 IL2CPP 侧加载外部 AssetBundle 会崩溃，面板入口已隐藏，代码保留。
- **同名灯**：部分 Live 舞台存在同名原生灯，轨道会报「同名灯不唯一」，需人工确认后再绑定。
- **面板鼠标交互**（滑杆、菱形拖拽）未纳入自动化测试，实机体验请以手感为准。
- **热重载**：替换 DLL 后必须完全退出游戏再启动。

### 游戏卡死 / 面板打不开

1. 任务管理器结束 `gakumas.exe`。
2. 把 `GakuLoader\plugins\GakuLTM.dll` 改名（如 `GakuLTM.dll.off`）后重启，确认游戏正常。
3. 恢复 DLL，重新进游戏后**先只开一个功能**排查（如「显示灯位」→「人物打光」）。
4. 日志在 `GakuLoader\plugins\GakuLTM.log`，含 `actor multi:`、`created light`、`track <状态> name=…` 等记录。

---

## 许可与免责

- [MIT](LICENSE)
- 仅供离线 / 单人摄影使用；客户端修改可能违反游戏用户协议
- 与 Bandai Namco、QualiArts 无关，不包含游戏本体资源
- 按现状（AS IS）提供，不提供任何保证

相关插件：[GakuMotion](https://github.com/crested-ezios/GakuMotion)（演出 / 编舞时间轴）
