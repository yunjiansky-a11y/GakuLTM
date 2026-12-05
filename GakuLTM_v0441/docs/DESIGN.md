# GakuLTM 设计说明

> 目标：在 Live 场景里对已有 `UnityEngine.Light` 做**时间轴驱动**的朝向/位置/开关控制，
> 时钟与 GakuMotion 的播放进度对齐，并提供可回退的静态调光与预设。

---

## 1. 为什么是独立插件

| 候选宿主 | 结论 | 原因 |
| --- | --- | --- |
| GakuSRM 面板 | ❌ | 面板 UI 是打包后的 Vite 产物，仓库里没有 UI 源码，无法安全加页 |
| GakuMotion 面板 | ❌ | 工程是 MSVC `.vcxproj` + NativeAOT，当前环境没有 MSVC，改完无法构建验证 |
| **独立插件 + WebView2** | ✅ | 单一 C++ 文件 + 原生 HTML/JS，MinGW/Zig 即可构建；与现有插件零耦合 |

与 GakuMotion 的联动通过它公开的服务完成，不需要改 GakuMotion 源码：

```
GakuLTM ──queryService("gakumotion.web-panel/v1")──▶ GakuMotion
        ◀── { player: { state, time, duration, speed } } ──
```

---

## 2. 模块

```
GakuLTM.dll
├─ IL2CPP 层      解析 GameAssembly 导出，绑定 Light/Transform/Behaviour
├─ 场景扫描       FindObjectsOfType(Light, includeInactive)
├─ 模型层         LightInfo / Track / Key / Snapshot（g_mutex 保护）
├─ 求值层         Euler→Quat、Slerp、按时间采样
├─ 时钟层         GakuMotion state.get 轮询 + 手动预览时间
└─ Web 面板       gakultm.web-panel/v1 + GakuLTM.UI 静态资源
```

---

## 3. 线程模型

| 线程 | 能做什么 | 不能做什么 |
| --- | --- | --- |
| Unity 主线程（`onTick` / 渲染帧回调） | 全部 IL2CPP 调用、扫描、写入 | —— |
| WebView2 面板线程（`handleMessage`） | 读写模型、置标志位、文件 IO | **禁止任何 IL2CPP 调用** |

- 共享数据全部由 `g_mutex` 保护；面板线程只做「拷出模型 / 写入模型 + 置标志」。
- 重型工作（扫描、应用、复位）都在主线程的标志位检查里完成：
  `g_scanRequested`、`g_fullReset`、`g_restorePose`。
- 面板线程的复位请求只清模型并置 `g_fullReset`，真正的 IL2CPP 还原发生在下一帧主线程。

---

## 4. 应用时序

```
每帧 Unity 主线程
  ├─ onTick
  │   ├─ 扫描（请求 / 面板打开时 2.5s 一次）
  │   ├─ ResolveTracks（按 instanceId → name/path 重新绑定）
  │   ├─ 复位 / 还原
  │   ├─ 轮询 GakuMotion（120ms 节流）
  │   └─ 若渲染帧钩子不可用：应用静态参数 + 关键帧姿态
  └─ render-frame onBeforeRender（若可用）
      └─ 应用静态参数 + 关键帧姿态（最后一次写入 → 画面用我们的值）

面板线程
  └─ handleMessage：读缓存 / 改模型 / 置标志
```

**为什么优先渲染帧回调**：Live 导演/动画可能在 `LateUpdate` 里写灯光，`onTick` 写入会被覆盖；
`gakuloader.render-frame` 的 `onBeforeRender` 位于整帧逻辑之后、渲染之前，能稳定覆盖。
若该服务不可用（`registerObserver` 失败），自动退回 `onTick`，功能仍在但可能被导演覆盖。

---

## 5. 数据模型

```cpp
struct Key   { double time; bool enabled; Vec3 position; Vec3 rotation; };  // rotation 为世界欧拉角
struct Track { int id; string name, path; Color color; float intensity, range, angle;
               vector<Key> keys; void* component; void* transform; bool resolved; };
struct Snapshot { bool enabled; Color color; float intensity, range, angle; Vec3 position; Quat rotation; };
```

插值：

- 位置：线性。
- 旋转：关键帧欧拉角 → `Quaternion`（Unity 的 Z→X→Y 顺序，`q = qy * qx * qz`）→ 球面插值 → `Transform.set_rotation`。
  这样可以避免欧拉角插值在 180° 附近的抖动。
