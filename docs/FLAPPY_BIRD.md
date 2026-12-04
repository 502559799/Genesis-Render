# Flappy Bird 多后端小游戏

`flappy_bird` 是基于现有 Engine / CommandBuffer / RHI 的完整小游戏场景，不需要下载贴图、模型或音频。

## 运行

```bash
./build/bin/genesis_demo --backend gl     --scene flappy_bird
./build/bin/genesis_demo --backend vulkan --scene flappy_bird
./build/bin/genesis_demo --backend webgpu --scene flappy_bird
# macOS 使用同一入口：--backend metal
```

无头截图：

```bash
xvfb-run -a ./build/bin/genesis_demo --backend vulkan \
  --scene flappy_bird --headless --frames 3 --no-ui \
  --width 960 --height 540 --screenshot flappy.png
```

## 操作

- `Space` / `W` / `↑` / 鼠标左键：拍翼；Ready 时开始，GameOver 时重试；
- `R`：重开并保留进程内最佳成绩；
- `P`：Playing 状态暂停/继续；
- UI 面板也提供 Flap、Pause/Resume、Restart 按钮。

## 玩法与确定性

- 固定 120 Hz 模拟；重力、拍翼速度、下落限速、地面/天花板和管道碰撞；
- 每通过一个管道计一分；保存本次运行最佳成绩；
- 四根循环管道、固定种子的 xorshift32 缺口序列；
- 固定步长保证不同显示帧率下得到同一模拟结果；
- `Ready → Playing → GameOver → Retry` 完整状态闭环。

`FlappyBirdGame::Config` 可调整重力、速度、间距、缺口和固定步长，便于创建不同难度及确定性测试课程。

## 多后端渲染

`demo/flappy_bird.cpp` 只生成平台无关的 `Render::CommandBuffer`：

- 模拟空间为 960×540，按比例映射到 Areola 的 1280×720 画布，窗口等比缩放并居中；
- 分层蓝天、日轮、云和城市视差、绿色管道、草地、圆形小鸟和描边文字；
- 不使用 OpenGL/Vulkan/Metal/WebGPU 原生类型；
- 由既有 Overlay 批次和 SDF 字体通过当前 RHI 后端绘制；
- 与窗口 resize、离屏截图、UI、Forward/FrameGraph 共存。

## 验证

运行 `genesis_tests --filter flappy` 检查对应能力。五条渲染路径、动态包启动及浏览器输入的复测步骤见 [macOS 验收说明](HYBRID_ACCEPTANCE.md)。
