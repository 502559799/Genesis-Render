# P4-4 音频混音与空间音效（Audio Mixing & Spatial Audio）

P4-4 在引擎现有 Godot 风格 `AudioServer`（Bus DAG、17 种 DSP 效果、1D/2D/3D 空间化、FFT 与 `AudioReactive`）基础上，补齐了 3D 声学遮挡、空间混响区、Mix Snapshots 平滑过渡、Bus 侧链自动闪避（Auto-Ducking）、Genesis Editor 可视化 Audio Mixer 混音台与 3D 空间声学调试线，并打通 Scene 顶层 `audio.bus_layout` 持久化、Lua、CLI、MCP 与 `.gpkg` 资源闭包。

## 新增引擎能力

1. **3D 声学遮挡（`AudioStreamPlayer3DComponent` / `AudioSystem` / `AudioServer`）**：
   - 支持 Listener -> Source 实时射线遮挡检测（优先使用 `PhysicsSystem::rayCast` 处理旋转 OBB/球体/胶囊碰撞体，同时提供静态可见 `MeshComponent` 世界 AABB 射线兜底，无物理体场景亦可生效）。
   - 遮挡发生时按 `occlusion_smoothing` 时间常数平滑施加 `occlusion_damp_db` 增益衰减与对数频率低通闷音滤波（`occlusion_cutoff_hz`），开关门或移动墙体无爆音；实时输出 `current_occlusion`、`current_distance` 只读遥测。
2. **3D 空间混响区（`AudioReverbZoneComponent` / `audio_reverb_zone`）**：
   - 支持 `Sphere` 与旋转 `Box` 两种区域形态及 `blend_distance` 边界平滑渐变，带 `priority` 优先级裁决。
   - 自动计算 3D 声源与听者的区域权重，通过 `VoiceParams` 辅助发送（`aux_send_bus` / `aux_send_level`）将信号按 `send_level * reverb_send_scale` 送入目标混响 Bus（Solo 混响 Bus 时可独立试听纯湿声），并在 `override_bus_reverb` 开启时平滑调制目标 Bus 上 `Reverb` 效果器的 `room_size` / `damping` / `wet` / `spread`。
3. **Mix Snapshots 平滑过渡与侧链自动闪避（`AudioServer` & `audio/*.bus.json`）**：
   - 新增 `AudioMixSnapshot`：`saveSnapshot` / `removeSnapshot` / `applySnapshot(name, fade_seconds)` 在硬件回调与确定性锁步混音两条路径上均按块平滑插值各 Bus 的 `volume_db`、无爆音 `mute` 淡入淡出、`bypass_effects` 与 DSP 效果参数。
   - 新增 `BusDuckingConfig`（`source_bus`、`threshold_db`、`amount_db`、`attack_ms`、`release_ms`）：在 `mixBlockLocked` 中零延迟检测触发 Bus 的 RMS 电平并平滑压低目标 Bus（如 `SFX` 响起时自动压低 `Music`），实时上报 `BusMeterSnapshot::duck_gain_db`。
   - 向后兼容扩展 `.bus.json` 持久化格式（新增可选 `ducking`、`snapshots`、`active_snapshot`），并支持 Scene 顶层 `"audio": {"bus_layout": "audio/*.bus.json", "active_snapshot": "..."}` 往返读写与 `.gpkg` 闭包打包。

## Editor 可视化 Audio Mixer 与验收步骤

启动 Editor 打开内置演示场景：

```bash
./build/bin/genesis_editor --backend metal --workspace 3d --assets assets --scene assets/scenes/audio_spatial_studio.scene.json
```

或在顶部菜单选择 `Scene -> Load Template: Spatial Audio & Mixer Showcase (P4-4)`。

### 第一次使用

1. 在底部 `Audio Mixer` 点通道名 `Music`，再点 `?`。快速入门会沿实际输出路径展示这条总线的去向，并提供调节背景音乐、对白让位、山洞回声、暂停音效、保存与复用五个例子。中文字体可用时默认显示中文，可在帮助页切换英文。语言开关只影响本次会话的混音说明。
2. 在 3D 工作区打开 `Monitor`，上下拖动 Music 推子。双击回到 0 dB。点 `Audition Bus` 可以让测试音通过选中通道的效果链，操作后监听会保持开启。没有选中总线时，需先点通道名。关闭监听时预览电平仍可变化。
3. 在右侧 `Inspector` 中点 `Linked nodes` 并选 `MusicStage`，场景树会展开并定位该节点。点播放器组件的 `Mixer` 返回 Music。选择总线时会清除场景节点选择，避免删除或复制到隐藏的选择。场景节点和总线共用同一个 Inspector。
4. 切到 `Ducking`，观察 `Duck by` 和实时 `Gain reduction`。演示场景里 SFX 超过门限时，Music 最多降低 10.5 dB。看过后可在 `Effects` 中悬停效果器或参数，阅读用途和听感说明。
5. 点 `Expand` 放大底部面板，点 `Restore` 或切换到底部其他标签恢复。浮动窗口和非底部停靠布局可以手动调整。窗口小的时候，快照进入 `Snapshots` 菜单，`Linked nodes` 缩写为 `Nodes`，通道输出和音量可在 Inspector 调整。

### 建议验收项目

