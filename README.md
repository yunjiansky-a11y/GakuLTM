# GakuLTM v0.9.44.1 source hotfix

This package contains source changes only; it is not a prebuilt DLL.

- Reset moves Track GCHandles to the main-thread retirement queue; it no longer frees them from the panel thread.
- Reset/Shutdown disable and retain plugin-created lights instead of calling `Object.Destroy`.
- See `docs/FIX_AUDIT_v0.9.44.md` for the behavior change, trade-offs, and validation limits.
# GakuLTM v0.9.44 source hotfix\n\nThis package contains source changes only; it is not a prebuilt DLL. See `docs/FIX_AUDIT_v0.9.44.md` for validation limits.\n\n# GakuLTM 灯光台

> **发布状态（2026-11-28）**：对外发布分两条轨道——
> **v0.8.2-photo**（古早测试版，仅供参考；仅偶像摄影可用，亮度× 建议 50 起步并调高强度观看，观察前先隐藏多余模型与光影）
> 与 **v0.9.38-wip**（最新进度；Live 仍在调试，可能卡死/崩溃）。
> 面向用户的安装与使用说明见 [`repo/GakuLTM/README.md`](repo/GakuLTM/README.md)。

《学园偶像大师》PC 版的独立 GakuLoader 插件：把 Live 场景里的灯光加入灯组，按 **GakuMotion 的播放时间**打关键帧，让灯像现场灯光师一样跟着节奏改变朝向、位置和开关。

- 与 GakuMotion 联动：读取 `gakumotion.web-panel/v1` 的 `state.get`（`player.state` / `player.time` / `player.duration`）
- 与 GakuSRM 互不影响：独立 DLL、独立面板，`F1` 里切换
- 所有改动可回退：每盏灯第一次被修改前记录快照，「复位」一键还原

---

## 功能

| 模块 | 内容 |
| --- | --- |
| 场景灯光 | 枚举当前场景全部 `UnityEngine.Light`（含未激活），显示类型、路径、强度、颜色、范围、聚光角 |
| 新建灯光 | **复制场景里已有的灯**（Instantiate，继承图层/URP/阴影），可设颜色/强度/范围/聚光角与放置方式 |
| 灯组 | 从左侧把灯加入灯组；每盏灯可调颜色 / 强度 / 范围 / 聚光角，立即作用到场景 |
| 移动 | 选中灯后出现「移动」条：X/Y/Z 数值、步长 0.1–2 m、六个方向按钮、「移到视野中心」；有键帧时移动关键帧位置 |
| 时间轴 | 每盏灯一条轨道；关键帧包含 **开关 / 位置 XYZ / 朝向 XYZ / 颜色 / 亮度**，位置、颜色、亮度线性插值，旋转用四元数球面插值 |
| 时钟 | 跟随时，自动使用 GakuMotion 的播放时间；暂停时可拖动播放头预览；未装 GakuMotion 时可手动预览 |
| 预设 | 保存 / 载入 / 删除灯光预设（`GakuLTM\presets\*.json`） |
| 复位 | 清空灯组并恢复所有灯光的原始参数、位置、朝向与开关；销毁本插件新建的灯 |
| 删除自建灯 | 只允许删除本插件创建的灯，删除后同步移出灯组 |
| 显示灯位 | 顶部开关：在灯组每盏灯的位置显示小球标记，随灯移动，便于辨认灯位 |
| 人物打光 | 接管人物光照 Volume 的「附加光强度」，让自建灯/场景灯叠加到人物身上；关闭即恢复 |
| 键盘控制 | `Ctrl`+方向键移动选中灯，`Ctrl`+PageUp/PageDown 升降，`Shift` 加速；默认关闭 |

---

## 安装

需要：

- Windows 10/11，学园偶像大师 PC 版
- **GakuLoader v1.1.0 或更新**（需要 `*.web-panel/v1` 面板接口）
- WebView2 Evergreen Runtime
- GakuMotion（可选；不装也能用，只是时间轴需要手动拖动）

