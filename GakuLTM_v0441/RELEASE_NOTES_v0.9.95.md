# GakuLTM v0.9.95

《学园偶像大师》PC 版 GakuLoader 插件「GakuLTM 灯光台」。把 Live 场景里的灯光加入灯组，按 GakuMotion 的播放时间打关键帧，让灯光跟着节奏改变开关、位置与朝向；支持导出/导入 Blender 预设，双向互改。

- 适用：Windows 10/11 + 游戏 PC 版 + GakuLoader v1.1.0 或更新 + WebView2 Evergreen
- 可选：GakuMotion（不装也能手动拖播放头打点）
- 安装：把 `GakuLTM.dll` 与 `GakuLTM.UI\` 放到 `GakuLoader\plugins\`，完全退出游戏后重开，按 `F1` 选择「GakuLTM 灯光台」

---

## 一、自动打轴（跟随 GakuMotion 时间轴）

### 1. 让灯光自动跟时间走

1. 进入已加载歌曲的 Live 场景，等 GakuMotion 面板出现时间。
2. 打开 GakuLTM 面板，等左侧扫描出灯光。
3. 把要控制的灯「加入」灯组；场景没有合适的灯时用「＋ 新建灯光」复制一盏场景灯当模板。
4. 打开顶部 **跟随时间轴**。此后灯光严格跟随 GakuMotion 的播放时间：播放走时间、暂停定格、跳转/循环立即对齐。
5. 时钟优先用原生 `gakumotion.clock/v1` 快照；读不到时回退到 `gakumotion.web-panel/v1`（约 400 ms 一次）。原生时钟失效会立即改用 Web 时钟，不会等到下一次轮询。

### 2. 打关键帧的三种方式

| 方式 | 适用 |
| --- | --- |
| 在播放头打点 | 先摆好灯，再记录当前状态；连续打点即形成节奏 |
| 抓当前值 | 已有关键帧但想用「此刻场景里灯的真实姿态」覆盖它 |
| 双击轨道空白处 | 在指定时间直接插入一个点 |

关键帧包含 **开关 / 位置 XYZ / 朝向 XYZ / 颜色 / 亮度**；位置、颜色、亮度线性插值，旋转用四元数球面插值。

### 3. 时间轴操作

| 操作 | 效果 |
| --- | --- |
| 拖动标尺 / 轨道空白 | 移动播放头并实时预览 |
| 拖动菱形 | 改关键帧时间；拖动时菱形实时跟手，松手才写入 |
| 右键菱形 | 删除关键帧 |
| Ctrl + 滚轮 | 横向缩放；普通滚轮横向滚动 |
| 下方关键帧编辑器 | 精确改时间、开关、位置、朝向、颜色、亮度 |

拖动时的两个保护：拖动期间轨道轮询延后，回包不会把正在编辑的轨道换掉；新时间会自动避让同时间戳的既有键（同一时间戳在读取时只保留最后一条，否则会静默丢帧）。

### 4. 自动化的三种入口

- **预设**：把整组灯 + 关键帧存成 `GakuLTM\presets\*.json`，下次同一首歌直接载入。
- **AutoTools**（`http://127.0.0.1:17170/call`）：`gakultm.preset_load`、`gakultm.preset_save`、`gakultm.preview`（指定秒数预览）、`gakultm.tracks_state`（读轨道与绑定状态）、`gakultm.actor_rig_state`、`gakultm.actor_rig_control`，适合脚本批量校验。
- **手动预览**：不装 GakuMotion 也能拖播放头、打点、存预设，只是不会自动走时间。

预设约束：最多 64 轨，每轨最多 4096 个关键帧，文件不超过 4 MiB；载入时按当前灯位上限检查，超限整份拒绝且不破坏已有灯光状态。

---

## 二、与 Blender 互换（`blender_route/`）

用 Blender 打灯、导回游戏；或在游戏里打好、拿到 Blender 里继续调。支持 **点光 / 聚光**、固定灯位与锥角，以及旋转、颜色、强度、开关动画。

