# GakuLTM v0.9.41 — 重构与审计报告

## 本次基线

输入工程：`GakuLTM_v0.9.40_source.zip`。
本次修改基于包内 `SOURCE/`，未将原包中的 DLL 伪装成新编译产物。当前环境没有项目指定的 Zig/MinGW Windows 工具链，也没有目标游戏运行环境，因此本次交付是**修改后的源码工程**，不是可确认可用的新版 DLL。

另：压缩包中的 `CRASH_DUMPS.md` 记录了两份 dump，但 ZIP 实际文件清单没有包含 `.dmp` 文件；因此本次无法直接解析 `GameAssembly+0x94099b` 的异常线程栈。

## 已修复 / 重构

### 1. 预设灯组切换的复用路径
- 同名自建灯优先复用。
- 若新预设灯名不同，复用上一组已成功禁用的自建灯，避免历史自建灯占满 12 灯上限。
- 复用路径不会重复创建 GCHandle。
- 复用后同步更新 `g_lights` 缓存中的名称、路径、参数和状态。
- 12 灯上限检查允许已经存在可复用对象的请求通过。
- 每次预设替换先清空旧的 disable 队列，避免过期请求误关新灯。
- beam 模板检查不会阻止已经找到可复用对象的路径。

### 2. Unity 对象销毁与 GCHandle 生命周期
- `DestroyCreatedLightLocked` 不再在调用 `Object.Destroy` 后立即释放组件/Transform 的 GCHandle。
- 句柄进入待回收队列；后续主线程 Tick 等待至少两个 Tick，并检查 Unity fake-null，再释放。
- 如果 Unity 对象仍报告存活，则继续保留根句柄，避免销毁过程中的托管包装器被 GC 回收。

限制：Shutdown 后没有后续 Tick 可执行回收；少量待回收句柄可能保留到游戏进程结束。这是为避免在 `Destroy` 延迟完成前释放句柄而作的保守选择，仍需在目标宿主确认卸载语义。

### 3. Track 重新绑定
- 原逻辑只比较 InstanceID；InstanceID 相同但托管 wrapper 已更换时，会继续使用旧指针。
- 现在同时比较 `component` 和 `transform` 指针。
- 只要 wrapper 指针变化，就释放旧 Track 根句柄并重新绑定新对象。

### 4. 修复两处 `std::mutex` 自锁
- `RestoreAllLocked()` 原先在调用方已经持有 `g_mutex` 时再次 lock 同一把非递归 mutex；Reset / Shutdown 可因此自锁。
- 扫描分支处理 `g_deferredCreates` 和应用场景灯接管时，也重复 lock 已持有的 `g_mutex`。
- 三处均改为遵循 `*Locked` 约定：调用方持锁，函数内部不重复获取同一把锁。
- 删除 `RestoreAllLocked()` 中重复执行的场景灯恢复 / 环境光恢复逻辑。

### 5. 禁用状态诊断
- disable 队列现在记录 Setter 调用结果和读取到的 enabled 状态。
- 只有成功禁用或读回确认禁用的灯，才会被后续“复用禁用灯”路径选中。

## 本次验证

- `node --check ui/app.js`：通过。
- 4 个内置 JSON 预设解析及 rig/track 对应关系：通过。
- `tests/preset_regression.py`：更新后通过，包含复用上限、GCHandle、Track wrapper、mutex 自锁的源码回归断言。
- C++20 `clang++ -fsyntax-only`：通过，使用最小 Windows API 声明桩；这只验证 C++ 语法，不等同 Windows ABI / DLL 构建。
- 未执行：项目指定 Zig/MinGW 的 `build.ps1 -Test`、Windows DLL 链接、游戏内实测、dump 栈分析。

## 建议测试顺序

1. 先备份现有插件和配置。
2. 在静态摄影棚测试 `SOS_studio` 连续导入 3 次。
3. 导入 12 灯 `SOS_stage`，再切换到 `SOS_studio`，再切回 `SOS_stage`。
4. 重复 Reset 两次，确认不挂起、不崩溃。
5. 退出摄影棚并重新进入，检查 Track 是否重新绑定。
6. 最后再测试 Live；暂时不要启用“接管场景灯”，尤其不要在演出结束/场景切换期间接管 256 盏灯。

## 仍需关注

- `GameAssembly+0x94099b` 属于游戏自身 GameAssembly；仅凭插件源码无法将偏移映射到函数。
- 当前 ZIP 没有包含 `crash_dumps/*.dmp` 实体文件。需要用户重新提供 dump 才能进一步分析调用栈。
- `written=12.00` 仍不等同于 Unity 渲染生效；应继续记录 setter 调用结果、实际 getter 回读、enabled、activeSelf、Light type/range、URP light-layer mask。
- 角色 toon/additive lighting 与普通 Unity Light 是不同路径，需要单独测试。
