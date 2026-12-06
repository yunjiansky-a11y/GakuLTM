## 开发快照（2026-12-06）

- 移除已定位到崩溃的游戏内 MMD 加载及材质写入路径。
- 加入 Blender 离线 SOS 时间轴、灯光往返、后摆布料和发束烘焙脚本。
- 本地构建与 Blender 抽查已完成。游戏内预设加载、角色绑定和全段视觉回归仍待验证。参见 [Blender 开发说明](docs/BLENDER_WIP.md)。

## v0.9.95（未发布：隐藏 MMD 材质入口）

- 引擎侧 AssetBundle 加载不可用（见 0.9.93/0.9.94），MMD 材质入口从面板隐藏（代码保留）。
- 后续方向：离线 Blender/MMD 管线（Gakumas-PMX-Export 导出模型后按 MMD 流程打光渲染）。

## v0.9.94（未发布：确认异步请求不完成，非 GC 问题）

- 诊断：`LoadFromFileAsync` 返回的请求对象 `IsAlive=1`（未被 GC），但 `isDone` 恒为 false，
  说明本构建的异步 AssetBundle 创建不推进（空实现），排除「对象被回收」假设。
- GC 句柄在本作会触发 GameAssembly 保护校验（v0.9.45 已记录），因此不采用加句柄方案。
- 外部加载维持禁用；开启 MMD 材质不会崩溃。

## v0.9.93（未发布：修复版本字符串误用导致的崩溃）

- 根因：`GameUnityVersion()` 把 `Application.unityVersion`（System.String）当 UnityEngine.Object
  传给 `Object.get_name`，属于无效调用，开启 MMD 材质时必崩（UnityPlayer 偏移 0xBD0B6）。
  改为直接读取 Il2CppString（length@0x10 / chars@0x14）。
- 修复后逐段定位到的引擎限制（仍然禁用外部加载）：
  - `AssetBundle.LoadFromFile`：方法查找为 null（裁剪）
  - `AssetBundle.LoadFromMemory`：调用即崩（SRM 路径已用 runtime_invoke，仍崩）
  - `AssetBundle.LoadFromFileAsync`：请求能创建，但 `isDone` 永远 false，永远不完成
- GakuSRM 侧改动（未推送）：AssetBundle 裸函数指针改 `il2cpp_runtime_invoke`、头文件守卫、加载日志；
  并用 zig 重新编译通过。
- 结论：本构建下 IL2CPP 侧无法加载外部 AssetBundle；同机 `gakumas-mod-runtime`（托管）可成功加载
  shader bundle（其 BUILD-NOTES 记录 "Actual Unity loading succeeded"），后续应走托管插件路线。

## v0.9.92（未发布：AssetBundle 崩溃定位结论）

- 复现矩阵（均为 6000.0.77f1 打包）：URP shader bundle、Built-in shader bundle、
  **仅含 TextAsset 的 814 字节 bundle** —— 开启 MMD 材质后全部崩在 UnityPlayer 偏移 0xBD0B6。
- 结论：本游戏构建**加载任何外部 AssetBundle 都会崩**，与 shader、管线、bundle 版本无关；
  `AssetBundle.LoadFromFile` 已被裁剪，`LoadFromMemory` 可用但调用即崩。
- GakuSRM 侧已修：4 处 AssetBundle 裸函数指针调用改为 `il2cpp_runtime_invoke`，
  并给重复头文件加守卫（修复编译），但引擎侧崩溃与 ABI 无关。
- LTM 行为：外部加载默认禁用，开启 MMD 不会再崩（实测崩溃计数不增加）。

## v0.9.91（未发布：MMD 材质安全收口）

- 外部 AssetBundle 加载实测会在 **UnityPlayer 内稳定崩溃**（偏移 0xBD0B6），
  SRM `loadShader` 与自建 `LoadFromFileAsync` 两条路径都一样；bundle 已用
  Unity 6000.0.77f1 重新打包仍复现，故不是版本不匹配问题。
- 处理：**禁用外部 bundle / SRM 加载**，只保留游戏内置受光 shader 兜底；
  开启「MMD 材质」不会再崩溃（实测崩溃计数不增加）。
- 保留：Unity 版本校验（未来恢复加载时拒绝不匹配 bundle）。
- 面板文案：实验功能默认停用。

# v0.9.44 — Actor lighting callback serialization\n\n- Serialize actor Volume discovery, writes, and readback on the same render-frame callback.\n- Keep the Tick fallback only when the render-frame hook is inactive.\n- Replace UI/preset direct writes to `g_actor.nextResolve` with an atomic re-resolve request.\n- This addresses a confirmed C++ data race in the v0.9.43 hotfix1 actor-lighting path.\n- Does not yet add direct Renderer lighting; game toon-renderer compatibility must be verified before implementing that path.\n\n# v0.9.43 hotfix 1 — compile fixes

- 修复 `listRead` 未声明导致的编译错误。
- 将残留的 5 处 `CallInstance` 调用改为 `InvokeEx`，不恢复直接函数指针调用。
- 修正 ToolState 版本字符串。

# v0.9.43 — GCHandle ownership, profile component access and IL2CPP invocation

- 修复扫描结果替换时自建灯 GCHandle 未转移、旧句柄被提前释放的问题。匹配同时要求 InstanceID 与 IL2CPP wrapper 指针一致。
- Unity 托管方法统一经 `il2cpp_runtime_invoke` 调用，移除 `InvokeOk` 中对 setter/getter ABI 的直接函数指针假设。
- 人物打光扫描同时检查 `profile` 与 `sharedProfile`。
- `VolumeProfile.components` 支持 getter 与实例字段两种读取方式；增加 getter、Count、Item 失败日志。
- 本版本仍需 Windows 工具链构建及游戏内验证；不宣称已通过实机测试。

# v0.9.42 — actor lighting discovery and IL2CPP safety

- `VLActorParameter` lookup now falls back across all loaded assemblies when the expected URP assembly lookup fails.
- Fixed actor type-object initialization order and accepts derived actor-parameter component classes.
- Initialized the missing `SceneManager` / `Scene` class lookups so hierarchy scanning can use the active scene APIs.
- Added stage-by-stage actor lighting scan diagnostics (scene objects / Volumes / Profiles / components / matches).
- Added rate-limited readback logging for actor additive/override writes.
- Routed selected static Unity methods (`Object.op_Implicit`, `Destroy`, `Instantiate`, `FindObjectsOfType`) through `il2cpp_runtime_invoke` to avoid fragile direct-call ABI assumptions.
- Preserved the v0.9.41 UI hotfix and the existing created-light reuse / deferred GCHandle retirement behavior.
- Source-only release; Windows build and in-game validation are still required.

