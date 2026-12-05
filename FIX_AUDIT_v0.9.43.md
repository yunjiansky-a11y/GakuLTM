# v0.9.43 修复与自审计报告

## 修复内容

1. **扫描替换时的 GCHandle 所有权**
   - 旧行为：扫描发现同一自建灯后，新记录替换旧记录，但旧记录的 component/transform GCHandle 被释放。
   - 新行为：只有 `InstanceID` 与 native wrapper 指针都相同才转移句柄；若扫描没有找到同一对象，则保留旧记录；对象不再有效时才释放句柄。
   - 转移后将旧记录句柄清零，避免析构/后续清理重复释放。

2. **托管方法调用 ABI**
   - `InvokeOk` 不再对 Light、Behaviour、Transform setter 直接转函数指针调用。
   - 所有这些方法经现有 `InvokeEx` / `il2cpp_runtime_invoke` 路径执行。
   - 环境光 getter 单独解包返回的 boxed float。
   - 注意：其他独立的 `CallDirect` / `Read*Direct` 路径仍存在，本次没有全工程替换；需要结合目标游戏 IL2CPP 版本继续审计。

3. **人物打光 Profile 组件读取**
   - 同时检查 `profile` 与 `sharedProfile`，避免前者非空但不含组件时漏掉后者。
   - 支持 `get_components()` getter 和 `components` 实例字段回退。
   - Count 失败、列表类型缺少 Count/Item、getter 失败均输出独立日志。
   - 找到目标组件但字段解析失败时继续检查其他 Profile，而不是立即结束扫描。

## 编译错误回修（hotfix 1）

收到用户报告后，针对 v0.9.43 首包的 6 个编译错误进行回修：

1. `listRead` 在使用前没有声明：现在在 `InvokeEx(get_components)` 后显式定义为 `listResult.ok && listResult.value != nullptr`，并将失败原因写入日志。
2. 5 处 `CallInstance` 残留：没有恢复旧的直接函数指针模板，而是逐处改为 `InvokeEx` / `il2cpp_runtime_invoke`，涵盖 GameObject 构造、两个 AddComponent、Layer getter 和 setter。Layer getter 的 boxed int 经 `il2cpp_object_unbox` 读取。
3. `ToolState` 返回的版本字符串由 `0.9.42` 更正为 `0.9.43`。

## 自审计结果

- `node --check SOURCE/ui/app.js`：通过。
- `tests/audit_v0943.py`：通过；额外检查 5 处原 `CallInstance` 调用均已改走 `InvokeEx`，且 `listRead` 已声明。
- `tests/preset_regression.py`：通过，全部既有预设回归检查通过。
- UI 文件：`SOURCE/ui/app.js` 与 `SOURCE/GakuLTM.UI/app.js` 保持一致。
- 预设 JSON：由既有回归脚本逐个解析并检查轨道/rig 数量与名称唯一性，通过。
- C++ Windows 编译：**未执行成功**。当前审计环境没有 Windows SDK/MinGW `windows.h`；Clang 语法检查在包含 `windows.h` 处停止。因此不能声称 C++ 编译通过。
- 游戏内验证：未执行。GCHandle 修复、Profile 字段布局及 runtime_invoke 参数封送仍须目标游戏实测。

## 重要边界

- 本版尚未把场景遍历扩展为所有已加载 Scene；仍沿用原有 `CollectSceneGameObjects(4000)` 范围。
- `ScanLights()` 中尚存 `Read*Direct` / `TransformOfDirect` 等直接调用路径；本版只统一了 `InvokeOk` 的托管 setter/getter 分派，不能据此断言整个插件不存在 ABI 风险。
- 当前 `components` 字段回退按托管对象引用字段读取，若游戏版本把它实现为不同布局，日志会帮助确认，但仍需现场验证。

## 构建建议

在原 Windows + Zig 工具链环境运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test
```

构建成功后先在非 Live 场景验证扫描与连续预设切换，再进行 Live 场景测试。保留本版 DLL 与日志，出现崩溃时同时收集 dump。
