# Gomoku 人机五子棋

`gomoku` 是基于当前 Engine / CommandBuffer / RHI 的 15×15 人机对战场景，不需要外部棋盘或棋子素材。

## 运行

```bash
./build/bin/genesis_demo --backend gl     --scene gomoku
./build/bin/genesis_demo --backend vulkan --scene gomoku
./build/bin/genesis_demo --backend webgpu --scene gomoku
# macOS 同一入口：--backend metal
```

无头截图：

```bash
xvfb-run -a ./build/bin/genesis_demo --backend vulkan \
  --scene gomoku --headless --frames 3 --no-ui \
  --width 960 --height 540 --screenshot gomoku.png
```

## 操作与规则

- 玩家执黑，AI 执白；鼠标左键点击棋盘交叉点落子；
- 鼠标悬停显示合法落点预览，最后一步有红色标记；
- 任意方向连续五子或以上获胜；满盘无胜者为平局；
- `U` 悔棋一轮（优先移除 AI 和对应玩家落子），`R` 重开；
- 会话统计玩家胜、AI 胜、平局；重开不清空比分；
- 棋盘右侧的 Restart 按钮支持鼠标重开。引擎 UI 也支持 Undo、Restart 和 AI move now。

## AI

`demo/gomoku.cpp` 中的 AI 是确定性的战术评分器：

1. 优先选择可立即形成五连的位置；
2. 其次封堵玩家下一手的直接获胜点；
3. 对其余邻近候选点计算横、竖、双斜线的连续棋形、开放端和中心权重；
4. 相同分数按稳定行列顺序决策，因此每次回放一致。

AI 不依赖设备、后端、线程调度或随机数。`evaluatedMoves/evaluatedNodes` 在界面展示实际评估量。

## 多后端渲染

- Areola 的木色渐变棋盘和深蓝侧栏采用 1280×720 逻辑布局，等比缩放并居中；
- 棋盘、网格、星位、圆形棋子、悬停与状态面板全部生成公共 CommandBuffer；
- 输入从窗口坐标转换为 drawable 坐标，支持 HiDPI；
- 不包含 OpenGL/Vulkan/Metal/WebGPU 原生类型；
- 与现有 Overlay、SDF 字体、离屏截图和 selftest 共用路径。

## 验证

运行 `genesis_tests --filter gomoku` 检查对应能力。五条渲染路径、动态包启动及浏览器输入的复测步骤见 [macOS 验收说明](HYBRID_ACCEPTANCE.md)。