# v0.9.41 — lifecycle and preset switching refactor

- Reuse same-name generated lights and disabled generated lights when switching rigs.
- Avoid duplicate GCHandle roots on reused Unity Light objects.
- Retain handles after `Object.Destroy` until the Unity wrapper reports fake-null.
- Rebind tracks when wrapper pointers change, even if InstanceID is unchanged.
- Remove nested `g_mutex` acquisitions in reset, deferred-create scan, and scene override paths.
- Add regression checks for reuse, handle lifetime, track rebinding, and lock discipline.

# GakuLTM 更新记录

## v0.9.95（未发布：移除 MMD 实验的崩溃路径）

- 删除引擎侧 AssetBundle 直接加载（`LoadFromFile` 被裁剪 / `LoadFromMemory` 崩溃 / `LoadFromFileAsync` 卡死）
- 删除材质数组写入（`get_sharedMaterials` / `set_sharedMaterials` 在本作会崩）
- MMD 材质现在只有一条路径：GakuSRM 服务取 shader → 新建材质 → `set_sharedMaterial`（单材质槽身体）
- 摄影棚多材质槽角色不替换，仅记日志；不再有任何会崩的分支
- 实验开关仍默认关闭（`plugins/GakuLTM/mmd.experimental` 或 `GAKULTM_MMD_EXPERIMENTAL=1`）
- 测试：224 项通过

## v0.9.89（未发布：MMD 材质实验分支 + 安全门控）

- 新增 MMD 材质实验功能（自定义受光 shader，通过 GakuSRM `gakusrm.assets/v1` 加载 AssetBundle）
  - 面板「人物打光」新增开关 + 轮廓光/环境光滑块，参数实时推送到材质
  - 主页单材质槽角色可正常替换，轮廓光滑块实测产生 6.35 的像素差异
- **默认关闭**：需设置环境变量 `GAKULTM_MMD_EXPERIMENTAL=1` 才允许开启
  - 未开启时点开关只返回 `experimental disabled`，不替换材质、不会崩
- 已知限制：摄影棚角色身体网格为双材质槽，单材质接口只能换槽 0（外观基本不变）；
  数组写入方案（`set_sharedMaterials` + 写屏障）实测会让游戏崩溃，已撤回
- 稳定性修复：shader 生命周期校验（场景切换后 SRM 卸载 bundle 导致缓存的 Shader 失效）、
  场景加载期间不调用 SRM 加载接口、Camera.main 结果缓存 + 存活校验
- 测试：C++ 224 项 + preset 回归

## v0.9.88（未发布：头发过渡 + 附加光 + Live 多人打光）

- **头发过渡与“发白/断层”**（上一版平铺提亮阴影造成的）
  - 改为只覆盖 `shadeColorMultiply`（位 1），**不再写** shadeColorAdditive
  - lightColor / rimColor / mainLightAngle / rimAngle / rimPower 全部交还原生
  - 阴影按倍率轻微提亮（1.0 → 最高 1.45），保留阴影内部渐变，不会整片刷白
  - 实测摄影棚：关 / 0.25 / 1.0 / 2.0 四档，人物 ROI 137.5 / 135.9 / 136.4 / 136.8，
    画面无发白、无新断层；代价是附加光变化较轻微（见下方说明）
- **Live 多人打光**：actor multi 调度（回调收集 actor → 每人一套 Key/Rim 灯，最多 4 人/8 灯，
  TTL 1.5s、场景切换 3s 挂起后重新识别、复位回滚）
  - state 新增 actorCount / actorIds / riggedActors / multiStatus / multi；面板新增「多人独立补光」
  - 实测：3 人舞台 actorCount=3 / riggedActors=3 / created=6；Live 场景（env_3d_live_unit001，3 位偶像）同样 3/3/6
  - 关闭回滚、切场景重识别均正常，无崩溃
  - 引擎限制：VLActorParameter 是全局 Volume 参数，逐人 toon 颜色不可行；逐人独立的是灯位/朝向/颜色
  - 新增工具 `gakultm.actor_multi {enabled}`
- 测试：C++ 224 项 + preset 回归（含「只覆盖 shadeColorMultiply」不变量）
- 注：未发布 Release

## v0.9.85（未发布：灯数上限 / 原生基准 / 安全参数集同步 / 环境自适应 / UI）

- 灯数上限：硬上限 14 → 32，默认软上限 24；面板新增「灯上限」输入（4~32）；state 输出 lightLimit / lightCount
  - 实测：20 灯测试预设 `preset rig queued=20`、`created=20` 全部创建成功
- 原生基准：人物打光以游戏 VLActorParameter 类默认值为基准（实测 additive=1.0、lightColor=白、
  shadeMultiply=白、shadeAdditive=0、rimColor=0），阴影改为恒等，人物更贴原生
- 全参数集同步：新增「发现并写入所有 VLActorParameter 实例」能力
  - 安全化：只在场景切换 3 秒后稳定时做一次遍历；只检查名字含 volume 的对象；写入/还原前校验场景 handle；
    场景切换后 3 秒内挂起人物打光写入与维护
  - 实测 Title/Home 场景 volumes=0、found=0（该场景无 Volume 对象），需在摄影棚场景确认是否命中
- 环境自适应：按场景现有灯光平均强度算附加光倍率（亮场 ×0.90、暗场最高 ×1.80），state 输出 adaptive
- UI 修复：`移动选中灯` 补上横向工具栏样式（原先无 CSS 导致纵向堆叠、遮住灯组列表），灯组列表保底高度 120px
- 测试：C++ 170 项 + preset 回归通过
- 注：本版尚未发布 Release；0.9.85 期间出现过两次脚本化场景切换崩溃，已加场景挂起保护

## v0.9.84（最终版：附加光可见 + 头发自然）

