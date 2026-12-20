# Genesis Vision Subsystem & Interactive Particle FX (`v8`)

本文档说明 `src/genesis/vision` 算法子系统、macOS 摄像头采集层、双交互粒子动效以及 `demo/vision_fx_studio.*`（`--scene vision`）的完整架构设计与验证方法。

## 游戏运行时

Editor 和 Player 使用 `VisionSystem`，不依赖 Demo 的工作台。场景只声明输入需求，**加载 JSON、脚本和包不等于授权**。Editor 的 `Enable camera` 和独立 Player 的确认框授予本场景访问权限，macOS 还会独立检查系统权限。暂停、停止、移除或更换采集节点、切换设备和退出预览时撤销访问。无摄像头时不会悄悄切到 Demo 的合成演员。`GENESIS_DISABLE_CAMERA=1` 可禁用物理设备。

例如一个节点的 `components` 可以写成：

```json
{
  "camera_capture": {"device":0, "width":1280, "height":720, "fps":30, "inference_fps":20, "mirror":true, "background":true},
  "face_tracker": {"source":"", "pucker_threshold":0.45},
  "hand_tracker": {"source":"", "hand_index":0}
}
```

- `CameraCapture`：同一世界只允许一个启用且在树中可见的源。`source` 留空时使用它，也可以指定采集实体名称。`width/height/fps` 是请求值，实际尺寸看 `frame_width/frame_height`。`background` 控制是否在不透明 3D 几何体之前绘制动态纹理；关闭后仍可追踪。`live` 只表示真实相机已出帧，未必检测到有效人脸。
- `FaceTracker`：`tracked`、`confidence`、`mouth_position`、`face_direction`、`pucker`、`puckering`、`jaw_open`、`blink` 等。`face:blendshape("mouthPucker")` 读取模型系数，不能用张嘴代替撅嘴。朝向是基于人脸关键点估计的法向，不是精确的气流方向。
- `HandTracker`：`hand_index` 选择检测结果 0 或 1，并非持久人物 ID。读取 `index_tip`、`velocity`、`handedness`、`gesture`、`pinch`、`openness`。两类追踪器都可用 `:landmark(index)` 按零起始索引取单点，不可用时返回 `nil`。
- 坐标按镜像及居中裁切后的视口归一化，左上角是原点，向右、向下为正，裁切外可超过 `[0,1]`。脚本不要重复镜像。只在 `tracked` 为真时使用数据。采集、推理和渲染分开运行，只保留最新样本。系统顺序为 Vision 40、Lua 50，超过 250 ms 未收到推理结果则清除追踪状态。
- 游戏打包不包含相机授权、采集画面或运行时识别值。Mac 桌面宿主使用引擎 `assets/vision` 下的 MediaPipe 模型，独立包也需要配套宿主和模型目录；不同渲染后端共用这条输入路径，不意味着每个平台都实现了硬件采集。

