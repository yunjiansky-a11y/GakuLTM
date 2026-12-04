# GakuLTM v0.9.58-wip 发布说明（合成光柱首次可用）

> **开发中版本。**
> 摄影棚人物打光稳定；本版重点：**合成光柱（Light Beams）终于能正常渲染**，Live 预设自带两道光柱。

## 版本信息

- DLL 版本：**0.9.58**
- DLL MD5：`088d76710b6ade32d863ff37c9e5a124`
- 安装包 MD5：`5e76d02d0fd85b3e928ff7178e503b3b`
- 依赖：GakuLoader v1+（WebView2 Evergreen Runtime）

## 本次新增：合成光柱

之前的问题：光柱对象建出来了，但画面里始终看不到（Light 有光斑、网格物体不渲染）。
本版逐项修复后，光柱已经可见：

1. **不再依赖场景光柱模板**：用圆柱体（Cylinder）+ 从场景发光物体（LED/灯带）复制过来的自发光材质生成
2. **显式激活 + 启用 Renderer**：克隆/新建的对象强制 `SetActive(true)` 并打开 MeshRenderer，避免“对象存在但不渲染”
3. **图层跟随角色层**：光柱 GameObject 与角色同层（Live = layer 12），不会被相机剔除
4. **自动扫描不再清掉光柱标记**：建灯后触发的重新扫描会保留 `beamSynthetic/beamObject` 等字段
5. 光柱仍受 **单柱强度上限 6** 限幅，颜色/亮度跟随 GakuMotion 轨道

## 预设更新

- `SOS_stage.json`：新增 2 道光柱（青色 `#73E5FF` / 粉色 `#FF8CF2`），从偶像斜上方打下来，预设内 `"beams": true` 默认开启
- `SOS_live.json`：同样附带这 2 道光柱
- 面板「允许光柱」开关仍保留：关掉即可禁用所有光柱

## 已知问题 / 下一步

- 光柱位置/粗细/透明度还在调：Live 全景与近景相机下位置观感不同，后续按你实机反馈继续微调
- 光柱目前是“实心发光柱”，还不是真正的体积光衰减；后续可加软边/渐变
- 摄影棚人物打光维持 0.9.53 优化结果

## 使用

1. 退出游戏，把 zip 里的 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到 `<游戏目录>\GakuLoader\plugins\`
2. 摄影棚：面板 → 重新扫描 → `SOS_studio`
3. Live：面板 → 重新扫描 → `SOS_live`（含 2 道光柱）
4. 不喜欢光柱就把面板「允许光柱」关掉

## 免责

仅供离线 / 单人摄影参考；与 Bandai Namco、QualiArts 无关；按现状（AS IS）提供。
