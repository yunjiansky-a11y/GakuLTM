# GakuLTM v0.9.54-wip 发布说明（Live 干净自建灯模式）

> **开发中版本。**
> 摄影棚（偶像摄影）维持 0.9.53 的优化结果；**Live 新增「干净自建灯」模式**，针对此前 Live 过曝问题。
> Live 仍在调试，请勿用于正式 Live；需要稳定出片请用摄影棚 + `SOS_studio`。

## 版本信息

- DLL 版本：**0.9.54**
- DLL MD5：`ae9b310d85708edd79976d454b78205d`
- 安装包 MD5：`46e044c0b4b97122dc81f3e7348eb901`
- 依赖：GakuLoader v1+（WebView2 Evergreen Runtime）

## 本次新增：Live「干净自建灯」模式

此前 Live 过曝的原因：我们在 Live 里是**克隆舞台设备灯**来建灯，克隆后把舞台的白色光束/体积光也复制了一份，
两道光束叠加 → 全屏发白（实测 gain 25 时纯白像素 34%，而把灯关到 0.1 仍有 12% 是舞台原生光束）。

v0.9.54 起，Live 预设使用 `"lightMode": "clean"`：

- **不再克隆**舞台灯 → 直接用 `GameObject + Light` 新建干净灯（自动补 URP `UniversalAdditionalLightData` 与 Layer）
- **跳过光柱/beam 轨道**（日志 `clean mode: skip beam`），不再复制舞台光束
- Live 预设因此可以把增益提回来：`SOS_live` gain **12**、`SOS_stage` **14**（此前为避免翻倍过曝压到 0.8 / 1.0）
- 摄影棚预设保持原来的克隆模式（`SOS_studio` gain 30），不受影响

## 摄影棚（维持 0.9.53）

- 人物打光跟随预设灯轨道：Key → 主光颜色/角度，Side·Floor → 彩色阴影，Back·Top → 轮廓光
- 预设自带人物打光，载入 `SOS_studio` 即生效；面板新增 Toon 打光强度 / 轮廓光锐度
- 实测人物亮度与原生一致（152 vs 153），主光偏暖（R+8 / B-14）

## 已知问题

- **Live 仍然在调试**：干净灯模式解决了"复制舞台光束翻倍过曝"，但 Live 灯光效果/强度仍需实机确认；
  若仍过曝或偏暗，可用面板「亮度×」直接调。
- 光柱（Volumetric Light Beam）在 clean 模式下暂不创建，后续做可控光柱。
- 面板「附加光强度」实际影响很小（游戏机制限制）。

## 使用

1. 退出游戏，把 zip 里的 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到 `<游戏目录>\GakuLoader\plugins\`
2. 摄影棚：面板 → 重新扫描 → `SOS_studio`
3. Live：面板 → 重新扫描 → `SOS_live`（clean 模式，gain 12；过曝就降亮度×）
4. 面板为旧界面时关掉重开一次

## 免责

仅供离线 / 单人摄影参考；与 Bandai Namco、QualiArts 无关；按现状（AS IS）提供。