- 开关：取左侧最近关键帧（阶跃）。

写入缓存 `g_appliedPose` / `g_appliedStatic`：值没变就不写，避免每帧几十次 `runtime_invoke`。

---

## 6. 快照与复位语义

| 动作 | 行为 |
| --- | --- |
| 首次修改某灯 | 读取实时值（不是扫描缓存）存入 `g_snapshots[id]` |
| 关闭跟随 | 还原该灯的**位置 / 朝向 / 开关**；颜色、强度、范围、聚光角保留 |
| 复位 | 还原快照的全部字段 → 清空灯组 → 关闭跟随 |
| 退出游戏 / 插件卸载 | `Shutdown` 里执行一次完整还原 |

---

## 7. IL2CPP 绑定

从 `GameAssembly.dll` 取导出：

`il2cpp_domain_get`、`il2cpp_domain_get_assemblies`、`il2cpp_assembly_get_image`、`il2cpp_image_get_name`、
`il2cpp_class_from_name`、`il2cpp_class_get_method_from_name`、`il2cpp_runtime_invoke`、
`il2cpp_class_get_type`、`il2cpp_type_get_object`、`il2cpp_object_unbox`、`il2cpp_array_length`。

类（均在 `UnityEngine.CoreModule.dll`）：

| 类 | 用途 |
| --- | --- |
| `UnityEngine.Light` | type/color/intensity/range/spotAngle |
| `UnityEngine.Behaviour` | enabled |
| `UnityEngine.Component` | get_gameObject / get_transform |
| `UnityEngine.Transform` | position / eulerAngles / rotation / parent |
| `UnityEngine.GameObject` | activeSelf |
| `UnityEngine.Object` | FindObjectsOfType(Type,bool) / get_name / GetInstanceID |

约定：

- 值类型返回值经 `il2cpp_runtime_invoke` 装箱，用 `il2cpp_object_unbox` 取数据；
  `Color/Vector3/Quaternion` 按 `float[4]/float[3]` 解释。
- 值类型参数直接传结构体地址（`void* args[]{ &value }`）。
- 名字与 instanceId 走方法指针直调（高频路径，抄自 GakuSRM 的已验证写法）：
  `String` 布局为长度 `+0x10`、UTF-16 字符 `+0x14`；数组元素 `+0x20`。

---

## 8. 面板协议

请求：`{"v":1,"id":N,"type":"request","method":"...","params":{...}}`
响应：`{"v":1,"id":N,"type":"response","ok":true,"result":{...}}`

| method | params | result |
| --- | --- | --- |
| `lighting.state` | `{}` | `follow/available/playing/state/time/duration/speed/previewTime/scanRevision/trackRevision/renderFrameActive` |
| `lighting.lights` | `{}` | `revision` + `lights[]`（id/created/name/path/type/enabled/intensity/range/angle/color/pos/rot） |
| `lighting.scan` | `{}` | `{ok}`（强制重扫，结果下次轮询可见） |
| `lighting.tracks.get` | `{}` | `follow` + `tracks[]`（含 keys） |
| `lighting.tracks.set` | `{follow, tracks[]}` | `{ok, trackRevision}` |
| `lighting.create` | `{kind, color, intensity, range, angle, atCamera, position?}` | `{ok, name}` |
| `lighting.delete` | `{id}` | `{ok}`（只允许删除自建灯） |
| `lighting.move` | `{id, pos:[x,y,z]}` | `{ok}` |
| `lighting.preview` | `{time}` | `{ok}`（暂停时立刻应用该时间） |
| `lighting.reset` | `{}` | `{ok}` |
| `lighting.presets` | `{}` | `{items:[{name,size}]}` |
| `lighting.preset.save` | `{name}` | `{ok,name}` |
| `lighting.preset.load` | `{name}` | `{ok,follow,trackRevision}` |
| `lighting.preset.delete` | `{name}` | `{ok}` |

