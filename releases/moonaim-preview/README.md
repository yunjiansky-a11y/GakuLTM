# GakuLTM 0.12.0-beta.2 · 月之龟实体摇头灯测试版

从 [GakuMotion PR #18](https://github.com/crested-ezios/GakuMotion/pull/18) 的 dc84c72ac4f3c2d8771697670f8f115ad6493c55 移植 GkArtNet、GkArtNetProtocol、GkLiveEquipment、GakuMotionLiveEquipment 和协议测试。许可见 GakuMotion-LICENSE.txt。LTM 自有桥接位于 src/Dmx.inl。未移植镜头、角色、物理或 Motion 的游戏设备任务钩子。

## 使用

退出游戏，备份旧 GakuLTM.dll 和 GakuLTM.UI 到插件目录外。将包内 GakuLoader 目录合并到游戏根目录。仅更新 LTM，不替换 Motion、Stage 或 Localify。核对面板版本 0.12.0-beta.2。回退时退出游戏并恢复 DLL 和 UI。

在「舞台」选择 Art-Net 目标，接收默认关闭。

- **LTM 已接管的舞台灯**。挂载 Stage 2.0 原生舞台，必要时暂停 Stage 灯轨，再一键接管或导入对应预设，打开时间轴跟随。月之龟 env_3d_live_hmsz001-00-noon 可用随包的 34 轨预设。按灯具路径排序配接，点光源使用 Wash，聚光灯使用 MovingHead。支持开关、亮度、RGB、聚光灯相对水平和俯仰角、光锥角。设备专属的噪声、镜面和激光字段不映射到普通 Unity 灯。月之龟 VLB 分组沿用 LTM 追光逻辑。
- **Motion 原生 Live 设备**。需要 Motion 已实现并启用 gakumotion.live-equipment/v1，且已进入有设备的 Live。不能假定 54yq 的任意版本均有此接口。按 PR 的说明在 Motion 的 live_equipment.json 启用 enabled 并关闭 artnet，避免两个接收器争用端口。通过 Motion 写入摇头灯、染色灯、普通灯和虚拟激光的参数。请勿同时在 Motion 手动编辑同一设备，写入会替换该设备的手动覆盖。此模式不依赖 LTM 跟随开关。

## QLC+ 4.x

1. 固定本次灯具列表后点「导出 QLC+ 配接」。目录为 GakuLoader/plugins/GakuLTM-QLC。导出会更新同名文件，个人编辑的工程请另存。更换舞台或灯具列表后重新导出。
2. 将该目录中的五份 .qxf 安装到 QLC+ 用户灯具目录，再打开 GakuMotion-Live.qxw。名称沿用 PR。核对 Art-Net 输出目标 127.0.0.1，UDP 6454，从 U0 开始。仅支持同机接收。
3. 在 LTM 点「开始接收」。先把最后一个 Universe 的 Grand Master 设为 255、Global Takeover 设为 0。第一盏灯从 U0 通道 1 开始，依次设置 Control、Intensity、Red、Green、Blue 为 255、128、255、0、0。摇头灯 Pan/Tilt 各用两通道，中位粗调 128、微调 0。
4. Control 128–255 接管，0–127 释放。Global Takeover 达到 128 时完整通道组都受控。QLC+ 接管通道使用 HTP。停止场景时需确保其他场景也未占用控制通道。断流会保持最后一帧，紧急停止请点「停止并释放」。Stage 模式回到 LTM 编排，再点「释放全部」和「恢复 Stage 灯轨」交还舞台。换舞台前先停止。

## 验证

已做 Windows x64 交叉编译、协议与模拟设备测试、QLC+ XML 解析和 Chromium 模拟面板测试。未做实机游戏、Windows UDP 回环、真实 QLC+ 导入和设备任务验证。源码包可用 Python ziglang 0.13.0 运行 python build.py。测试命令如下。

```sh
g++ -std=c++20 -Isrc -Iinclude tests/dmx.cpp src/GkArtNet.cpp -o dmx && ./dmx qlc-test
g++ -std=c++20 -Isrc -Iinclude tests/routing.cpp src/GkArtNet.cpp -o routing && ./routing
g++ -std=c++20 -Iinclude tests/bridge.cpp -o bridge && ./bridge
python tests/ui.py
```

## beta.2 实体灯头

使用月之龟舞台和 MoonAim_SOS.json，启用时间轴跟随。原有分组需要 LightShaft_01、LightShaft_02 和 SpotLight_Chara_cut-74 三个带 VLB 的灯位。建议先不用 Art-Net，在演出播放时观察模型。

- 在 EquipmentReceiver_hmsz-001 下的 lightmoving 灯具中查找 LiveLightBasic 的 horizontal 与 vertical。只有确认转轴属于当前光束的层级时，才按灯架安装姿态求解水平和俯仰。原生转轴控制无需 Motion 的设备服务。仅覆盖这组摇头灯。
- 「舞台」页的实体转轴绑定数以找到的摇头灯光束为单位。0/N 表示没能驱动这些实体轴，请查看日志中 [LTM] pivot 行。没有这行计数表示没有缓存相应光束。未匹配的灯沿用光束模式。释放全部后，仍有效的已绑定灯具会恢复接管时的本地角度。
- 此版没有在游戏内确认月之龟模型与设备组件的相对层级。只在模拟环境验证了数学解算、UI 和编译。源码附 tests/pivot.py，可用 Python 和 g++ 运行。