```powershell
# 1. 构建（需要 Zig 或 MinGW g++，见下节）
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1

# 2. 安装（把 DLL 和 GakuLTM.UI 复制到插件目录）
powershell -NoProfile -ExecutionPolicy Bypass -File install.ps1 -PluginsDir "E:\学偶\gakumas\GakuLoader\plugins"
```

安装后目录结构：

```
GakuLoader\plugins\
├─ GakuLTM.dll
└─ GakuLTM.UI\
   ├─ index.html
   ├─ style.css
   └─ app.js
```

完全退出游戏再启动，按 **F1** 选择 **GakuLTM 灯光台**。

---

## 灯光师工作流

1. **进入 Live 场景**，让歌曲加载出来（GakuMotion 面板显示时间即可）。
2. 打开 GakuLTM 面板，等待左侧扫描出灯光。
3. 在左侧点 **加入**，把要控制的灯放进灯组（建议 2–6 盏：正面追光、侧后轮廓光、地面洗光）。
   场景里没有合适的灯时，点 **＋ 新建灯光**：选一盏场景里已有的灯作为模板复制（继承图层、URP 灯光数据、阴影），
   再设颜色/强度/范围/聚光角和放置方式。场景里一盏灯都没有时无法新建。
4. 打开顶部 **跟随时间轴**。
5. 把播放头拖到目标时间（或直接播放到那里），点 **在播放头打点** 记录当前灯光状态；之后按需要改朝向/位置再打点。
6. 想快速记录「此刻场景里灯的真实姿态」，选中关键帧后点 **抓当前值**。
7. 调好后点 **预设 → 保存当前灯组**，下次同一首歌可直接载入。

时间轴操作：

| 操作 | 效果 |
| --- | --- |
| 拖动标尺 / 空白轨道 | 移动播放头并实时预览 |
| 双击轨道空白处 | 在该时间新增关键帧 |
| 拖动菱形 | 移动关键帧时间 |
| 右键菱形 | 删除关键帧 |
| Ctrl + 滚轮 | 横向缩放；普通滚轮横向滚动 |
| 下方关键帧编辑器 | 精确改时间、开关、位置、朝向 |

---

## 时间轴如何对齐 GakuMotion

- 插件每 120 ms 调一次 GakuMotion 的 `state.get`，读 `player.state/time/duration/speed`。
- **播放中**：灯光严格跟随 `player.time`，暂停即定格；跳转/循环后会立即对齐。
- **暂停中**：播放头由面板预览时间驱动，方便逐帧摆灯。
- **未连接 GakuMotion**：面板仍可手动拖播放头、打点、存预设，只是不会自动走时间。

---

## 切场景崩溃 / 打开摄影界面崩溃

v0.4.2 及更早版本在切换场景时会对已销毁的灯、灯位小球、人物打光 Volume 继续调用 Unity 方法，
导致 `GakuLTM.log` 里大量 `managed exception in invoke` 并最终崩溃。**v0.4.3 已修复**（存活检查 + GC 根 + 失效重扫）。

如果旧版本频繁崩溃，先按下面的「游戏无响应」步骤禁用插件，再升级。

## 游戏无响应 / 卡死怎么办

先完全退出游戏（任务管理器结束 `gakumas.exe`），然后：

