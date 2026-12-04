# GakuLTM v0.9.58-wip（合成光柱可用）

安装包见仓库 Releases：`GakuLTM_v0.9.58-wip.zip`。

## 安装

1. 退出游戏。
2. 把 zip 里的 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到 `<游戏目录>\GakuLoader\plugins\`。
3. 摄影棚：面板 → 重新扫描 → `SOS_studio`。
4. Live：面板 → 重新扫描 → `SOS_live`（自带 2 道光柱，青色 + 粉色）。

## 本版重点

- 合成光柱（圆柱体 + 场景发光材质）已能正常渲染，不再依赖场景光柱模板
- 修复：光柱对象不激活/不启用 Renderer、图层被相机剔除、自动扫描清掉光柱标记
- `SOS_stage` / `SOS_live` 预设新增 2 道光柱，`"beams": true` 默认开启
- 面板「允许光柱」可随时禁用

完整说明见 [RELEASE_NOTES.md](RELEASE_NOTES.md)。
