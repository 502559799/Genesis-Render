# M1-5 色彩管理、LUT、抗锯齿、反射和景深

[Camera Lab](../assets/scenes/camera_lab.scene.json) 使用场景相机、灯光、几何体、材质和一张可编辑的 Visual graph。直接打开示例即可对照。旧场景继续使用原来的管线和 Gamma 值。要在其他场景使用这些效果，切换到 **Pipeline → Visual graph**，用 **+ Pass** 添加单项，或用 **Preset → Camera effects** 替换当前图。预设默认使用 32 步反射，LUT 留空，需按场景调整地面高度、对焦距离和调色表。

## 人工验收

在仓库根目录运行以下命令。可将 `metal` 换成本机支持的其他后端。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests -j 6
./build/bin/genesis_editor --assets assets --backend metal --workspace game --scene assets/scenes/camera_lab.scene.json
```

先看 **Game** 中的最终画面。切到 **Pipeline**，滚轮放大，点击节点标题调整参数。一次只改一个参数，切回 Game 观察并恢复原值。右键输出端口或点 **Show outputs** 放大查看单个 Pass，退出 **Pass inspector** 返回画布。3D 编辑视口使用独立相机。

| 节点 | 操作 | 应看到的变化 |
|---|---|---|
| Floor Reflection (SSR) | 关闭 Enabled，再打开。把 Floor Y 从 0 改为 −5，再恢复 | 展台下的球体和斜灯倒影消失、恢复。上半画面不变。选择 32、64、96 个最大步数，对比斜灯倒影边缘 |
| Depth of Field | 把 Focus distance 从 6.2 调到 12.5。再关闭 Enabled | 焦点从中心青色圆环移到后墙的竖灯。关闭后，近处灯球和远处竖灯同时变清晰 |
| HDR Composite & Tonemap | 调节 Exposure 或切换 ACES、Reinhard | 高光压缩变化，LUT 和 FXAA 仍沿用合成后的颜色 |
| Color LUT | 保持 sRGB，切换 `ember_lut.png`、`neutral_lut.png` 和 None | 暖色调、中性色和旁路。中性表应与旁路接近。示例用 Ember，强度 0.85 |
| Spatial AA (FXAA) | 关闭再开启 Enabled | 看中心底座的细斜刻度、斜灯和圆环高反差轮廓。边缘台阶减弱，轻微变软 |
| Viewport Output | Display transfer 从 sRGB 切换到 Gamma 并设为 1，再切回 sRGB | 线性颜色直接显示时中间调明显变暗。恢复 sRGB 后，最终画面与 FXAA 的线性附件预览亮度一致 |

四个新滤镜关闭时保留连线，编译图沿颜色输入回溯，跳过对应 Pass。强度为零、缺少所需深度、调色表无效或输入颜色空间不匹配时，已有颜色直接传给下游，节点面板显示原因。保存场景或导出包时保留 LUT 引用。应使用包含这些新节点的同版本 Player 打开新场景。

## 连接和边界

**Scene Geometry → Floor Reflection → Depth of Field → HDR Composite → Color LUT → FXAA → Viewport Output**。从同一个 Scene Geometry 的 Scene Depth 分别接入反射和景深。HUD 可以放在相机后处理之后，保持文字清晰。材质本身的表面计算仍在 [Material Graph](M14_MATERIAL_GRAPH.md) 中完成。

- **反射**使用当前帧的 HDR 和深度。限定接收面为世界坐标 Y 等于 Floor Y 的水平表面，相机需在其上方。沿反射方向按投影像素间距前进，按 Max steps 限制采样次数，命中区间再做 5 次二分。Ray length 和 Hit thickness 使用场景单位。未命中保留原有光照和 IBL。遮挡、画面外物体、薄物体和没有深度写入的透明物体会出现缺失或边缘断续。这个节点不依赖硬件光追，也没有为每种材质分配反射遮罩。需要其他视角的几何信息时可选已有 Hybrid Ray Query 路径。
- **景深**从深度重建沿相机前向的距离。Sharp width 是清晰区间的总宽度。Aperture 控制焦外半径增长，Max px at 1080p 限定上限并随内部分辨率缩放。清晰处提前返回，焦外用 16 个圆盘采样点，按模糊半径和焦平面两侧筛选。近景遮挡的背景无法从单帧恢复。
- **调色和显示**沿用线性光照、曝光与色调映射。LUT 作用于色调映射后的线性颜色。选择 sRGB 表时会在查表前后做成对转换，再在线性空间混合。最后由 Viewport Output 对线性颜色应用一次分段 sRGB 曲线或原有 Gamma。已编码的光追图像直接输出。这里的色彩管理范围为 SDR，未覆盖广色域显示、ICC、PQ 或 HLG。
- **LUT 资源**使用横排的三维 RGB 查找表，宽 N²、高 N，N 为 2 到 64。红色在每块内从左向右增加，绿色从上向下增加，蓝色切片从左向右排列。以普通 PNG 数据读取，禁用 sRGB 纹理解码和 mipmap，用两次双线性采样在蓝色切片之间插值。可用 [16 级中性表](../assets/textures/neutral_lut.png) 做模板，示例使用 [32 级调色表](../assets/textures/ember_lut.png)。导入时保持原图尺寸。
- **抗锯齿**可继续使用已有的 [TAA](P13_RENDERING.md)。FXAA 用单帧亮度反差寻找边缘，不需要抖动和历史纹理，适合显存预算有限、镜头切换频繁的情况。降低 Relative threshold 和 Min contrast 可以覆盖更多低对比度边缘。与 TAA 叠加可能使细节变软。

## 验证与成本

```sh
./build/bin/genesis_tests --all-backends --filter m15
./build/bin/genesis_tests --all-backends --filter pipeline_graph
./build/bin/genesis_tests --all-backends --filter pipeline_inspector
./build/bin/genesis_editor --assets assets --backend metal --workspace game --headless --scene assets/scenes/camera_lab.scene.json --export-package build/CameraLab.gpkg
python3.14 -B tools/genesis_pack.py validate build/CameraLab.gpkg
python3.14 -B tools/genesis_regression.py record assets/scenes/camera_lab.scene.json --assets assets --all-backends --out build/camera-source --warmup 30 --samples 120
python3.14 -B tools/genesis_regression.py record build/CameraLab.gpkg --all-backends --out build/camera-package --warmup 30 --samples 120
```

本机 Apple M4 Max 的原生 Player，Release，960 × 540，固定机位，预热 30 帧、采样 120 帧。对照组仅关闭四个新滤镜，保留 ACES 和 sRGB。反射使用示例的 64 步上限，TAA 和动态分辨率关闭。下表是整个 GPU 计时区间的中位数。不同后端计时边界各异，按行比较。复测时将四个节点的 Enabled 取消，另存一份场景，用同样的参数和新的输出目录录制。

| 原生后端 | 关闭四个滤镜 | 全开 | 增量 |
|---|---:|---:|---:|
| OpenGL | 0.796 ms | 1.184 ms | +0.387 ms |
| Vulkan / MoltenVK | 0.175 ms | 0.430 ms | +0.255 ms |
| Metal | 0.159 ms | 0.476 ms | +0.317 ms |
| WebGPU Native | 0.116 ms | 0.423 ms | +0.307 ms |

- 四后端均从 15 次绘制增加至 19 次。关闭节点纹理保留时，全分辨率临时颜色目标的峰值从 1 个增到 2 个。开启预览会增加采集成本。示例调色表在 GPU 上约占 128 KiB。
- 同一原生后端下源场景与包的 RGB 截图逐像素一致。其他三个后端对同轮 OpenGL 的 SSIM 均超过 0.9999，少量边缘像素有差异。
- Chrome 无头 WebGPU 使用重建的 Web Player 加载同一包，预热 30 帧、测量 90 帧，帧间隔中位数约 16.7 ms，受浏览器调度限制。未实测 Android 或 iOS。移动设备应先按目标分辨率测量，再决定是否开启反射和景深。