- 恢复人物 toon 光照覆盖，但改为「接近原生默认值 + 轻微预设色调」：头发/面部明暗自然、无明显色块
- 面板「附加光」重新生效并有明显亮度变化（自测 additive 0→0.25→1.5→3.0 时，人物区域亮度 134.6→138.6→154.5→169.2）
- 主光仅混入 15% 预设灯色，阴影接近原生中性冷灰；附加光同时提亮阴影
- 整合替代 0.9.75 / 0.9.76 / 0.9.81 / 0.9.82 / 0.9.83（全部撤销）
- 光柱仍不包含（实验版 v0.9.74-beams-wip 归档）
- 已发布 GitHub Release v0.9.84-wip

## v0.9.83（已撤销：人物光照不覆盖 toon，附加光失效）

- 根本修复“头发部分有附加光、部分保持无光”：**不再覆盖游戏原生 toon 光照参数**
  （lightColor / shadeColor* / rimColor / 角度全部交还原生，Volume 只保留 additiveLightScale）
- 人物光照改走原生附加光通道：预设灯光只做补光，不再整体染色 → 头发/面部与原生一致
- 自测：开/关人物打光的画面差异均值从 18.6 降到 5.7（只剩补光差异）
- 整合替代 0.9.75/0.9.76/0.9.81/0.9.82（前四个全部撤销）
- 光柱仍不包含（实验版 v0.9.74-beams-wip 归档）
- 已发布 GitHub Release v0.9.83-wip

## v0.9.82（已撤销：头发色差修正）

- toon 主光/阴影全部改为近中性色：头发/皮肤保持原生色相，修掉大片灰色/土黄色块
- 阴影只做压暗（颜色接近中性白），不再给头发染上异色
- 预设人物打光：strength 1.0 / additive 0.25 / tint 白
- 近景自测：头发为均匀冷灰蓝，无明显色块
- 整合并替代 0.9.75/0.9.76/0.9.81；仅保留一个最新版
- 光柱仍不包含（实验版 v0.9.74-beams-wip 归档）

## v0.9.81（已撤销：人物光色修正）

- **整合 0.9.75 / 0.9.76 的全部修正**，并进一步修正头发色差（替代这两个已撤销的版本）
- 主光去饱和并偏冷：头发保持原生灰蓝，不再被暖光染黄
- toon 阴影改为偏冷中性色、允许蓝色通道 >1，明暗过渡平缓（修掉下半脸深色块）
- 预设人物打光调整为 strength 1.0 / additive 0.20 / tint [0.97,0.92,1.12]
- 自测：头发区域平均色 RGB (97.0,77.8,121.2)，原生 (97.1,73.2,124.9)，基本一致
- 光柱仍不包含在可用版（实验版 v0.9.74-beams-wip 归档）
- 已发布 GitHub Release v0.9.81-wip，并撤销 v0.9.75-wip / v0.9.76-wip

## v0.9.76（已撤销：修面部明暗色差）

- 人物 toon 阴影颜色改为跟随主光、整体提亮（shadeMix 0.15 / shadeScale 0.85 / shadeAdd 0.22）
- 解决近景下脸颊下半部出现明显「色差/硬边」的问题
- 光柱仍不包含（实验功能不推送）
- 已发布 GitHub Release v0.9.76-wip

## v0.9.75（最新可用版：移除实验光柱 + 修头部高光）

- 光柱功能从发布中移除：预设不再创建光柱，面板移除光柱控件；代码保留但默认关闭
- 修正人物头部高光过曝：主光限制到 1.0 左右、轮廓光收敛，预设强度下调
- 测试同步更新（170 项通过）
- 已发布 GitHub Release v0.9.75-wip（标注为最新可用版、不含光柱）

## v0.9.58（合成光柱可用）

- 光柱改由「圆柱体 + 场景发光材质」合成，不再依赖场景光柱模板
- 修复光柱不渲染：克隆对象显式 SetActive/启用 Renderer；layer 跟随角色层（Live=12）；
  自动扫描合并时保留 beamSynthetic/beamObject 等字段
- 光柱强度上限 6，颜色/亮度跟随 GakuMotion 轨道
- SOS_stage / SOS_live 各新增 2 道光柱（青/粉），预设 `beams: true` 默认开启
- 面板「允许光柱」开关可随时禁用
- 已发布 GitHub Release v0.9.58-wip

## v0.9.55（可控光柱）

- 面板新增「允许光柱」开关（默认关）；clean 模式下显式允许后才克隆体积光柱
- 光柱单独限幅：单柱强度上限 6（普通灯 80），避免体积光过曝
- 新增工具 `gakultm.beams`；Web/AutoTools state 增加 `beams` / `cleanLightMode`
- 无光柱模板场景安全跳过；Live 干净灯模式经用户实测已不过曝
- 已发布 GitHub Release v0.9.55-wip

## v0.9.54（Live 干净自建灯模式）

- Live 新增 `lightMode: clean`：不克隆舞台设备灯/光束，改为新建干净 Light（补 URP 组件）
  - 解决"克隆舞台灯导致光束翻倍、Live 全屏发白"的过曝根因
  - clean 模式下跳过光柱/beam 轨道（日志 `clean mode: skip beam`）
- Live 预设增益：SOS_live 12 / SOS_stage 14（此前为避免翻倍过曝压到 0.8/1.0）
- 摄影棚维持 0.9.53 人物打光优化；clone 模式不变
- 已发布 GitHub Release v0.9.54-wip

## v0.9.53（人物光照跟随预设灯 + 修掉关灯刷屏崩溃）

- 人物 toon 参数直接取预设轨道颜色：Key → 主光，Side/Floor → 彩色阴影，Back/Top → 轮廓光
- 主光/阴影/补光缩放拆分：主光 0.80×强度、阴影 0.62×强度，避免脸部爆白
- 预设强度：studio 1.25 / live 1.20 / stage 1.20
- 修复：关闭人物打光后未清引用，导致每帧重复关停 32 个 Volume、
  切场景时崩在 UnityPlayer（日志 `actor lighting restored` 刷屏）
- 实测摄影棚：人物 face 152（原生 153），脸部 R+8/B-14 明显偏暖，无过曝刷屏
- Live 校准：实测该段即使把自建灯 gain 降到 0.1，原生仍有约 12% 纯白 + 白色光束；
  gain 25 会把舞台光束翻倍放大到 34% 白。已把 SOS_live gain 降到 0.8、stage 1.0，
  只做轻量补光（后续可加“干净自建灯/不克隆舞台光束”模式）

## v0.9.51（人物 toon 光照直接跟随预设灯颜色）