1. **底部混音和右侧 Inspector**
   - M 静音、S 独听、B 跳过整个通道的效果。前两条彩色电平显示左右声道，白线标记近期峰值，橙色条表示自动压低的音量。输出箭头表示下一级总线，形成循环的选项会标出 `cycle` 并禁用。
   - 选中总线后，右侧显示音量、输出和实时频谱。频谱从左到右由低音到高音，右上角圆点随节拍变化。`Effects` 可添加、开关、排序或移除 17 种 DSP 效果，应用预设前会提示替换已有的效果链。`Manage` 可改名、移动或删除非 Master 总线。改名或删除后可用 Cmd+Z 和 Cmd+Shift+Z 核对关联节点是否同步恢复。
   - 点快照名切换混音，`Fade (s)` 控制过渡时长。右键快照名可覆盖或删除。`+ Save Snap` 记录内存快照，包含总线音量、静音、旁路以及已有同位置、同类型效果的开关和参数。快照不重建输出路径、效果链结构或 Ducking 设置。
   - `Layout` 集中管理新建通道、文件读写、重置和全局音频播放速度。先用 `Layout > Save` 将混音保存到项目内的 `audio/*.bus.json`，再保存场景引用。仅保存场景不会写入混音文件。覆盖磁盘文件前需要确认，编辑器撤销不会恢复旧文件。项目间复用时可以用 `Layout > Load` 或在 FileSystem 中双击对应的布局文件。
2. **3D 视口声学叠加与 Inspector**：
   - 观察紫色 `HallReverbZone` 内框与外侧渐变框、青色 `OrbitingBeacon` 衰减环、黄色定向发射锥、金色 `MainListener` 到声源的红色声学遮挡射线（穿过 `AcousticWall`）以及后排 5 根 `AudioReactive` 频谱粒子柱。
   - 选中 `OrbitingBeacon` 或 `HallReverbZone` 查看右侧 `Inspector` 中的完整播放控制（`Play/Pause`、`Stop`、`Restart`、`Seek` 进度条、`Mixer` 快捷入口）、Output Bus 下拉、衰减模型、定向锥/多普勒、声学遮挡与混响区参数及实时遥测读数；在左侧 `FileSystem -> audio/` 选中 `.mp3/.wav` 可在 `Import` 面板查看波形包络图并直接 `Play Audio Preview` 试听。
3. **切到 `Game` 标签互动**：
   - 观察 `OrbitingBeacon` 绕轨移动并拖曳光带，点击 `Wall (W)` 降下/升起 `AcousticWall`（遮挡从 100% 降至 0%）、点击 `Snap (M)` 平滑切换混音快照、点击 `Ping (D)` 触发 `SFX` 脉冲观察 `Music` 侧链闪避 GR（`-10.5 dB`）与恢复、点击 `Gizmo (G)` 开关调试线，并执行 `Export .gpkg` 验证独立打包。

## Lua、CLI 与 MCP 接口

- Lua 混音与空间声学接口：`genesis.audio_load_bus_layout`、`audio_set_bus_db`、`audio_get_bus_db`、`audio_set_bus_mute`、`audio_set_bus_solo`、`audio_set_bus_bypass`、`audio_set_bus_ducking`、`audio_add_effect`、`audio_set_effect_param`、`audio_save_snapshot`、`audio_apply_snapshot`、`audio_active_snapshot`、`audio_bus_meter`、`audio_play_3d`、`audio_player_info`。
- 反射组件与对象级 MCP：`AudioReverbZone` 与扩展后的 `AudioStreamPlayer3D` / `AudioServer` 已接入反射及 `genesis_editor_inspect` / `genesis_editor_apply`（`audio_player_3d.*`、`audio_reverb_zone.*`）。
- CLI 与 Schema：`genesis_cli.py validate` 校验场景顶层 `audio.bus_layout` 与 `audio/*.bus.json`；`genesis_get_scene_schema` 提供 `audio_reverb_zone`、`audio_player_3d` 全字段及 `audio_bus_asset` / `audio_lua` 契约（compact 保持 `6116 / 6144` 字节）。

## 自动化回归与跨后端核验

```bash
./build/bin/genesis_tests --filter Audio
./build/bin/genesis_tests --all-backends --filter audio3d
./build/bin/genesis_editor_tests
./build/bin/genesis_studio_tests
./build/bin/genesis_agent_tests
python3 -m unittest discover -s tools -p 'test_studio*.py'
python3 tools/test_stage3_mcp_and_templates.py
```

- `genesis_tests --filter Audio`：32/32 项测试（含声学遮挡、混响区、快照平滑过渡、侧链自动闪避），569 项检查全通过，0 失败，0 日志错误。
- `genesis_tests --all-backends --filter audio3d`：四后端加载 `audio_spatial_studio.scene.json` 全通过（4/4 后端，68 项检查，`cross backend: MATCH`）。
- `genesis_editor_tests`：839 项检查全通过（覆盖 37 个组件描述符、`audio_player_3d`/`audio_reverb_zone` MCP 编辑与撤销重做、`.bus.json` 与 `audio_spatial_studio.scene.json` 导出 `.gpkg` 闭包往返）。
- `genesis_studio_tests`（191 项）、`genesis_agent_tests`、246 项 Python Studio 测试（含 `test_studio_audio.py`）和 Stage 3 MCP 测试全部通过。
- 960x540 `audio_spatial_studio.scene.json` 四后端交互回放（快照 `Default -> ConcertHall`、SFX Ping 触发 Music `-10.5 dB` 闪避、降墙解除遮挡 `0.99 -> 0.00`）：四后端状态完全一致；Vulkan vs Metal 像素差 `0.000/255`（`max = 0`），Vulkan/Metal vs WebGPU `0.001/255`（`max = 1`），OpenGL vs 其余三后端 `0.004/255`。