面板资源：`<DLL 目录>\GakuLTM.UI\`，虚拟主机 `gakultm.local`，入口 `index.html`。

---

## 8.5 新建灯与移动

**新建**（主线程 `ProcessQueuesLocked`，面板只排队）：

```
il2cpp_string_new(name) → il2cpp_object_new(GameObject) → GameObject::.ctor(string)
→ GameObject::AddComponent(Type<Light>)（失败即销毁回滚）
→ Light.set_type/set_color/set_intensity/set_range/set_spotAngle/set_shadows
→ Light.set_renderingLayerMask(0xFFFFFFFF)
→ GetComponent/AddComponent(UniversalAdditionalLightData) → set_lightLayerMask(0xFFFFFFFF)
→ Transform.set_position / set_rotation（atCamera 时取 Camera.main 的位置与朝向）
→ GetInstanceID 记入 g_createdIds
```

- 自建灯挂在当前活动场景的根上，随场景切换自然销毁；最多 12 盏。
- 只设 `shadows = None`，不带 Cookie，避免额外开销。
- 若 `il2cpp_object_new` / `il2cpp_string_new` 或 `.ctor` / `AddComponent` 解析不到，`canCreate=false`，面板禁用「新建灯光」而不是报错。

**移动**：`lighting.move` 入队，主线程对已解析的灯写 `Transform.set_position`。
面板层根据「有没有关键帧」决定移动的是灯还是关键帧：

| 情况 | 行为 |
| --- | --- |
| 无关键帧 | 直接移动场景中的灯（`lighting.move`） |
| 有关键帧 + 已选中 | 修改选中关键帧的 `pos`，随 `tracks.set` 下发 |
| 有关键帧 + 未选中 | 自动取离播放头最近的关键帧并移动它 |

**删除**：只允许删 `g_createdIds` 里的灯；`Object.Destroy(GameObject)` 后清掉快照、缓存与灯组引用。
`复位` 与插件 `shutdown` 也会销毁全部自建灯。

## 9. 预设格式

```json
{
  "follow": true,
  "tracks": [
    {
      "id": 123456, "name": "Spot Light", "path": "Stage/Lights/Spot Light",
      "enabled": true, "color": [1, 0.9, 0.75],
      "intensity": 2.4, "range": 18, "angle": 42,
      "keys": [
        { "t": 0, "en": true,  "pos": [0, 8, -6], "rot": [35, 0, 0] },
        { "t": 12.5, "en": true, "pos": [3, 8, -6], "rot": [25, 40, 0] }
      ]
    }
  ]
}
```

文件位置：`<DLL 目录>\GakuLTM\presets\<名字>.json`。
载入时优先按 `instanceId` 绑定，找不到再按 `name + path`，最后按 `name` 模糊匹配；
仍找不到的灯会在面板显示「场景中未找到该灯」。

---

## 10. 风险与未决项

| 风险 | 现状 | 缓解 |
| --- | --- | --- |
| Live 导演每帧改写灯光 | 可能在 `onTick` 之后发生 | 渲染帧回调最后写入；不可用时需实测确认 |
| 场景切换后指针悬空 | 每次扫描重建列表，每帧重绑定 | 指针只在「扫描结果 + 同一帧」内使用；仍未彻底排除极端竞态 |
| 灯光被禁用/销毁 | 扫描到才写入 | 面板显示未找到，跳过写入 |
| 灯光层（URP light layers） | 只操作已有灯的变换与参数，不动 layer | 新建灯需要 `UniversalAdditionalLightData.lightLayerMask`，v1 不做 |
| 时间轴与 GakuMotion 循环/跳转 | 直接读 `player.time` | 每 120ms 对齐，跳转后一帧内生效 |
| 性能 | 每帧只写变化的值 | `g_appliedPose` 缓存；上限 64 灯 |
| 自建灯的光照层 | 已设 `lightLayerMask=0xFFFFFFFF`，但相机若启用了 Light Layers 且只接受特定层，仍可能不显示 | 需要实机确认；不行再读相机层的 mask 复制给灯 |
| 自建灯随场景销毁 | 挂在活动场景根节点 | 切歌/切场景后需重新创建；不跨场保留 |

---

## 11. 后续可做

1. 关键帧支持颜色/强度/聚光角（当前只有开关/位置/朝向）。
2. 复制/新建补光灯（需要处理 URP 灯光层与渲染层掩码）。
3. 把灯组存进 GakuMotion 曲目条目，随歌曲自动载入。
4. 曲线插值（SmoothStep / Bezier），以及「追光跟随角色」约束。