- 人物主光/阴影/轮廓光不再用固定暖色，而是读取预设轨道：
  - Key 灯颜色 → lightColor（主光）
  - Side/Floor 灯颜色 → shadeColorMultiply/Additive（彩色阴影）
  - Back/Top 灯颜色 → rimColor（轮廓光），Back 灯位置 → rimAngle
- 阴影亮度随 Toon 打光强度缩放，预设默认强度上调（studio 1.70 / live 1.60 / stage 1.50）
- 面板「人物打光」提示更新：附加光滑杆控制场景灯叠加，颜色/方向由预设灯决定

## v0.9.49（Live 相机可见人物打光 + 预设亮度校准）

- 修正：面板构建源在 `ui/`，之前只改了 `GakuLTM.UI/`，导致发布包与安装目录仍是旧面板
  （人物打光弹窗缺 Toon 强度 / 轮廓锐度滑杆）。已同步并重新构建。

- 人物打光 Volume 改为 32 个层各一份：Live 拍摄相机 volumeLayerMask 不同也能采样到
- 预设人物打光调亮：studio additive 0.30/strength 1.30；live 0.25/1.20；stage 0.20/1.20
- 预设增益：live 25→8、stage 25→10，缓解 Live 过曝
- 实测摄影棚人物 head 亮度 160（原生 157），不再偏暗

## v0.9.48（预设自带人物打光）

- 修复"导入预设后人物不像预设打光"：预设此前只管环境灯，人物 toon 光照保持原生
- 三个预设自带 actorLighting：studio 暖色 additive 0.15 / live 微暖 0.20 / stage 冷白 0.10
- 预设解析 actorLighting.color/rimPower；载入即创建 priority=10000 人物打光 Volume
- 面板人物打光弹窗新增 Toon 打光强度 / 轮廓光锐度滑杆

## v0.9.47（Live 换场景崩溃修复 + 人物打光 Volume）

- 修复：Live/任意场景切换后，旧场景的自建灯与轨道仍被写入 → GameAssembly 崩溃
  - 主线程检测 `Scene.get_handle` 变化，立即丢弃旧场景全部引用（不触碰已销毁对象），1.5s 后自动重扫
  - 实测：Live 播放结束 → 再进 Live → 再导入预设，全程无崩溃
- 人物打光改为 GakuMotion 方案：自建 priority=10000 全局 Volume + VolumeProfile + VLActorParameter
  - 写入 lightColor/shadeColorMultiply/shadeColorAdditive/rimColor/mainLightAngle/rimAngle/rimPower/additiveLightScale
  - 主光方向由 rig Key 灯相对人物的方位推导，支持 color/strength/rimPower/additive 参数
  - 实测：强制红色主光后人物整体变红（head R-G 67.9→124.6），关闭后完全恢复；全程无崩溃
  - 修复 AutoTools 适配层只转发 enabled/additive、丢失 strength/color 的问题
  - 面板「人物打光」新增 Toon 打光强度 / 轮廓光锐度滑杆
- 预设新增 actorLighting.strength/rimPower；增益 studio 30 / live 25 / stage 25

## v0.9.45（扫描回到 0.8.2 + 保留新功能）

崩溃根因（VEH + minidump + 反汇编确认）：`GameAssembly+0x94099B` 是 GC 对象页校验
（`cmp byte ptr [rbx+0x20],4`），0.9.44 引入的 `GetComponent(Type)` / `il2cpp_type_get_object`
Type 参数 / 大量 GCHandle 会把非托管指针当托管对象送进该路径。

- 扫描**完全恢复 v0.8.2 写法**：直接枚举 Light + 直调 getter + 先拷贝指针；不建 GCHandle、不调 GetComponent
- **全局停用 GCHandle**（与 0.8.2 对齐）
- 保留全部新功能：预设按名复用、非破坏复位、标记只禁用、线程守卫、UI 合并版
- 预设默认 gain：studio 30 / live 25 / stage 25（实测 env 亮度 +8~+19）
- 自测：扫描 4→12、连续扫描、四组预设切换、复位、复位后重载 全部通过

## v0.9.39（预设不亮诊断 + 亮度回调）

- 单灯强度硬上限 40 → **80**
- 预设默认亮度：studio 12 / live 10 / stage 10（原 8/6/6）
- 预设载入日志：`preset loaded tracks=N gain=X`
- 首次应用轨道日志：`apply track=<名称> raw=<强度> gain=<倍率> written=<实际写入>`
  用于区分「写进去了但太暗」与「轨道根本没绑上」
- 修复重复载入/切换预设时旧自建灯占满 12 灯上限、轨道误绑定同名旧灯的问题：载入新 rig 时先排队清理旧自建灯，再分帧创建新灯
- 修复无关键帧轨道的 `enabled` 只更新缓存、不实际写入 Unity Light 的问题
- 修复 Unity InstanceID 被复用时按 ID 误绑定其他灯的问题：ID 匹配同时校验名称
- 增加未解析轨道、创建失败和实际写入强度日志
- 安装脚本现在会把内置 JSON 预设复制到 `<plugins>\\GakuLTM\\presets`，并保留用户自定义预设
- 修复 JSON 对象树使用 `vector<pair<string, Json>>` 的递归不完整类型问题，改为递归 `vector<Json>` 节点存储键名
- 本源码包需要在 Windows + MinGW/Zig 环境重新构建 DLL；没有附带伪造的已编译 DLL 哈希

## v0.9.38 修订（合并社区 UI 修改）

- `GakuLTM.UI/app.js`：新建灯在**没有场景灯模板**时，允许用「镜头前」或「手动坐标」创建；
  「选中灯旁边」仍要求场景里至少有一盏灯
- `install.ps1`：同时兼容发布包根目录布局与 `dist/` 构建布局
- DLL 无改动（仍为 0.9.38，MD5 `104f7c2bb260…`）

## v0.9.38（建灯回读校验 + 诊断工具）

现象：载入预设后自建灯过曝且面板改不动 → 怀疑创建时 setter 根本没写进去，
灯保留模板的原始亮度/名字。

- 建灯后**回读校验**名称/强度/类型；不一致时用 runtime_invoke 强制重写一次，并记日志
  `create verify <名称> -> name='...' intensity=... type=...`
- 新增工具 `gakultm.diag`：返回 setter 指针是否解析到、最近一次回读结果、created/gain
- 若回读仍不一致，下一版把 setter 分派改为按运行时类型表选择签名

## v0.9.37
## v0.9.37（审计：面板处理器不再直接操作 Unity）

