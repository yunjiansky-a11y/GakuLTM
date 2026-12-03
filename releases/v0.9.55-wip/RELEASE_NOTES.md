# GakuLTM v0.9.55-wip 发布说明（光柱可控 / Live 干净灯模式可用）

> **开发中版本。**
> 摄影棚维持 0.9.53 的人物打光优化；Live 的「干净自建灯」模式已确认**不再过曝**（实测反馈）。
> 本版新增**可控光柱**：默认关闭，开启后单柱强度上限 6，避免体积光过曝。

## 版本信息

- DLL 版本：**0.9.55**
- DLL MD5：`2b34b8e9f4070c9671a149c2d1cf6d91`
- 安装包 MD5：`4fefde86d6d6d515bc6473edd06897ee`
- 依赖：GakuLoader v1+（WebView2 Evergreen Runtime）

## 本次新增：可控光柱

- 面板顶部新增 **「允许光柱」** 开关（默认关闭）
- `clean` 模式下只有开启该开关才会克隆体积光柱轨道（`kind: "beam"`）；
  关闭时日志 `clean mode: skip beam`，不复制舞台光束（Live 不再过曝的原因）
- 光柱单独限幅：**单柱强度上限 6**（普通灯 80），避免体积光叠加过曝
- 新增工具 `gakultm.beams` `{"enabled": true|false}`；state 中新增 `beams` / `cleanLightMode` 字段
- 没有光柱模板的场景会安全跳过（`beam template missing, skip`）

## Live（干净自建灯模式，已确认不过曝）

- Live 预设 `"lightMode": "clean"`：不克隆舞台设备灯，改用新建干净 Light（自动补 URP 组件）
- `SOS_live` gain 12 / `SOS_stage` 14；光柱默认不创建，需要时在面板打开「允许光柱」
- 实测反馈：Live 场景**不再过曝**

## 摄影棚（维持 0.9.53）

- 人物打光跟随预设灯轨道：Key → 主光颜色/角度，Side·Floor → 彩色阴影，Back·Top → 轮廓光
- 预设自带人物打光，载入 `SOS_studio` 即生效；面板有 Toon 打光强度 / 轮廓光锐度

## 已知问题

- Live 仍在调试：不同歌曲/场景亮度差异大，过曝或偏暗用面板「亮度×」调整
- 光柱只在有体积光模板的场景生效；强度上限 6 是保守值
- 面板「附加光强度」实际影响很小（游戏机制限制）

## 使用

1. 退出游戏，把 zip 里的 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到 `<游戏目录>\GakuLoader\plugins\`
2. 摄影棚：面板 → 重新扫描 → `SOS_studio`
3. Live：面板 → 重新扫描 → `SOS_live`（clean 模式）；需要光柱时打开「允许光柱」再重新载入预设
4. 面板为旧界面时关掉重开一次

## 免责

仅供离线 / 单人摄影参考；与 Bandai Namco、QualiArts 无关；按现状（AS IS）提供。
