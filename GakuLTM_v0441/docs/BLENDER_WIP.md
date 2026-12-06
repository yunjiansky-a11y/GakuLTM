# Blender 离线流程（开发快照）

当前快照包含 SOS 全段动作、表情、音频、灯光预设往返，以及后摆 Cloth 和发束弹簧烘焙脚本。使用本地持有的 PMX、贴图、VMD 和音频。示例以 Blender 5.3、MMD Tools 4.5.14、30 fps 的篠澤広 SOS 工程为基准。

## 从已有角色资产构建

在 `GakuLTM_v0441` 目录执行以下 PowerShell 命令，替换参数路径。`--source` 指向包含 `source.vmd`、`motion.morph_report.json` 和可选 `song.wav` 的 GakuMotion 曲目目录。`--native-rest` 可选，需要同一角色的 Unity 原始骨骼数据及曲目中的 `motion.gkclip`。直接导入 VMD 的效果受 PMX 骨轴和权重影响。当前布料脚本针对这套 PMX 的特定网格拓扑。

```powershell
blender -b --factory-startup --python-exit-code 1 -P .\blender_route\render_sos.py -- --source 'D:\SOS' --pmx 'D:\model\shro.pmx' --out 'D:\SOS-work'
blender -b 'D:\SOS-work\SOS.blend' --python-exit-code 1 -P .\blender_route\sos_cloth.py -- --out 'D:\SOS-work\SOS_Physics.blend'
```

## 交换灯光

```powershell
blender -b 'D:\SOS-work\SOS_Physics.blend' --python-exit-code 1 -P .\blender_route\sos_ltm_exchange.py -- import --preset .\presets\SOS_stage.json --out 'D:\SOS-work\SOS_new_lights.blend'
blender -b 'D:\SOS-work\SOS_new_lights.blend' --python-exit-code 1 -P .\blender_route\sos_ltm_exchange.py -- export --out 'D:\SOS-work\SOS_from_Blender.json'
```

手动把导出 JSON 放进游戏的 `GakuLoader/plugins/GakuLTM/presets`，再从 LTM 面板的「预设」加载。支持点光和聚光、固定灯位和锥角，以及旋转、颜色、强度和开关动画。光强使用经验系数，材质、布料、头发和灯光的体积效果由各自引擎处理。

## 验证范围

- 本地原生构建通过 224 项检查。
- 先前在 Blender 5.3 中重开 SOS 工程，抽查了 10 盏灯、10 个时间点的颜色、强度与旋转。物理版重开后检查了若干非连续帧，确认缓存和头发动画可读取。
- Blender 导出预设尚未完成游戏内加载回归。近期 GakuMotion 的摄影及更衣室角色绑定问题仍在排查。没有完成全段逐帧视觉检查，也没有验证其它服装、发型和多人场景。头发目前没有头肩碰撞。
- 此次是源码开发快照，便于审阅与复现。