审计发现 `lighting.rig` / `lighting.ambient` / `lighting.sceneLights` 三个处理器
在 **WebView2 线程**里直接调 Unity（RigCenter、ApplyAmbientDimLocked、SetSceneLightsEnabledLocked），
其中 `lighting.rig` 还会直接写 Transform——与崩溃前最后一条日志完全吻合。

- 三个处理器改为只写请求原子量，主线程 Tick 执行
- 新增 `RecenerRigLocked`，只在主线程调用
- 自检新增：三个处理器不得直接调用 Unity API（按调用次数上限检查）

## v0.9.36
## v0.9.36（一次性完成：全部 Unity 调用直接化 + 两种建灯方式并存）

不再逐点打补丁，这一版把所有已知热路径统一改成函数指针直接调用：

- **setter 分派器**：`InvokeOk` 按方法指针分派为直接调用（颜色/强度/范围/角度/类型/阴影/
  LayerMask/SetActive/SetName/位置/旋转/缩放/环境光），未知方法才回退 runtime_invoke
- **Instantiate / Destroy / IsAlive** 全部直接调用
- **扫描**：`FindObjectsOfType(GameObject)` + `GetComponent(Light)` 直接调用（同 GakuSRM）
- **两种建灯方式并存**：
  - 有真实灯模板 → 克隆（首选）
  - 完全没有模板 → 新建，但补 `UniversalAdditionalLightData`，并继承真实灯的 Layer
- 过曝上限保持 40，预设亮度 studio 8 / live 6 / stage 6

## v0.9.34（过曝修复：强度上限 300 → 40）

拍照模式整屏惨白：单灯强度上限 300 + 预设亮度×18，等于把舞台拉到极端曝光。

- 单灯写入强度硬上限 **300 → 40**
- 预设默认亮度：studio 24→8、live 30→6、stage 18→6
- `SOS_stage` 面部光 0.8、光柱 1.2（乘以亮度×6 后约 5–7）
- 需要更亮时手动加「亮度×」，上限仍为 200（单灯封顶 40）

## v0.9.33（热路径去 runtime_invoke：IsAlive 直接调用）

建灯后 1–2 秒崩溃，固定偏移 0x94099b。这个窗口里每帧、每个轨道都会调用
`IsAlive()`，而它内部走 `il2cpp_runtime_invoke(op_Implicit)` + 装箱。

- `IsAlive` 改为**直接函数指针**调用 `Object.op_Implicit`
- 自检新增：热路径不得通过 `InvokeEx` 调用 `aliveCheck`
- 说明：GakuSRM 能稳定每秒扫全场景，关键就是所有 getter 都直接调用、不做 runtime_invoke

## v0.9.32（按 GakuSRM 的做法重写扫描：直接函数指针）

