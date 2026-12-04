# GakuLTM v0.9.76-wip 发布说明（最新可用版 / 修正面部色差）

> **这是当前推荐使用的可用版本。**
> 光柱（Light Beams）仍是实验性功能，**本版本不包含光柱**（预设不创建光柱、面板无光柱控件）。

## 版本信息

- DLL 版本：**0.9.76**
- DLL MD5：`68a9bf08a7dcaffbbeb232838ba7a311`
- 安装包 MD5：`836c7b3577cd4ff0a5e4638b117b3ce6`
- 依赖：GakuLoader v1+（WebView2 Evergreen Runtime）

## 本版修正：面部明暗色差

问题：人物 toon 阴影颜色偏暗、侧光混入过多，近景时脸颊下半部会出现一块明显的深色区域（与上半脸形成硬边“色差”）。

修正：
- 阴影颜色改为**主要跟随主光颜色**（只混入 15% 侧光），并整体提亮（shadeScale 0.85）
- 增加阴影补偿亮度，让明暗过渡更平缓
- 实测：近景面部明暗与原生基本一致，不再出现明显的下半脸深色块

## 光柱状态

- 实验光柱已归档到单独 Release：`v0.9.74-beams-wip`（不推荐日常使用，仅作研究参考）

## 使用

1. 退出游戏，把 zip 里的 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到 `<游戏目录>\GakuLoader\plugins\`
2. 摄影棚：面板 → 重新扫描 → `SOS_studio`
3. Live：面板 → 重新扫描 → `SOS_live`
4. 面板为旧界面时关掉重开一次

## 免责

仅供离线 / 单人摄影参考；与 Bandai Namco、QualiArts 无关；按现状（AS IS）提供。
