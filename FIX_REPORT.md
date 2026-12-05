# GakuLTM v0.9.39 源码审查与修复报告

审查对象：
- `gakultm.zip`（完整工程、C++ 源码、UI、预设、诊断记录）
- `GakuLTM_v0.9.39-changes.zip`（0.9.39 变更记录、UI/安装脚本修改、更新预设）

## 已确认并修复

### 1. 重复导入/切换预设时，自建灯数量达到上限后不再创建新灯
原逻辑只在 `g_createdIds.size() < 12` 时排队新 rig，却没有在导入新 rig 前清理上一组插件自建灯。重复导入或从 12 灯的 `SOS_stage` 切换到其他预设时，可能出现轨道被替换、rig 却未创建的情况，表现为预设导入成功但灯不亮。

修复：
- 载入包含 `rig` 的预设时，先将旧自建灯排入删除队列；
- 清空旧的待创建队列，避免旧请求混入新预设；
- 队列处理顺序改为先删除、后创建；
- 新 rig 仍限制最多 12 盏，并保持每帧最多创建 2 盏。

注意：载入带 rig 的预设会替换插件创建的灯（包括此前手动新建的灯），不会删除游戏原生灯。

### 2. 轨道 `enabled` 在静态模式下没有真正写入 Unity
原 `ApplyStaticsLocked()` 只把 `track.enabled` 记入缓存 `applied.enabled`，却没有调用 `Behaviour.set_enabled`。没有关键帧或未启用跟随时，面板/预设显示启用状态，但 Unity Light 组件可能仍处于关闭状态。

修复：静态应用时检测 enabled 状态变化，并调用 `behaviourSetEnabled`。

### 3. Unity InstanceID 复用可能导致轨道绑定错误
原逻辑优先按 InstanceID 绑定，场景切换后 ID 若被 Unity 复用，旧预设轨道可能匹配到另一个灯。

修复：轨道名称非空时，ID 匹配还必须通过名称校验；未匹配轨道增加限频诊断日志。

### 4. 无模板创建路径被 Instantiate 指针检查提前阻断
原 `CreateLight()` 在进入模板查找/无模板回退前就要求 `m.instantiate` 非空，导致即使 `GameObject + AddComponent(Light)` 所需 API 可用，也无法进入后备创建分支。

修复：将 `Instantiate` 从全局前置条件中移除；仅在没有 Instantiate 时跳过模板克隆，允许进入已有的无模板创建回退。该回退仍需在实际游戏中验证稳定性。

### 5. JSON 解析树存在递归不完整类型问题
原结构使用 `std::vector<std::pair<std::string, Json>>` 存储 `Json` 自身，部分标准库实现会在递归容器析构/类型特征检查时拒绝编译。

修复：改为 `std::vector<Json>` 子节点，并把对象键名存储在子节点自身的 `key` 字段中。

### 6. 安装包未复制内置预设
原安装脚本只复制 DLL 和 UI，没有把 `presets/*.json` 安装到 DLL 实际读取的 `<plugins>\\GakuLTM\\presets` 目录。

修复：安装时复制内置 JSON 预设；只覆盖同名内置文件，不清除用户自定义预设。

### 7. 合并 0.9.39 亮度与诊断修改
- 单灯强度上限 40 → 80；
- SOS_studio / SOS_live / SOS_stage 默认 gain 分别为 12 / 10 / 10；
- 增加 preset load、轨道未解析、建灯失败和首次强度应用日志；
- 插件状态/描述版本号更新为 0.9.39。

## 静态验证结果

- C++：Clang C++20 语法检查通过（使用最小 Windows API 声明桩，仅用于语法检查，不等同 Windows DLL 编译）。
- JavaScript：`node --check ui/app.js` 通过。
- JSON：4 个预设均可解析。
- 预设回归检查：轨道/rig 数量、rig 名称唯一性、rig 与 track 名称对应关系通过。
- UI 源目录与发布目录三份文件一致。

原离线测试 `timeline_test.cpp` 在 Linux 临时兼容桩下为 143/151；失败项集中在 Windows 专用预设文件路径/文件 I/O 测试，因为临时桩不实现 Windows 宽字符文件 API。需要在 Windows + 项目指定 Zig/MinGW 环境执行 `build.ps1 -Test` 做正式确认。

## 尚未验证 / 需要实机日志

提供的 `build/GakuLTM.log` 没有 `preset loaded`、`create begin`、`apply track` 等实际预设运行记录，主要是面板协议调用记录。工程的 `docs/TEST_NOTES.md` 也明确写明游戏内加载与画面效果尚未完成验证。

因此，本包修复的是静态审查能确认的代码问题；尚不能承诺已解决所有游戏内不亮、URP 渲染差异或 Live 场景崩溃。尤其是无模板 AddComponent 回退、光柱模板、Live 场景切换仍需在目标游戏版本实测。

## 构建与安装

1. 在 Windows 上解压源码。
2. 使用项目要求的便携 Zig/MinGW，或在 PowerShell 执行：
   `powershell -NoProfile -ExecutionPolicy Bypass -File .\\build.ps1 -Test`
3. 构建成功后运行：
   `powershell -NoProfile -ExecutionPolicy Bypass -File .\\install.ps1 -PluginsDir "游戏目录\\GakuLoader\\plugins"`
4. 完全退出游戏再启动。首次测试建议在摄影棚静态场景进行，不要在 Live 演出中启用「接管场景灯」。
