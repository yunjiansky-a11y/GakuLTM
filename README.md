# GakuLTM 灯光台

在《学园偶像大师》PC 版的偶像摄影和 Live 中，接管舞台原有灯具、为角色补光，或用关键帧编排一整首歌的灯光。灯光可以跟随 GakuMotion 或 GakuStage 的演出时间轴播放。

**[下载插件](https://github.com/yunjiansky-a11y/GakuLTM/releases)** · [月之龟预设](releases/moonaim-preview/presets/) · [源码与构建](releases/moonaim-preview/README.md) · [反馈问题](https://github.com/yunjiansky-a11y/GakuLTM/issues)

> **当前源码为 v0.12.0-beta.2 测试版。** 下文按此版本说明。下载时请核对 Releases 中的版本号，源码目录里的 `GakuLTM-MoonAim.zip` 是旧包。月之龟灯头转动和外部控台联动仍待实机验证。

## 选择灯控方式

| 想实现的效果 | 从哪里开始 |
| --- | --- |
| 让舞台上的聚光灯跟随角色 | 在「舞台」接管原生灯，选择追光目标 |
| 单独给人物补光 | 使用人物打光，或自行布置点光源和聚光灯 |
| 让灯光随歌曲变化 | 在「编排」导入预设或编辑关键帧，开启时间轴跟随 |
| 用 QLC+ 控制游戏内灯具 | 导出灯具配接，开启本机 Art-Net 接收 |

## 安装与更新

1. 安装 [GakuLoader](https://github.com/Gaku-Mod-Tools/GakuLoader/releases/latest)。按需安装 [GakuStage 2.0](https://github.com/54yq/GakuStage) 挂载原生舞台，或使用 [GakuMotion](https://github.com/54yq/GakuMotion) 提供演出时间轴。
2. 完全退出游戏，把旧版 `GakuLTM.dll` 和 `GakuLTM.UI` 备份到插件目录外。
3. 下载对应版本的 Windows 插件包。将包内的 `GakuLoader` 文件夹合并到游戏根目录，确认 `GakuLoader/plugins/` 下同时有 `GakuLTM.dll` 和 `GakuLTM.UI/`。
4. 启动游戏，按 **F1** 打开 **GakuLTM 灯光台**，核对面板顶部版本号。若仍显示旧版，请检查 DLL 和 UI 是否一起更新。

## 第一次接管原生灯

1. 用 GakuStage 挂载原生 Live 舞台，等灯具扫描完成。
2. 若 Stage 也在播放灯光，先点「暂停 Stage 灯轨」，避免两套程序同时改写灯具。
3. 手动调灯时，在「舞台」点「一键接管原生灯」。使用下方示例时，直接在「编排」选择「导入 JSON 并接管」。
4. 开启「时间轴跟随」，在提供时间轴的 Motion 或 Stage 中播放演出。
5. 换台前点「释放全部」，再恢复 Stage 灯轨。换台后重新扫描并绑定灯具。

### 月之龟示例

以下预设只编排舞台原有的 34 条灯轨，适用于 `env_3d_live_hmsz001-00-noon`。其他舞台的灯具路径可能不同，需要重新匹配。

| 预设 | 时长 |
| --- | ---: |
| [MoonAim_SOS.json](releases/moonaim-preview/presets/MoonAim_SOS.json) | 131.8 秒 |
| [MoonAim_266s.json](releases/moonaim-preview/presets/MoonAim_266s.json) | 266.3 秒 |

**光束在动，灯头没转？** 测试版会尝试绑定游戏内摇头灯模型的水平轴和俯仰轴。找不到对应转轴时，只调整光束方向。遇到同名灯具时，请先确认灯具路径再绑定。

## Art-Net 与 QLC+

在「舞台」选择接收目标。本机 Art-Net 默认关闭，监听地址为 `127.0.0.1:6454`。

- **LTM 已接管的舞台灯**使用当前灯具列表。完成接管后点「导出 QLC+ 配接」，在 `GakuLoader/plugins/GakuLTM-QLC/` 获取 QLC+ 4.x 灯具定义和工程。导出会覆盖同名文件，请先另存手动修改的工程。换台后重新导出。
- **Motion 原生 Live 设备**需要 Motion 提供并启用 `gakumotion.live-equipment/v1`。使用 LTM 接收时，请关闭 Motion 自带的 Art-Net 接收，避免端口冲突。

[查看配接步骤、通道说明与离线测试](releases/moonaim-preview/README.md)

## 排查与回退

- **闪烁或朝向被重置**时，先暂停 Stage 灯轨，关闭其他控制同一灯具的输入，再单独测试 LTM。
- **面板打不开或游戏卡住**时，退出游戏，将 DLL 和 UI 一起移出插件目录或恢复备份。反馈时请附舞台 ID、插件版本和 `GakuLoader/plugins/GakuLTM.log` 相关片段。

[历史版本与旧版操作手册（含自动打轴、Blender 互换）](https://github.com/yunjiansky-a11y/GakuLTM/blob/cbe9ed9f139fd0f3f352c457644169f0aaccf926/README.md)

## 贡献与许可

- 设备控制、Art-Net 协议及相关测试移植自 [GakuMotion PR #18](https://github.com/crested-ezios/GakuMotion/pull/18)，保留[上游 MIT 许可](releases/moonaim-preview/GakuMotion-LICENSE.txt)。
- 多人 Live 按实例 ID 匹配角色名，相关接口由 [@yunjiansky-a11y](https://github.com/yunjiansky-a11y) 在 [GakuMotion PR #19](https://github.com/crested-ezios/GakuMotion/pull/19) 中贡献。

采用 [MIT 许可](LICENSE)，按现状提供，仅供离线或单人摄影使用。修改客户端可能违反游戏用户协议。本项目与 Bandai Namco、QualiArts 无关，不含游戏本体资源。