自动化使用独立 Player 的 `--playtest-ipc`，以 `headless:true` 打开含采集源的场景。`act` 的 `{"type":"vision_face","tracked":true,"x":0.62,"y":0.32,"pucker":0.9,"frames":40}` 输入未镜像的传感器归一化坐标；`{"type":"vision_face","tracked":false,"frames":2}` 模拟丢失。`inspect.vision.status` 为 `replay` 且 `live=false`。这不是原始图像推理测试，不会打开设备。真实验收请参阅 [Game Studio](GAME_STUDIO.md#摄像头与视觉交互)。

---

## 1. 设计目标与架构总览

围绕“3D 渲染引擎集成 MediaPipe 算法能力并制作多后端交互粒子特效”的核心目标，引擎新增独立子系统 `Genesis::Vision`，遵循**零外部 Python/动态库运行时依赖、算法与渲染后端彻底解耦、macOS 真机相机即开即用且无相机环境确定性回退**三大原则：

```text
Input Sources (Genesis::Vision::CameraCapture)
  ├── macOS AVFoundation Live Webcam (BGRA->RGBA, monotonic serial, reopen-safe delegate)
  ├── Built-in Real Photo Suite (assets/vision/testdata/*.jpg, *.png)
  └── Deterministic Synthetic Studio Actor (1280x720 60fps fallback for CI / headless)
          │
          ▼  ImageView (zero-copy RGBA8)
Dual-Core Vision Engine (Genesis::Vision::VisionEngine)
  ├── [Core A: Default Cross-Platform] In-Process MediaPipe Tasks 7-Model TFLite Graph
  │     ├── Face Pipeline:
  │     │     face_detector.tflite (BlazeFace 128x128, 896 anchors + weighted NMS)
  │     │       -> pixel-space square_long ROI align (256x256, 16:9 distortion-free)
  │     │       -> face_landmarks_detector.tflite (478 3D landmarks + iris + presence)
  │     │       -> face_blendshapes.tflite (146-point subset -> 52 ARKit blendshapes)
  │     └── Hand & Gesture Pipeline:
  │           hand_detector.tflite (BlazePalm 192x192, 2016 anchors + palm rotation)
  │             -> pixel-space square_long ROI align (224x224)
  │             -> hand_landmarks_detector.tflite (21 2D + 21 metric 3D world + handedness)
  │             -> gesture_embedder.tflite -> canned_gesture_classifier.tflite (8 classes)
  ├── [Core B: Optional macOS Native] Apple Vision.framework (VNDetectFaceLandmarks / HandPose)
  │     └── Automatic in-process TFLite fallback when sandboxed XPC/ANE daemons are restricted
  └── Isotropic Pixel-Space Geometry & ExpressionStateMachine
        ├── Aspect-ratio invariant (4:3 == 1:1 == 16:9) openness / pinch / EAR / MAR
        ├── Explicit observation guards (left_eye_observed / right_eye_observed / mouth_observed)
        └── Dual-threshold mouth hysteresis + independent L/R blink edge triggers & cooldowns
          │
          ▼  VisionResult (478 face mesh, 52 blendshapes, 21 hand joints, gesture, events)
Interactive Particle & Sprite Effects (Genesis::Vision::VisionParticleEffects)
  ├── Effect 1 (Hand Gesture): Spring-vortex nebula (Closed_Fist gather <-> Open_Palm spread)
  └── Effect 2 (Face Expression): Upward thermal mouth flame + rotated SDF musical notes (♪♫♬✦)
          │
          ▼  Render::CommandBuffer (DrawImage / DrawSprite / Blend2D::Additive & Premultiplied)
RHI Multi-Backend Execution (OpenGL 4.1 | Vulkan 1.2 | Metal | WebGPU — 0.0000/255 stage diff)
```

---

## 2. 参考 MediaPipe (`master`) 的进程内 7 模型推理管线

算法模块严格对齐 `google-ai-edge/mediapipe` (`master` 分支 `mediapipe/tasks/cc/vision/`) 的最新计算图拓扑与算子契约，所有模型资产置于 `assets/vision/`：

| 子任务 | 模型文件 | 输入规格 | 输出与后处理 |
|---|---|---|---|
| 人脸检测 | `face_detector.tflite` | `1×128×128×3` (`[-1, 1]`) | 896 SSD anchors、双层 `8×8`/`16×16` feature map、加权 NMS、双眼连线旋转角估计 |
| 人脸 478 关键点 | `face_landmarks_detector.tflite` | `1×256×256×3` (`[0, 1]`) | 468 FaceMesh + 10 虹膜共 **478 个 3D 关键点**，逆仿射还原至原图归一化坐标 |
| 神经表情系数 | `face_blendshapes.tflite` | `1×146×2` (像素尺度局部坐标) | MediaPipe Tasks **52 路 ARKit 标准 Blendshapes**（`jawOpen`、`eyeBlinkLeft/Right`、`mouthSmile` 等） |
| 手掌检测 | `hand_detector.tflite` | `1×192×192×3` (`[0, 1]`) | 2016 BlazePalm anchors、腕部至中指掌指关节（MCP）朝向对齐旋转框 |
| 手部 21 关键点 | `hand_landmarks_detector.tflite` | `1×224×224×3` (`[0, 1]`) | **21 个 2D 关键点** + **21 个米制 3D World 关键点** + 左右手 `handedness` + `presence` |
| 手势特征嵌入 | `gesture_embedder.tflite` | 手部归一化几何特征张量 | 128 维姿态/手势语义嵌入向量 |
| 预设手势分类 | `canned_gesture_classifier.tflite` | `1×128` 嵌入向量 | 8 类手势概率：`None`、`Closed_Fist`、`Open_Palm`、`Pointing_Up`、`Thumb_Down`、`Thumb_Up`、`Victory`、`ILoveYou` |

### 2.1 自研轻量级 TFLite 解释器与硬件加速 (`src/genesis/vision/ml/`)
- 使用 header-only FlatBuffers 解析 `.tflite` 模型图结构，内置 Float16 (`IEEE 754 binary16`) / Float32 / Int32 权重自动解码与内存池复用；
- 覆盖上述 7 个模型所需的全部算子：`CONV_2D`、`DEPTHWISE_CONV_2D`、`FULLY_CONNECTED`、`ADD`、`MUL`、`SUB`、`DIV`、`MAX_POOL_2D`、`AVERAGE_POOL_2D`、`RESIZE_BILINEAR`、`PAD`、`PADV2`、`RESHAPE`、`TRANSPOSE`、`CONCATENATION`、`SPLIT`、`SPLIT_V`、`SLICE`、`STRIDED_SLICE`、`PACK`、`UNPACK`、`GATHER`、`LOGISTIC`、`RELU`、`RELU6`、`PRELU`、`TANH`、`HARD_SWISH`、`SOFTMAX`、`MEAN`、`SUM`、`RSQRT` 等；
- 在 macOS 上利用 `Accelerate.framework` (`cblas_sgemm`) 加速 Im2Col 卷积与全连接矩阵乘；单测 `vision.tflite_operators_match_reference_runtime` 验证全部模型输出与参考运行时逐元素最大误差 `< 2e-3`。

### 2.2 宽屏 16:9 零失真 ROI 变换与各向同性几何不变量
- **像素空间 `square_long` 变换**（`src/genesis/vision/vision_image.cpp`）：在 MediaPipe `ImageToTensorCalculator` 将矩形 ROI 扩展为正方形裁剪框时，严格在**像素空间**计算长边 `long_side_px = max(width * img_w, height * img_h)` 再换算回归一化宽高 `(long_side_px / img_w, long_side_px / img_h)`，彻底消除 `1280×720` (16:9) 宽屏摄像头画面下纵横比拉伸导致的 landmark 漂移与跟丢闪烁（实测 1280×720 连续 24 帧人脸跟踪 **24/24 帧稳定锁定**）。
- **各向同性几何与防误触状态机**（`src/genesis/vision/vision_engine.cpp`）：
  - `evaluateHandGeometryIsotropic` 与 `evaluateFaceGeometryIsotropic` 将归一化关键点还原至各向同性像素坐标 `(x * W, y * H)` 后再计算指尖展开度与眼部纵横比，确保同一姿态在 `4:3`、`1:1`、`16:9` 画幅下输出完全一致；
  - `ExpressionStateMachine` 引入 `left_eye_observed` / `right_eye_observed` / `mouth_observed` 显式观测门控：单侧眼部关键点缺失或被遮挡时绝不伪造闭眼脉冲；嘴巴采用双阈值迟滞（默认 `enter=0.28, exit=0.17`），眨眼采用左/右眼独立上升沿检测与冷却帧保护，持续闭眼不刷屏。

---

## 3. macOS 摄像头输入层与权限配置

- **采集实现** (`src/genesis/vision/camera_capture_macos.mm`)：基于 `AVCaptureSession` + `AVCaptureVideoDataOutput`，丢弃迟到帧（`alwaysDiscardsLateVideoFrames = YES`），在专用串行队列将 `kCVPixelFormatType_32BGRA` 转换为连续 `RGBA8` 缓冲；
- **安全重入与单调序号**：每次 `openCamera()` 创建独立 Objective-C delegate 实例，避免异步 `stopRunning` 污染新会话；帧序号 `serial` 全局单调递增（`>= 1`），跨 `close()/open*()` 切换永不归零或撞号；
- **权限描述与签名打包**：`cmake/macos/Info.plist.in` 声明 `NSCameraUsageDescription`，CMake 构建时同时通过 `-Wl,-sectcreate,__TEXT,__info_plist,...` 注入命令行 `build/bin/genesis_demo` 二进制段，并生成 ad-hoc 签名的 `build/bin/Genesis Render.app`；
- **无阻塞优雅回退**：无物理摄像头、权限受限或 `--headless` 自动化测试时自动回退至 `1280×720` 实时合成演员 `Live Synthetic Studio Actor`，并支持一键切换 8 张内置真实测试照片或自定义图片路径。

---

## 4. 两大交互粒子特效与四后端渲染

所有视觉特效通过引擎后端无关的 `Render::CommandBuffer`（新增 `Blend2D::{Alpha, Additive, Premultiplied}` 与支持绕中心旋转的子图集 `drawSprite`）录制，无需修改预编译四后端着色器：

1. **手势粒子动效（握拳聚拢 ↔ 摊掌扩散）**：
   - 预分配 960+ 颗星云发光粒子（可由面板 `Particle Density` 动态缩放）；
   - **手掌握拳 (`Closed_Fist`)**：向心弹簧刚度陡增并叠加切向漩涡角速度，粒子群坍缩为紧贴掌心的白炽金色能量核（实测平均归一化半径 `r ≈ 0.025–0.035`），切换瞬间释放向内坍缩波纹；
   - **手掌摊开 (`Open_Palm`)**：释放径向扩散冲量与外扩冲击波环，粒子群舒展为青紫渐变星云场（实测平均归一化半径 `r ≈ 0.25–0.31`，大于握拳态 **8 倍以上**）。
2. **人脸表情粒子动效（张嘴喷火 + 眨眼飘音符）**：
   - **张嘴喷火**：当 `mouth_open` 激活时，自双唇中心按 `jawOpen` 开合度连续喷射具有热浮力升腾（屏幕空间 `vy < 0` 严格向上）与旋度湍流摆动的火焰羽流及飞溅火星，遵循白炽黄 → 烈焰橙 → 暗红余烬黑体色温衰减；
   - **眨眼飘音符**：程序化烘焙 `256×256` 高清抗锯齿 SDF 2×2 音符图集（`♪`、`♫`、`♬`、`✦`），左眼眨眼触发青薄荷色旋律音符、右眼眨眼触发玫粉鎏金色和声音符，伴随微风正弦摇摆与自旋向上飘散。

---

## 5. 运行方式、CLI 参数与验证结果

### 5.1 交互式运行（macOS 摄像头 + ImGui 控制面板）
```bash
# 直接通过命令行启动 Vision FX Studio（默认 Auto 自动打开 Mac 摄像头，支持数字键 1/2/3 切换特效模式）
./build/bin/genesis_demo --backend metal --scene vision

# 或通过 macOS App Bundle 启动
open "./build/bin/Genesis Render.app" --args --scene vision
```

### 5.2 常用命令行参数
```bash
--scene vision                          # 进入 Vision FX Studio 场景（亦可在顶部 Scene 菜单切换）
--vision-effect gesture|face|both       # 选择特效：手势星云 | 表情火焰音符 | 双效同台
--vision-source auto|camera|photo|synthetic  # 选择输入源
--vision-photo  fist|palm|four|victory|pointing|thumb_up|portrait|lenna|<FILE>
--vision-pose   auto|fist|palm|fire|blink    # 合成演员预设动作
--vision-backend mediapipe|apple        # 切换进程内 7 模型 MediaPipe TFLite 或 Apple Vision 原生后端
```

### 5.3 自动化测试与四后端一致性数据
- **单元测试**：`./build/bin/genesis_tests --cross-backend` -> **322 项测试运行，0 失败，6,597 项断言全部通过**（其中 `[vision]` 套件含 7 项专项测试、148 项断言，覆盖 TFLite 算子精度、16:9 连续 24 帧跟踪、各向同性几何不变性、单眼缺测防护、真实照片 5 类手势+人像推理、粒子半径与火焰方向断言、相机帧序号单调性）；
- **全场景往返自检**：OpenGL / Vulkan / Metal / WebGPU 四后端执行 `--headless --selftest`（遍历全部 20 个场景并切回 `Showcase` 检查状态隔离）全部 **`0 error(s)`**；
- **四后端像素一致性**：`docs/images/vision_studio_combo_{gl,vk,mtl,wgpu}.png` 舞台视口两两逐像素平均差异 **`mean diff = 0.0000 / 255`**（Vulkan / Metal / WebGPU 三端 `max diff = 0.0`）。