1. 到 `GakuLoader\plugins\` 把 `GakuLTM.dll` 改名（如 `GakuLTM.dll.off`）或删掉，重启游戏确认恢复正常。
2. 安装 **v0.4.1 或更新**（v0.4.0 有一处 WebView2 线程调用 Unity 的死锁，已修复）。
3. 重新进游戏后，先只开一个功能测试：先只开「显示灯位」，正常后再试「人物打光」。

`GakuLTM.log` 会记录 `actor lighting found=...`、`created light ...`、`camera found=...`，出问题时把这个日志发我。

## 为什么灯照不到人物

学偶的人物不是用 Unity 实时灯照亮的，而是游戏自带的 toon 光照：由场景 Volume 上的 `VL.Rendering.VLActorParameter` 控制主光颜色/方向、补光、轮廓光和「附加光强度」。
所以：

- 新建的 Spot/Point 灯默认只照亮舞台、道具、地面，**不会**改变人物身上已有打光。
- 打开顶部 **人物打光** → 勾选「接管人物附加光」→ 把「附加光强度」调到 1–3 → 应用。之后场景灯和自建灯会作为附加光叠加到人物身上。
- 关闭接管或点「复位」会恢复游戏原本的人物打光。

## 灯位偏、照不到人物？

v0.8.3 起会**自动识别人物**并以其为中心摆灯：预设载入、新建灯时优先用人物位置（`VLActorParameter`），
找不到人物才用镜头。移动条里的 **灯组对准人物** 可以随时把整组灯重新围到人物周围。

如果仍然偏：

预设灯组默认摆在**镜头前方 6 m** 的舞台中心周围。如果人物不在这个位置：

1. 选中任意自建灯 → 移动条里把 **灯组距离** 改成人物大概的镜头距离（摄影棚通常 4–8 m，Live 舞台 8–20 m）→ 点 **灯组对准镜头**。
2. 整组灯会按新中心重新摆位；之后再用「移动」条单独微调某盏灯。
3. 还是不准的话，看日志 `created light ... center=x,y,z` 的坐标，结合「显示灯位」的小球手动对位。

## GakuMotion 显示未连接

v0.7.5 起会自动重连：`state.get` 失败就重新查询服务表，每 10 秒刷新一次。
如果仍显示未连接，看 `GakuLTM.log` 里 `gakumotion service query status=` 的返回值：

- `-4 (UNAVAILABLE)`：GakuMotion 没加载或服务没注册
- `-2/-3`：版本/结构不匹配（GakuMotion 与本插件 ABI 不一致）
- 没有这行：插件没执行到轮询（看是否 `api ready`）

## 场景切换崩溃

v0.7.3 及更早在场景切换时会用 `FindObjectsOfType(Camera)` 枚举相机（`GakuLTM.log` 里的
`camera enumerate fallback`），可能崩在托管代码。**v0.7.4 已移除枚举**：只在渲染回调读 `Camera.current`，
`Camera.main` 为空时保留上一次相机位姿。

## 关了灯还有光影？

那是烘焙 Lightmap / 环境光 / 自发光材质，不是 `Light` 组件，关灯关不掉。
打开顶部 **压暗环境光** 可把 `RenderSettings.ambientIntensity` 压低（默认 0.15），让实时灯更突出；关掉开关即恢复。

## Live 自带灯光盖过自建灯？

打开顶部 **接管场景灯**：会把场景里非 GakuLTM 的灯关闭（`enabled=false`），只留自建灯。
关掉开关、点复位或退出时自动恢复。如果游戏演出又把灯打开，插件每 1.5 秒会补关一次。

## 灯光太暗？调「亮度×」

顶部 **亮度×** 是全局强度倍率（默认 10）：预设和关键帧里的强度都会乘以它。
摄影棚/舞台越大、环境越亮，数值需要越大（常见 10–50，最高 200）。试亮也走这个倍率。

## 看不到灯光效果？先点「试亮」

顶部 **试亮** 会把灯组所有灯白色高亮 2 秒：

- 亮 → 灯是好的，问题在预设内容（时间停在 0、颜色/亮度关键帧不对）
- 不亮 → 灯本身没生效（位置在场景外、light layer、或模板灯不可见），把 `GakuLTM.log` 的 `created light ... template=` 行发我

## 自带预设：SOS（摄影棚 / Live 两套）

安装包里有同一套 SOS 编排（128.8 s / 135 BPM）的两个场景版本：

| 预设 | 场景 | 灯组距离 | 灯位尺度 |
| --- | --- | --- | --- |
| `SOS_live` | **Live 舞台** | 14 m | ±5–11 m，高 6–10 m，范围 20–42 m |
| `SOS_studio` | 摄影棚·霓虹街区 | 6 m | ±3–5 m，高 2–6 m，范围 12–26 m |

灯组内容：

| 灯 | 作用 |
| --- | --- |
| SOS Key L / R | 正面主光，暖白→白，副歌最亮；右灯比左灯晚 0.22 s 形成宽度 |
| SOS Side L / R | 侧光，副歌按小节 cyan/magenta 交替，pre-chorus 左右扫动，终副歌三色轮换 |
| SOS Back | 背面轮廓，副歌蓝紫，终副歌转白 |
| SOS Top | 顶光，副歌前两小节半拍频闪 |
| SOS Floor L / R | 地面洗光，跟随侧光配色 |

用法：

1. 进入摄影棚（霓虹街区），场景里至少有一盏灯（作为复制模板）。
2. 面板 → 预设 → 载入 `SOS_neo`。插件会自动复制出 8 盏灯并绑定时间轴。
3. 用 GakuMotion 导入 `SOS_Motion.vmd` + `SOS_Camera.vmd` + `019_fuysos.wav`，播放时灯光按歌曲走。
4. 灯位不合适时，选中轨道用「移动」条或 `Ctrl+方向键` 微调（键帧里没有位置，所以调整会保留）。

## 怎么做 Live 现场那样的灯光秀

先说明现实边界：游戏 Live 的灯光秀是它自己的演出系统（灯位、光束、颜色轨道、频闪都写死在演出数据里），
第三方插件没法调出完全一样的光束和激光。用 GakuLTM 能做的是**用实时灯补一套类似效果的灯组**：

1. **准备 4–8 盏灯**：优先用场景里本来就亮着的灯（摄影棚灯、舞台灯柱）；不够就「＋ 新建灯光」复制几盏，
   分别放到正面、左右侧、后方（用「移动」条或 `Ctrl+方向键`）。
2. **先定基础色**：每盏灯设一个颜色和强度（比如正面暖白 6、侧后蓝紫 4），确认能看清打在舞台/背景上的光斑。
3. **跟 GakuMotion 对齐**：打开「跟随时间轴」，让播放头跟着歌曲走。
4. **打点做变化**：在副歌、转场、间奏处按「在播放头打点」，然后改这盏灯的颜色/亮度/朝向，再打下一个点。
   - 颜色渐变：A 点红 → B 点蓝，中间自动过渡
   - 频闪：同一颜色，0.1 s 内打两个点（亮/灭）重复几次
   - 扫光：邻帧改朝向 Y，灯头就会扫过去
5. **多灯错拍**：给每盏灯错开 0.2–0.5 s 打点，就能做出追光和波浪。
6. **存预设**：一套灯组调好后「预设 → 保存」，换歌可以复制修改。

限制：Unity 实时灯没有体积光束（看不到光柱），也不改人物（人物是 toon 光照，见上一节）。
要“光柱感”，只能用游戏自带的舞台灯光柱道具 + 复制它们的灯。

## 新建后找不到灯怎么办

按顺序试：

1. 左侧列表里带紫色 **自建** 标记的就是新灯；它在灯组里会被自动选中，下方「移动」条会显示当前坐标。
2. 点「移动」条里的 **移到视野中心**：把灯放到相机正前方 6 m 并对准镜头方向，正常情况下立刻能看到光斑。
3. 还是看不到时，看 `GakuLTM.log`：
   - 有 `camera found=0`：说明没探测到相机，新建会贴着场景里第一盏灯生成，先用「选中灯旁边」或手动坐标放置。
   - 创建位置在画面外：用「移动」条把 X/Y/Z 改到舞台范围（可参考场景里其他灯的坐标）。
4. 如果坐标明明在画面里、强度也不低，但画面毫无变化，多半是 URP 灯光层（Light Layers）过滤：把这盏灯的层设置情况连同日志发我，我改成复制相机/场景灯的 mask。

## 安全与回退

- 每盏灯第一次被本插件改动前，记录 **原始快照**（开关、颜色、强度、范围、聚光角、位置、旋转）。
- **复位**：恢复全部快照 → 清空灯组 → 关闭跟随。可在任何时候执行。
- **关闭跟随**：只停止关键帧驱动，并把灯光的位置/朝向/开关恢复为快照值；静态参数（颜色/强度等）保留。
- 若 Live 原生导演在每帧后段改写灯光，本插件会在 **渲染帧回调**（`gakuloader.render-frame`）里最后写入，保证画面使用我们的值；若该钩子不可用会自动退回 `onTick`。
- 建议只在单机 / 离线场景使用；在线模式下的客户端修改可能违反用户协议。

---

## 已知限制

- 只操作 `UnityEngine.Light` 组件；**不会**改自发光贴图、Lightmap、后处理体积或角色打光 Volume。
- 自建灯最多同时存在 **12 盏**；离开当前 Live 场景（场景切换/重载）时随场景销毁，不跨场保留。
- 灯光若挂在会动的父节点上，本插件写的是世界位置/世界朝向，父节点的运动会失效（这正是「灯位跟着走」需要的效果）。
- 动画只在被 `跟随时间轴` 驱动时写入；未打点的灯不动。
- 上限：64 盏灯、每盏 4096 个关键帧、12 盏自建灯。
- 自建灯不带 Cookie/阴影贴图，阴影关闭（`shadows = None`），避免额外开销与穿帮。
- 「显示灯位」的小球用 `GameObject.CreatePrimitive` 生成，材质是 Unity 默认材质；在 URP 下可能显示为粉色/白色，仅用于定位，不影响灯光本身。
- 人物打光接管只改「附加光强度」；主光颜色/方向等仍由游戏导演控制。
- 旋转插值走四元数最短路径；若两帧朝向相差接近 180°，表现为快速翻转。

---

## 构建

需要 C++20 编译器，二选一：

1. **便携 Zig**（推荐，仓库同级的 `tools_mingw\zig\zig.exe` 会被自动使用）
2. **MinGW-w64 g++**：`-Compiler "D:\tools\mingw64\bin\g++.exe"`

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
# 或
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Compiler "C:\msys64\mingw64\bin\g++.exe"
```

