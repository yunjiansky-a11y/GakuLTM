# GakuLTM v0.9.95

《学园偶像大师》PC 版 GakuLoader 插件「GakuLTM 灯光台」。按 GakuMotion 时间轴给 Live 灯光打关键帧，并可与 Blender 双向互换灯光预设。

- 适用：Windows 10/11 + 游戏 PC 版 + GakuLoader v1.1.0 或更新 + WebView2 Evergreen
- 可选：GakuMotion（不装也能手动拖播放头打点）
- 安装：`GakuLTM.dll` 与 `GakuLTM.UI\` 放入 `GakuLoader\plugins\`，完全退出游戏后重开，按 `F1` 选择「GakuLTM 灯光台」

完整说明见 [`GakuLTM_v0441/RELEASE_NOTES_v0.9.95.md`](../../GakuLTM_v0441/RELEASE_NOTES_v0.9.95.md)。

## 一、自动打轴（跟随 GakuMotion）

1. 进入已加载歌曲的 Live 场景，等 GakuMotion 面板出现时间。
2. 打开 GakuLTM 面板 → 左侧把要控制的灯「加入」灯组（没合适的灯用「＋ 新建灯光」复制场景灯）。
3. 打开顶部 **跟随时间轴**：播放走时间、暂停定格、跳转/循环立即对齐。
   时钟优先用原生 `gakumotion.clock/v1`，读不到时回退 `gakumotion.web-panel/v1`（约 400 ms）。
4. 打点三种方式：
   - **在播放头打点**：摆好灯后记录当前状态，连续打点形成节奏
   - **抓当前值**：用此刻场景里灯的真实姿态覆盖选中的关键帧
   - **双击轨道空白**：在指定时间直接插点
5. 时间轴：拖标尺/空白移动播放头；拖菱形改时间（实时跟手，松手才写入，拖动期间暂停轮询、自动避让同时间戳）；右键菱形删除；Ctrl+滚轮缩放。
6. 存成预设（`GakuLTM\presets\*.json`）便于复用或交给 Blender。

约束：最多 64 轨、每轨 4096 关键帧、文件 ≤ 4 MiB；载入按当前灯位上限检查，超限整份拒绝且不破坏已有状态。

自动化入口：`gakultm.preset_load` / `preset_save` / `preview` / `tracks_state` / `actor_rig_state` / `actor_rig_control`（AutoTools `http://127.0.0.1:17170/call`）。

## 二、与 Blender 互换（`GakuLTM_v0441/blender_route/`）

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

边界：支持点光/聚光；灯位与锥角在同一预设内必须静态（动画仅旋转/颜色/强度/开关）；最多 32 盏灯（游戏默认预算 24，载入仍按当前预算检查）；不支持绝对世界坐标关键帧；超过 4096 关键帧或 4 MiB 会报错并保留原文件；同一时间戳的重复关键帧统一保留最后一条。

自检：`blender.exe -b --factory-startup --python-exit-code 1 -P GakuLTM_v0441/blender_route/check_generic_exchange.py`

## 三、本版重点

- 多人独立补光按角色显示真实姓名与编号，主光/轮廓光可分别开关与调光，互不影响
- 时间轴拖动关键帧实时跟手，松手落盘，轮询不再打断拖动
- 灯轨未绑定时直接显示原因（等待创建 / 场景没有 / 同名不唯一 / 灯位已满），晚出现的灯自动重绑
- 预设与灯位上限、场景切换清理、Web 时钟异常样本等一系列可靠性修复

## 四、已知限制

- MMD 材质接管默认停用（本构建下外部 AssetBundle 加载会崩溃），面板入口已隐藏
- 不同 Live 舞台的原生灯命名可能导致部分轨道报「同名灯不唯一」，需人工确认
- 面板滑杆等真实鼠标交互未纳入自动化测试