参考 [GakuSRM](https://github.com/yunjiansky-a11y/GakuSRM)：它每秒 `FindObjectsOfType(GameObject, true)`
扫全场景都稳定，区别是**用 Native 函数指针直接调用**，不走 `il2cpp_runtime_invoke`（不装箱、不产生托管异常）。

- 扫描改为：`FindObjectsOfType(GameObject, true)` 直接调用 → 每个物体 `GetComponent(Light)` 直接调用
  → 属性读取全部走直接函数指针（`ReadIntDirect/ReadFloatDirect/...`）
- 不再在扫描里调用 `BuildPath`（去掉大量 invoke）
- 层级遍历保留为兜底
- 模板仍只克隆真实灯（新建灯路径保持关闭）

## v0.9.31（回滚到“只克隆真实灯”）

实机日志：所有灯都是 `template=0()` 新建、然后互相克隆 → Layer 错误不可见、
缺少 URP 附加灯组件，写属性时在 GameAssembly 崩溃（0x94099b）。

回到昨晚验证过的做法：

- **删除“无模板新建灯”路径**，没有模板就报错而不是硬建
- 模板查找顺序：灯列表 → 场景层级 → **一次 FindObjectsOfType(Light) 兜底**
- 手动扫描：层级为空时同样回退到 `FindObjectsOfType`（面板打开仍不自动扫描）
- 自检规则更新：findAll 只允许出现在这两处兜底；禁止 `AddComponent(Light)`

## v0.9.30（自建灯不可见修复：先找真模板再克隆）

日志：第一盏 `SOS Key L template=0()` —— 无模板新建，Layer 是默认层，
相机剔除后不可见；后续灯又都克隆它，整组灯一起消失。

- 没有模板时，先**按场景层级找一个真实灯**（跳过 shaft / SOS 前缀 / 方向光）作为模板
- 找到了会写日志 `template light from scene: <名称>`，并加入灯列表供后续克隆
- 只有场景里确实找不到灯时才新建 GameObject + Light

## v0.9.29（导入预设崩溃：面板线程非法调用 Unity）

崩溃前最后一条：`lighting.tracks.set` → 1.6 秒后 GameAssembly 崩溃。
`tracks.set` 和 `preset.load` 在 **WebView2 面板线程**里直接调用了 `ResolveTracksLocked()`
（内部会调 il2cpp、创建 GC 根句柄），这是非法的，崩溃只是时间问题。

- 面板线程只做数据替换；旧轨道移入 `g_retiredTracks`，由主线程统一释放句柄
- 轨道解析只保留在 Tick（主线程）
- 新增自检检查？后续补：面板线程不得调 Runity API

## v0.9.28（对准人物时崩溃修复）

崩溃前最后一条：`lighting.rig` → 重定位 12 盏自建灯 → 1.7 秒后 UnityPlayer 崩溃。
原因：自建灯的 Unity 包装对象**没有托管根句柄**，场景切换/GC 后包装被回收，
重定位时写入悬空指针。

- 自建灯创建时对 `Light` 与 `Transform` 各持一个根句柄（有界：≤12 盏 × 2）
- 删除灯、扫描替换列表时正确释放句柄
- **扫描时保留仍存活的自建灯**（连同句柄），不被新扫描结果冲掉
- 重定位前同时检查 `IsAlive(component)` 与 `IsAlive(transform)`

## v0.9.27（场景切换崩溃修复）

崩溃前日志：`hierarchy source=camera.main` 在 300ms 内重复 7 次——
人物附加光解析失败后**每帧重试**，每帧遍历 642 个对象，切场景时撞上就崩。

- 人物附加光解析改为**固定 5 秒节流**（失败也不再每帧重试）
- 给正在驱动的灯（≤12 盏 × 组件/Transform）恢复**托管根句柄**：
  场景切换后 Unity 包装对象不会被 GC 回收，`IsAlive`/写入不会悬空
- 解析/解除绑定时正确 free 句柄；预设替换与复位时统一释放
- 自检新增“人物解析必须限频”检查

## v0.9.25（不依赖扫描也能建灯）

Live 里 Scene API 不可用，扫描取不到任何对象。既然预设建灯只需要一个模板，
干脆在**没有模板时直接新建 GameObject + Light**：

- `CreateLight` 无模板时走 `new GameObject(name)` + `AddComponent(Light)`，位置/朝向/颜色/强度照常设置
- 预设载入不再要求先扫描，直接排队建灯（有模板克隆，无模板新建）
- 日志会写 `create fresh light <名称>`，崩溃时能看出走了哪条路

## v0.9.23（Scene API 不可用时的取场景兜底）

日志：`api ready scene=0000000000000000/0000000000000000` ——
`SceneManager`/`Scene` 类在本作里没解析到，层级扫描自然拿不到根节点。

- 新增兜底：用 `Camera.allCameras` 取任意相机 → `GameObject.get_scene` 得到 Scene →
  再用该 Scene 对象自己的类调 `GetRootGameObjects`（不再依赖 SceneManager/Scene 类指针）
- 日志：`hierarchy source=manager|camera|none`、`hierarchy roots=N`、`hierarchy objects=N`

## v0.9.22（修复层级扫描为空）

`scan(hierarchy) empty` —— Scene 是值类型，实例方法 `GetRootGameObjects()` 必须传**拆箱后的数据指针**，
之前传的是装箱对象，导致取不到根节点。

- Scene 调 `GetRootGameObjects` 前先 `il2cpp_object_unbox`
- 新增诊断日志：`api ready scene=.../...`、`hierarchy roots=N`、`hierarchy objects=N`

## v0.9.21（自查后的清理：彻底移除 FindObjectsOfType）

发布前自查发现两处残留风险，已修复：

- 删除自建灯、复位后仍会**自动触发扫描** → 移除，只改内存列表/版本号
- 人物附加光解析仍用 `FindObjectsOfType(Volume)`（以及组件兜底）→ 改为**遍历场景 GameObject + GetComponent(Volume)**
- 现在运行路径中**没有任何 `FindObjectsOfType` 调用**；扫描只由「重新扫描」按钮 / `gakultm.scan` 工具触发
- 新增 `tools/selfcheck.ps1` 发布前自检门（检查禁用 API、自动扫描、强度上限，并跑编译/离线测试/UI 冒烟）

## v0.9.20
## v0.9.20（扫描改为手动遍历场景，不再 FindObjectsOfType）

Live 里点「重新扫描」反复卡死，日志都停在 `scan lights=N` 之后。
`FindObjectsOfType` 在这个游戏的 Live 场景不可用。

- 扫描改为 **从活动场景根节点手动遍历**（SceneManager.GetActiveScene → GetRootGameObjects → 沿 Transform 子节点），
  完全不再调用 `FindObjectsOfType`
- 找不到场景 API 或遍历为空时直接返回空列表，**不回退到 FindObjectsOfType**
- `SOS_stage` 预设默认关闭人物附加光（该路径也会 `FindObjectsOfType(Volume)`，先避开）
- 保留手动「人物打光」开关供单独测试

## v0.9.19（人物附加光：组件兜底 + 更高亮度上限）

实机日志：`actor lighting status: found=0 未找到 VLActorParameter`
——附加光接管根本没找到组件，所以人物当然没变化。

- 在 Volume 枚举失败后新增**兜底**：直接 `FindObjectsOfType(VLActorParameter, true)`（含未激活），
  找到后直接读写其 `additiveLightScale`
- 单灯强度上限 200 → **300**，让自建灯在 Live 的强光环境里更有存在感
- 状态 JSON 会反映 `actorLighting.found`，日志会写 `actor lighting found via component`

## v0.9.18
## v0.9.18（人物附加光正式开放）

实测结论：自建实时灯对**背景**很强（23–37），对**人物**很弱（4.6–7.4，且增益到 300 后饱和在 ~9.8）。
原因是角色用 `VL.Rendering.VLActorParameter` 的 toon 光照，普通 Unity 灯基本进不了角色着色。
单纯调灯位/亮度已经到顶，这就是“越做越不明显”的原因。

- **重新启用人格附加光接管**（`additiveLightScale`）：这是游戏自己控制“人物受环境光多少”的参数
- 预设支持 `"actorLighting": {"enabled": true, "additive": 2.0}`，`SOS_stage` 默认开启
- 面板顶部「人物打光」按钮重新显示，可手动开关/调附加光
- 自动化工具新增 `gakultm.actor_light {enabled, additive}`（主线程）
- 新增 `gakultm.preset_load` 之前已有的工具不受影响

注意：附加光接管会枚举场景 Volume（数量少），如遇卡顿/崩溃立刻关掉「人物打光」并反馈日志。

## v0.9.17（关闭开面板自动扫描）

日志：`panel shown` 后 1 秒自动 `scan`，即使只有 **14 盏灯**也卡死；此前 150/218/226 盏同样。
说明问题是“开面板 + 立即扫描”的时序，而不是灯的数量。

- **打开面板不再自动扫描**；需要时点顶部「重新扫描」（面板已初始化后再扫）
- 预设载入时若还没有灯列表：只挂起建灯并提示先点「重新扫描」，不再自动触发扫描
- 面板未扫描时提示「尚未扫描：请点顶部『重新扫描』」

## v0.9.16（光柱/脸部光修正，亮度回调）

实机：载入 `SOS_stage` 后 12 盏灯都建出来了，但 30 秒后崩溃（GameAssembly 0x82aa770），
且亮度过高。日志显示 beam 没找到真模板，退回到了 `Spot Light_LightShaft_cut-010`——
克隆带 LightShaft 的灯会复制光柱脚本，是崩溃高风险源。

- 模板打分对名字含 `shaft` 的灯 **−20**（不再被选中）
- `kind:"beam"` 必须找到名字含 `beam`/`volumetric` 的灯，否则**跳过创建**并写日志
  （不再退回普通聚光）
- 亮度回调：`SOS_stage` gain 30→18，面部光 4→1.5（范围 6→5、角 30→28），光柱 6→3

## v0.9.15（光柱 + 脸部主光）

需求：像 Live 现场那样的可见光柱；现有灯光打不到人物脸。

- 预设 rig 新增 `kind: "beam"`：克隆场景里名字含 `beam` 的灯（游戏自带的 Volumetric Light Beam），
  从而得到可见光柱；找不到时退回普通聚光
- rig 新增 `aim: [x,y,z]`：按“灯位置 → 中心+aim”实时计算朝向，可精确照到脸
- 新预设 **`SOS_stage`**（12 灯 / 12 轨）：8 盏基础灯 + `SOS Face L/R`（近距暖光对准脸）+
  `SOS Beam L/R`（克隆光柱灯，副歌升亮、蓝色/品红/白）
- `SOS_live` / `SOS_studio` 保持不变

## v0.9.14（限制扫描与列表规模，先保证不卡）

日志：面板一打开自动扫描，`scan lights=150` 后立即失去响应（无崩溃事件）。
结合此前 Live 的 218/226 次卡死，判断与大批量灯列表处理有关。

- 扫描上限 150 → **48**（只取激活灯）
- 面板 `lighting.lights` 响应最多 **48 条**，附 `total`/`truncated`，UI 显示 `48/218`
- 目标：先让 Live 里开面板、载入预设都不卡；需要浏览更多灯时再点「重新扫描」或搜索

## v0.9.13（建灯断点 + 模板偏好）

崩溃发生在预设载入后 ~1.5 秒、`UnityPlayer.dll`，日志里没有任何 `created light`，说明崩在克隆/配置第一盏灯的过程中。

- `CreateLight` 增加断点：`create begin` → `create clone=` → `create light component=` → `create configured, placing`
- 模板打分优先 `Point Light` / `Spot Light`，降低 `Equip_*`（装备灯常带额外组件）
- 下次崩溃日志能直接停在具体步骤

## v0.9.12（扫描/渲染减负 + 预设等扫描）

日志显示卡死仍发生在扫描 218 盏灯之后，且预设曾因“没有灯列表”而 `no template light` ×6。

- 扫描改为**只取激活灯**、上限 **150**（Live 的 218→大幅减少）
- 面板灯光列表**最多渲染 100 行**（超出提示用搜索过滤），状态轮询 250→400ms，时间轴 33→66ms
- 预设载入时如果还没有灯列表：**挂起建灯请求**，触发一次扫描，扫描完自动补建（不再 `no template light`）

## v0.9.11（面板布局重叠修复）

顶部工具栏开关太多，窄窗口下换行后溢出固定 52px 的栏高，把下面「灯组 / 移动选中灯」压住，右侧按钮也被截断。

- `body` 从固定网格行高改为 flex 纵向布局，顶部栏高度自适应
- 顶部栏允许换行（`flex-wrap`），开关标签不换行、按钮不收缩
- 灯组/轨道区域自动占据剩余高度，时间轴固定 280px，不再与顶栏重叠

## v0.9.10（建灯不再触发全场景扫描）

第二次卡死日志：

```
07:38:21.885 scan begin (requested)
07:38:21.886 scan lights=226
07:38:21.979 panel method: lighting.state
（之后无响应）
```

结论：卡在**建灯后自动扫描 Live 的 226 盏灯**这一步（v0.9.9 只是延后，没取消）。

- 新建灯完成后**直接把 LightInfo 并入内存灯列表**（id/名称/路径/位置都从刚克隆的灯读取），
  不再 `FindObjectsOfType` 全场景重扫
- 删除自建灯时同步从列表移除
- 预设载入不再触发扫描；面板/重新扫描按钮的行为不变
- 好处：Live 里载入 8 灯预设不再有 226 盏重扫，卡死路径被移除

## v0.9.9（预设载入卡死防护）

现象：Live 里载入 SOS_live 后游戏冻住，日志停在 `created light ...` 8 盏之后、`scan lights=166` 之后，无崩溃事件。

- 单灯写入强度**上限 200**（gain 放大后 8×60=480 会被截到 200），避免极端亮度拖垮渲染
- 创建灯后的自动扫描从 ~0.3–1.5 秒**延后到 2.5 秒**，避开 URP 新灯初始化最重的窗口
- 扫描前新增断点日志 `scan begin (requested)`，下次卡住能直接判断是扫描前还是扫描中
- `SOS_live` gain 60 → **30**（先保证稳定，需要更亮再手动调）

## v0.9.8 人物专项实测（2026-11-28）

在偶像拍摄（摄影棚·霓虹街区，960×540，人物居中）测量人物 ROI 与背景 ROI：

| 条件 | gain | 人物 ROI | 背景 ROI | 噪声 |
| --- | --- | --- | --- | --- |
| 原灯位（key 4.0 / ±3.0 m） | 60 | 4.59 | 23.16 | 1.01 / 0.29 |
| 原灯位 | 120 | 7.42 | 37.16 | |
| 收近加亮（key 8.0 / ±2.3 m） | 60 | 4.57 | 22.82 | |
| 收近加亮 | 120 | 7.14 | 36.77 | |
| 接管场景灯（关 4 盏） | 60/120 | 4.77 / 7.36 | 22.99 / 36.88 | |
| 极高亮度 | 300 / 500 | 9.57 / 9.78 | — | |

结论：

- 实时灯**能照到人物**，但只有背景的 ~1/5，且在 gain≈300 后**饱和**（9.8 封顶）
- 收近/加亮灯位的调优对人物**无增益**，已回滚到原参数（key 4.0、±3.0 m、瞄准点 +0.3 m）
- 人物天花板来自角色 toon 光照；要进一步提升需启用 `VLActorParameter.additiveLightScale` 附加光接管（当前出于稳定性停用，需单独验证）

## v0.9.8（Live 实测结论落地）

Live 场景（`env_3d_live_all001-00-noon`，256 盏场景灯）实测：

| 条件 | gain | 平均像素差 | 噪声 |
| --- | --- | --- | --- |
| 场景灯开（正常演出） | 200 | 19.0 | 21.4 |
| 接管场景灯后全画面 | 60 | 24.1 | 15.8 |
| 接管场景灯后全画面 | 200 | 39.1 | 15.8 |
| 接管后人物 ROI | 200 | 39.7 | 15.8 |

结论：演出自带的 256 盏灯 + 动态光束会完全盖住自建灯，**不接管场景灯时 Live 里几乎测不出贡献**；
接管后自建灯对舞台和人物都有效（约为噪声的 1.5–2.5 倍）。

调整：

- `SOS_live` 默认 `gain` 30 → **60**
- **不自动接管场景灯**：实测在 Live 里接管 256 盏灯后，演出结束切场景时游戏崩溃
  （`UnityPlayer.dll` 0xc0000005，01:04:08）；接管改为手动开关，建议在摄影/静止画面用，
  演出结束前先关掉接管恢复场景灯
- 自动接管请求仍保留主线程实现（`g_sceneOverrideRequest`），供后续「安全接管」使用
- 装灯 8 盏耗时多帧、无卡死

## v0.9.7（实测调优：默认亮度与瞄准点）

实测环境：摄影棚霓虹街区（env_3d_adv_studio），SOS_studio 8 灯，GakuAutoTools 提供帧差。

gain 扫描（dim=0.1 对比）：

| gain | 平均像素差 | 变化像素 | 噪声 |
| --- | --- | --- | --- |
| 10 | 1.76 | 8.2% | 0.4 |
| 20 | 3.08 | 17.9% | |
| 30 | 4.11 | 23.2% | |
| 45 | 5.77 | 30.7% | |
| 80 | 9.17 | 41.3% | |

调整：

- `SOS_studio` 默认 `gain` 12 → **24**（实测 mean≈3.6，约 6 倍噪声，肉眼可辨）
- 预设瞄准点从「身体中心 +1.2 m」降到 **+0.3 m**（Live +0.4 m），光束打在身体/地面上而不是头顶
- 新增 `gakultm.reset` 工具（清轨道并销毁自建灯），方便自动化回归
- 建灯分批（2 盏/帧）实测不再卡死

## v0.9.5（接入 GakuAutoTools：自动化测试工具）

- 向 `gakuautotools.registry/v1` 注册 3 个工具（ANY 线程，只碰原子变量，不调 Unity API）：
  - `gakultm.state`：灯数/轨道数/自建灯数/跟随开关/GakuMotion 状态/亮度倍率/接管状态
  - `gakultm.flash`：试亮（`seconds`、`intensity`）
  - `gakultm.gain`：设置全局亮度倍率（0.1–200）
- MCP 侧会自动映射为 `gaku_gakultm_state` / `gaku_gakultm_flash` / `gaku_gakultm_gain`
- 卸载时 `unregisterOwner("gakultm")`
- 离线测试新增 13 项（共 159）

## v0.9.4（防卡死：分批建灯 + 不用方向光当模板）

实机卡在载入预设之后：日志显示 8 盏灯在同一帧创建（模板还是 `Directional Light`），随后主线程无响应。

- **一次最多建 2 盏灯**，其余排队到后续帧，避免 URP 着色器变体集中加载造成卡顿/卡死
- **方向光不再作为模板**（不能克隆成聚光灯），模板优先选启用、亮着、且类型与请求一致的灯
- 只有类型不同才写 `Light.type`，减少 URP 重编译
- 新增慢帧日志：`slow tick poll=Xms apply=Yms`（>120ms 且 2 秒限频），下次卡住能直接看出是 GakuMotion 查询还是应用阶段
- GakuMotion 状态轮询从 250ms 放宽到 400ms

## v0.9.3（以人物身体为中心摆灯）

- 人物位置改为**演员层级里的 Renderer 世界包围盒中心**（SkinnedMeshRenderer 等），
  不再取控制器根节点（之前实测固定为 `0,3,0`，灯根本不在人物上）
- 只遍历演员自己的子节点（≤160 个），不枚举场景对象，不在每帧回调里调 IL2CPP
- 读不到 Renderer 时回退控制器根节点，并把实际使用的中心写日志

## v0.9.2（崩溃修复：主光不可关 + 人物指针校验）

- 场景灯接管跳过方向光（URP 主光），`SOS_live` 不再自动关闭场景灯
- 人物指针增加 `IsAlive` 与坐标合理性校验

## v0.9.1（压暗环境光 + Live 预设调亮）

- 新增「压暗环境光」：`RenderSettings.ambientIntensity` 压到 0.15，可恢复
- 预设支持 `gain` / `disableSceneLights` 字段；`SOS_live` 调近灯位、强度 3–8、`gain=30`

## v0.9.0（接管 Live 场景灯）

- 顶部「接管场景灯」：关闭非自建灯（跳过方向光），每 1.5 秒补关一次，复位/退出恢复
- 与 GakuMotion 掉线自动重连（v0.7.5 起）

## v0.1.0

首个可测试版本：Live 场景灯光时间轴。

- 枚举当前场景全部 `UnityEngine.Light`（含未激活），显示类型、层级路径、强度、颜色、范围、聚光角
- 灯组静态调光：颜色 / 强度 / 范围 / 聚光角即时写入场景
- 时间轴：每盏灯一条轨道，关键帧 = 开关 + 世界位置 XYZ + 世界朝向 XYZ
- 时间源：`gakumotion.web-panel/v1` 的 `state.get`（`player.state/time/duration/speed`），未连接时退化为手动预览
- 旋转插值：欧拉角 → 四元数 → 球面插值（最短路径）
- 写入时机：优先 `gakuloader.render-frame` 的 `onBeforeRender`（整帧逻辑之后、渲染之前），不可用时退回 `onTick`
- 快照/复位：首次改动前记录原值；关闭跟随恢复姿态；复位恢复全部字段并清空灯组
- 预设：保存 / 载入 / 删除，文件位于 `<DLL 目录>\GakuLTM\presets\*.json`
- 面板：原生 HTML/CSS/JS（WebView2），无前端构建步骤
- 离线测试：85 项（JSON、四元数、采样、协议、预设往返）

已知限制：

- 只控制场景中已有的 `UnityEngine.Light`，暂不动态创建灯
- 不修改自发光贴图、Lightmap、后处理体积或角色打光 Volume
- 关键帧暂只包含开关/位置/朝向；颜色与强度目前是整条轨道的静态值


## v0.9.41 UI hotfix

- Restored the missing `ui/app.js` and `GakuLTM.UI/app.js` from the intact v0.9.40 UI source.
- Kept the v0.9.41 C++ refactor unchanged.
- Added build-time and install-time checks to reject a missing or empty `app.js`.
- Checked all 24 frontend `lighting.*` request names against the v0.9.41 native source.