产物：`dist\GakuLTM.dll` + `dist\GakuLTM.UI\`。

源码结构：

```
src/GakuLTM.cpp          插件全部逻辑（IL2CPP、时间轴、面板协议、预设）
include/                 GakuLoader 插件 ABI（GakuPlugin.h / Metadata / WebPanel）
ui/                      WebView2 面板（原生 HTML/CSS/JS，无构建步骤）
docs/DESIGN.md           架构、线程模型、面板协议
```

---

## 实机验证清单

| # | 检查 | 预期 |
| --- | --- | --- |
| 1 | F1 能看到「GakuLTM 灯光台」，打开不白屏 | 面板出现品牌栏与灯光列表 |
| 2 | 进 Live 后左侧列出灯 | 名称/路径/类型正常，数量与场景相符 |
| 3 | 加入一盏灯，调强度 | 画面灯光亮度立即变化 |
| 4 | 开跟随，播放歌曲 | 播放头跟着 GakuMotion 时间走 |
| 5 | 两个不同时间点打点、改朝向 | 播放到两点之间时灯平滑转向 |
| 6 | 暂停后拖播放头 | 灯立即停在对应姿态 |
| 7 | 保存预设 → 复位 → 载入预设 | 灯组与关键帧恢复 |
| 8 | 复位 | 所有灯恢复原始参数，GakuLTM 灯组清空 |
| 9 | 退出 Live 再进 | 不崩溃；上一场的灯会显示「未找到」 |
| 10 | 关闭游戏 | 日志 `GakuLTM.log` 无异常堆栈 |

> 实机验证需要你自己跑一轮，上面的结果请回填到 `docs/TEST_NOTES.md`（可新建）。


## Live 场景速查（v0.9.x）

- **载入 `SOS_live`**：自动复制 8 灯，灯位围绕人物，亮度倍率 30；不会自动关场景灯
- **灯组对准人物**：读演员 Renderer 包围盒中心重新摆灯（日志 `actor center from renderer bounds ...`）
- **接管场景灯**：关掉 Live 自带灯（跳过主光），复位/退出恢复
- **压暗环境光**：压低烘焙环境光，让实时灯更明显
- **亮度×**：全局强度倍率（10–80 常见）；**试亮** 用于确认灯是否生效
