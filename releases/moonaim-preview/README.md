# GakuLTM · 月之龟角色追光测试版（MoonAim）

[下载 Windows 测试包](https://github.com/yunjiansky-a11y/GakuLTM/raw/main/releases/moonaim-preview/GakuLTM-MoonAim.zip)

这版把月之龟舞台的灯分成两组。主光用冷暖两种白光跟随角色，其他摇头灯和 PAR 灯随 GakuMotion 时间轴变色、扫动。角色移动时，主光根据角色位置重新计算方向。扫光以角色为中心向左右各展开约 45°，不同灯位错开转动。

## 怎么试

1. 完全退出游戏，备份原有的 `GakuLTM.dll` 和 `GakuLTM.UI` 文件夹。请先安装支持舞台灯具接管的 GakuStage 和 GakuMotion。
2. 将压缩包里的 DLL 和整个 UI 文件夹复制到 `GakuLoader/plugins/`。两份 JSON 留在方便选择的位置。
3. 启动游戏，用 GakuStage 挂载月之龟 `env_3d_live_hmsz001-00-noon`。等舞台加载完成，再打开 GakuLTM，接管原生灯并导入对应预设。
4. 启用时间轴跟随，从 GakuMotion 播放。切换舞台前先停止播放、释放灯具。要回退时，退出游戏并恢复备份。

| 预设 | 时长 | 适用场景 |
| --- | --- | --- |
| [MoonAim_SOS.json](presets/MoonAim_SOS.json) | 131.8 秒 | SOS 单人演出 |
| [MoonAim_266s.json](presets/MoonAim_266s.json) | 266.3 秒 | 长时间扫光演示，按时长编排 |

## 测试范围

两份预设各有 34 条原生灯轨道。灯架上的体积光按组联动，舞台地面发光材质和灯珠贴图不在控制范围内。若游戏没有提供有效的角色位置，光束会按预设转动。多人场景和其他舞台尚未验证。

已检查 DLL 编译、导出符号、灯位匹配和压缩包完整性。运行时优先按灯具 ID 查找组件，接口不可用时会重新扫描。追光精度、帧率和闪烁改善仍需实机验证。反馈时请附舞台编号、播放时间、使用的预设，以及日志中含 `[LTM] aim valid=` 的行。

## SHA-256

- 测试包 `8e78281d977b247a3f09fc54a5933303e8b45bf2f1209e3c86952ee76d1608ee`
- DLL `6cfe17a32038c61728d92a487bfd05c37071f8d121ab3aadc61a7e7fa051f04e`
