# P1-7 异步计算与多队列

## 在 Editor 验收

用 [P1-5 巨柱方阵](../assets/scenes/p15_gpu_driven_showcase.scene.json) 中的 1,296 个实例对照。示例显式开启 `render.async_compute`，未配置该字段的场景默认关闭。切换场景时恢复默认值，保存场景时保留当前设置。

```sh
build/bin/genesis_editor --backend metal --workspace game \
  --scene assets/scenes/p15_gpu_driven_showcase.scene.json
```

1. 保持 `GPU Driven` 开启，关闭 `Orbit Cam`。看第二行 `Async Compute` 右侧的上一帧实测结果。主相机 1 个视角加 4 个级联阴影，共 5 次计算派发。支持独立队列时应看到 `Async 5/5` 和 `GPU waits 1`。引擎将 5 次派发合批，只插入一次 GPU 等待。这个数字表示同步依赖数，不能据此判断实际阻塞时长。
2. 关闭 `Async Compute` 后应看到 `Graphics queue`、`Async 0/5` 和 `Disabled`。固定机位的可见数、柱体位置和阴影轮廓应保持一致。示例灯光会缓慢移动，逐像素对比时需要暂停模拟。
3. 重新开启，点击 `Orbit Cam` 并切换 `MaxDist`，观察视角和远处柱体的变化。反复切换队列，检查是否出现整帧闪烁、模型缺失或阴影滞后。关闭 `GPU Driven` 后应为 `Idle`。关闭 `GPU Cull` 只会关掉剔除判断，生成间接命令仍需派发。
4. 打开 **Pipeline → GPU Driven / Indirect Culling**，查看 `Cull queue`、异步派发数、提交数和原因。3D 编辑视口与主相机同时渲染时可能有两批、10 次派发。跳过主相机时只需一批。能力页的 `hybrid_queues` 表示设备可用路径，具体某帧是否使用以实际计数为准。

| 实际路径 | 解释 |
|---|---|
| `metal_event` | Metal 第二条命令队列发出事件，图形队列在读取结果前等待该事件 |
| `vk_compute_family` | Vulkan 使用独立的纯计算队列族 |
| `vk_second_queue` | Vulkan 使用另一条支持计算的通用队列。可能和图形队列同族 |
| `graphics` | 在图形队列内执行计算。主动关闭、WebGPU 仅有一条队列、驱动未暴露可用队列或提交前失败时走此路径 |
| `cpu_cull` | 例如 macOS OpenGL 4.1 缺少计算着色器，CPU 计算可见实例，仍使用间接绘制 |
| `idle` / `mixed` | 当帧没有合格批次，或部分批次在图形队列内执行 |

## 调度和资源约定

- [GPU Driven](../src/genesis/renderer/gpu_driven.cpp) 每个在途帧单独保存实例表、批次表、剔除参数、间接命令和可见索引。各视角只读共享输入，写入互不重叠的区域。参数和间接命令的视角步长考虑 Vulkan 非一致内存的刷新粒度。普通帧常量缓冲无需开启跨队列共享。
- [RHI](../src/genesis/rhi/rhi.hpp) 的 `trySubmitIndependentCompute` 在渲染线程同步录制。返回成功表示已向独立队列提交并给图形命令流附加 GPU 等待。失败时调用者在原命令流录制一次并保留原有屏障。资源至少存活到图形提交完成。正常帧的跨队列同步无需 CPU 等待或 GPU 回读。
- [HybridScheduler](../src/genesis/rhi/hybrid_scheduler.cpp) 的 `PassDesc.independent_compute` 默认关闭。调用方须完整声明资源、保证输入已就绪、输出独占且没有外部写入依赖，并为缓冲区设置 `BufferDesc.allow_async_compute`。调度器检查命令类型、显式依赖、资源类型和访问历史。存在前序读写、纹理、拷贝或光追命令时保持串行。重复执行同一调度会保留历史。GPU Driven 使用同一个 RHI 提交接口，按已知的视角切片批量录制。
- [Vulkan](../src/genesis/rhi/vulkan/vk_compute_queue.hpp) 保留原图形和呈现队列，优先选纯计算族，其次选另一条通用队列。只对声明跨队列且确实跨族的缓冲区使用并发共享。每批独立命令缓冲和二进制信号量由图形帧栅栏保护。剔除结果在间接命令读取和顶点着色阶段等待，通用调度保守地等待所有阶段。呈现、无窗口帧、同步截图均走同一提交逻辑。
- [Metal](../src/genesis/rhi/metal/metal_backend.mm) 使用第二条 `MTLCommandQueue` 及单调递增的 `MTLSharedEvent`。原有帧信号量仍负责在途帧限流。光追加速结构的异步构建和 RT provider 的专用队列标志独立于本功能。

## 观测和复测

Lua 通过 `renderer.settings.async_compute` 读写开关。只读属性包括 `renderer.cull_queue`、`cull_queue_reason`、`cull_dispatches`、`async_dispatches`、`async_submissions`。示例 [Lua 脚本](../assets/scripts/p15_gpu_driven_showcase.lua) 将这些值同步到 HUD 和试玩探针。

```sh
for b in metal vulkan opengl webgpu; do
  GENESIS_P17_CAPTURE_DIR=/tmp/p17_verify GENESIS_VALIDATION=1 \
    build/bin/genesis_tests --backend "$b" --filter p17_async_compute || exit 1
done
build/bin/genesis_editor --backend vulkan --workspace game --frames 120 \
  --scene assets/scenes/p15_gpu_driven_showcase.scene.json \
  --rhi-report /tmp/p17_rhi.json --screenshot /tmp/p17_game.png
GENESIS_P17_BENCH=1 build/bin/genesis_tests --backend metal --filter citadel_hud_queue
```

检查报告的 `device_flags.async_compute`、`features` 中的 `hybrid_queues`，以及 `frame.cull_queue` 的实际路径和计数。自动测试同时覆盖鼠标点击、双视角、跨帧复用、开关序列化、固定画面对比及 GPU 计数回读。无计算着色器的后端跳过独立计算内核回读，仍验证 CPU 回退画面。

性能测试在 960×540 的无窗口场景中暂停模拟，按关、开、开、关各预热 8 帧并测 60 帧。每轮结束等待 GPU 完成。测得的是整批帧的平均耗时。Profiler 现有图形队列时间戳可能漏掉独立队列提前执行的部分。双队列只提供并行机会，是否重叠取决于驱动、硬件和负载。小批次可能因额外提交开销而变慢。
