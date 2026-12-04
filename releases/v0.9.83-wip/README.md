# GakuLTM v0.9.83-wip（最终版：人物光照改为原生附加光）

安装包见仓库 Releases：`GakuLTM_v0.9.83-wip.zip`。

## 说明

- **唯一推荐版本**：整合 0.9.75 / 0.9.76 / 0.9.81 / 0.9.82 的全部修正（这些版本已撤销）
- 根本修复头发「部分亮、部分不亮」：不再覆盖游戏原生 toon 光照，只使用原生附加光通道
- 头发/面部颜色与明暗和原生一致
- 光柱为实验功能，不包含在本版本；实验版归档 `v0.9.74-beams-wip`

## 安装

1. 退出游戏。
2. 把 zip 里的 `GakuLTM.dll`、`GakuLTM.UI/`、`presets/` 复制到 `<游戏目录>\GakuLoader\plugins\`。
3. 摄影棚：面板 → 重新扫描 → `SOS_studio`。
4. Live：面板 → 重新扫描 → `SOS_live`。

完整说明见 [RELEASE_NOTES.md](RELEASE_NOTES.md)。