### 1. 导入游戏预设到 Blender

```powershell
blender.exe -b --factory-startup --python-exit-code 1 `
  -P blender_route/sos_ltm_exchange.py -- import `
  --preset "GakuLoader\plugins\GakuLTM\presets\MySong.json" --out "D:\work\MySong.blend"
```

- 第一帧对应预设 0 秒，采样用工程帧率。
- 预设末尾超出工程范围时，导入会把时间轴延长到能采到末条关键帧的那一帧。
- 首次导入默认以 Blender 原点为灯组中心，可用 `--origin X Y Z`、`--distance-scale`、`--energy-scale` 指定换算；已导入的灯各自记住自己的光强换算比例。

### 2. 从 Blender 导出回游戏

```powershell
# 已导入并标记的灯组
blender.exe -b --factory-startup --python-exit-code 1 `
  -P blender_route/sos_ltm_exchange.py -- export --out "D:\work\MySong.json"

# 普通工程里选中的自建点光/聚光
blender.exe -b --factory-startup --python-exit-code 1 `
  -P blender_route/sos_ltm_exchange.py -- export --selected --out "D:\work\MySong.json"
```

把导出的 JSON 放进 `GakuLoader\plugins\GakuLTM\presets\`，再从面板「预设」载入。

### 3. 互换的边界条件

- 灯组最多 **32 盏**（与游戏自建灯硬上限一致）；游戏默认灯位预算 24，载入时仍按当前预算检查。
- 灯具位置与锥角在同一预设里必须是**静态**的；动画只支持旋转、颜色、强度、开关。
- 不支持写绝对世界坐标的关键帧（需要场景相关的原点换算）。
- 导出会按当前帧率逐帧采样并压缩静态段；超过 4096 个关键帧会在导出时直接报错并保留原文件。
- 同一时间戳的重复关键帧：游戏侧与 Blender 统一保留文件中最后一条。

### 4. 自检脚本

```powershell
blender.exe -b --factory-startup --python-exit-code 1 -P blender_route/check_generic_exchange.py
```

覆盖导入 / 保存 / 重开 / 导出、帧范围延长、重复时间戳、可见性与强度独立、32 灯上限与超限保护。

---

## 三、人物打光与多人 Live

- 顶部「人物打光」接管人物光照 Volume 的附加光强度，让场景灯与自建灯叠加到人物身上；关闭即还原原生打光。
- 「多人独立补光」给每个识别到的角色各配一套 Key/Rim 灯（最多 4 人），并按角色显示真实姓名与编号（如「花海咲季 · #5」）。每位角色的主光、轮廓光可分别开关与调光（0–20），互不影响；被关掉的灯仍归原角色，不会被当成空闲灯位复用。
- 角色身份用 Unity 实例 ID 对应 GakuMotion 的 `actorInstanceId`，名字取同一处的 `displayName`；解析不到时显示「未知角色 · #N」。
- 角色退场需连续 1.5 秒收不到回调才释放其灯组，避免偶发漏帧误删。

## 四、灯轨找不到灯时怎么看

面板会在未绑定的轨道上直接写原因：`等待创建该灯` / `当前场景没有该灯` / `同名灯不唯一，未自动绑定` / `灯位已满，无法创建`。绑定优先按完整路径匹配，只在同名候选唯一时回退到名称；晚出现的灯会在后续帧自动重绑，不需要手动重新扫描。关键帧始终保留。

## 五、已知限制

- MMD 材质接管默认停用：本构建下 IL2CPP 侧加载外部 AssetBundle 会崩溃，入口已从面板隐藏。
- 场景切换期间插件会暂停写灯并在新场景重新扫描；返回摄影准备等界面时角色/灯组计数应归零。
- 实机验证覆盖 Live 舞蹈训练室、摄影准备、歌唱训练室等场景；不同 Live 舞台的原生灯命名可能导致部分轨道显示「同名灯不唯一」。
- 面板滑杆拖拽等真实鼠标交互未纳入自动化测试。
