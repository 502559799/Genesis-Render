# P1-8 可变速率着色与动态分辨率

## 在 Editor 验收

打开 [Focus Lab](../assets/scenes/p18_resolution.scene.json)，在 **Game** 工作区保持播放。固定相机对准头盔，两侧金球和地板棋盘格用来检查边缘细节、几何位置和清晰度。左上角面板显示上一帧实际结果。

```sh
build/bin/genesis_editor --backend metal --workspace game \
  --scene assets/scenes/p18_resolution.scene.json
```

| 操作 | 预期结果 |
|---|---|
| 先点 **Reset** | 关闭 VRS 和自动调节，场景恢复 100%。记录头盔轮廓、两侧金球和棋盘格的位置。 |
| 点 **VRS** | Metal 显示实际物理光栅尺寸，中心保持精细，外侧球体和棋盘线可能变软。物体位置、比例、HUD 尺寸应保持稳定。无原生支持时显示 N/A 和原因。 |
| 再点 **VRS** 关闭，点 **50%** | 场景宽高分别减半，像素数约为四分之一。头盔也会变软。HUD 文字和鼠标命中位置应保持不变。 |
| 点 **100%** | 恢复原始清晰度。两个固定比例按钮都会退出自动调节，保留 VRS 开关。 |
| 点 **Auto 0.25 ms**，等待数秒 | 使用刻意收紧的演示预算。GPU 持续超预算时，场景分辨率逐级降至最低 50%。该预算仅用于观察降档。 |
| 点 **Auto 16 ms** | GPU 有持续余量时逐级恢复，最终到 100%。没有有效计时的设备保持当前比例并提示计时不可用。 |

**Pipeline → Scene resolution / VRS** 可以调整当前场景的开关、固定比例、上下限和时间预算。用 Game 确认主相机效果。独立的 3D 编辑视口保留自身分辨率，主相机跳过时标为 `main_skipped`。旧场景默认关闭两项功能。Game 内嵌预览按游戏输出区域计算 100%，不再按整个 Editor 窗口分配主相机 HDR 尺寸。

## 生效范围和回退

- Forward、FrameGraph 和可视化图的 ScenePass 对天空和不透明物体请求原生着色率。透明物体、相机事件、阴影图、后处理和 HUD 保持常规着色率。自定义 CommandBuffer 管线保留其目标和绘制顺序。
- [Metal](../src/genesis/rhi/metal/metal_rate_map.hpp) 用单层 `MTLRasterizationRateMap` 在场景中心保留 1:1 采样。片元着色器使用原生坐标解码器还原 HDR 颜色和深度，供透明物体、TAA 和 SSAO 使用。物理尺寸表示光栅存储范围。额外附件和还原 pass 有内存和执行开销，实际收益取决于着色负载。
- [Vulkan](../src/genesis/rhi/vulkan/vk_backend.cpp) 要求 Vulkan 1.2 以上、`VK_KHR_fragment_shading_rate`、pipeline 特性、单采样 2×2 速率和动态命令入口。使用整个指定 pass 的 2×2 粗着色，附件尺寸不变，其他 pass 恢复 1×1。本机 MoltenVK 未暴露该扩展，只验证了回退。支持该扩展的独立 Vulkan 设备仍需原生实测。
- OpenGL 和 WebGPU 当前没有接入原生 VRS。设备不支持时按常规速率绘制，保留单独设置的分辨率比例。`unsupported` 表示无可用路径，`no_scene_pass` 表示没有合格的场景绘制，`rate_setup_failed` 表示当次原生资源或格式条件未满足。
- [分辨率控制器](../src/genesis/renderer/resolution.hpp) 通常每四个提交帧取一次 Profiler 异步 GPU 样本。[移动自动档校准](M24_EFFECT_QUALITY.md)期间共用逐帧采样。连续 5 个高负载样本且平滑耗时超过预算 110% 时降档，连续 10 个低负载样本且平滑耗时低于预算 72% 时升档。步长为 6.25 个百分点，每次调整后冷却 5 个有效样本。
- 冷却期外连续 3 次 GPU 耗时超过 250 ms 时直接降到当前策略下限。孤立的超长帧不进入平滑均值。非正数、非有限值和超过 4 秒的计时丢弃。连续 8 次未取到有效结果显示 `no_gpu_timing`。WebGPU 原生端使用光栅时间跨度，浏览器构建缺少 GPU 计时提供方时仅使用固定比例。
- 主场景和依赖它的中间目标随比例调整，重置 TAA 历史，旧资源按帧延后释放。阴影图、用户自建 RT、最终输出、HUD 和输入坐标不跟随缩放。GPU 计时包含该后端能采到的其他工作，CPU、阴影或提交受限的场景可能降到下限仍无法达到预算。

## 配置和观测

场景 JSON 的 `render` 和 Lua 的 `renderer.settings` 使用同一组字段。示例提供 [Lua 控制和试玩探针](../assets/scripts/p18_resolution.lua)。

| 字段 | 默认值 | 含义 |
|---|---|---|
| `vrs` | false | 请求原生着色率控制 |
| `dynamic_resolution` | false | 按 GPU 时间自动调整比例 |
| `render_scale` | 1 | 固定比例或自动模式上限，范围 0.5 至 1 |
| `min_render_scale` | 0.5 | 自动下限，生效值不超过上限 |
| `target_gpu_ms` | 16.67 | GPU 时间预算，范围 0.25 至 100 ms |

Lua 从 `renderer` 读取 `scene_width/height`、`output_width/height`、`render_scale`、`resolution_source`、`resolution_ms`、`vrs_path`、`vrs_width/height`。RHI 报告中的 `device_flags.vrs` 和 `features` 描述设备能力，`frame.vrs` 和 `frame.resolution` 描述当帧请求和结果。

## 复测

```sh
for b in metal vulkan opengl webgpu; do
  GENESIS_P18_CAPTURE_DIR=/tmp/p18_verify GENESIS_VALIDATION=1 \
    build/bin/genesis_tests --backend "$b" --filter p18_resolution || exit 1
done
build/bin/genesis_editor --backend metal --workspace game --frames 240 \
  --scene assets/scenes/p18_resolution.scene.json \
  --screenshot /tmp/p18_game.png --rhi-report /tmp/p18_rhi.json \
  --profile-report /tmp/p18_profile.json
```

自动测试覆盖控制器迟滞、无计时回退、旧场景重置、保存与加载、鼠标点击六个按钮、固定机位像素差异、TAA 历史重置和可视化管线切换。对比性能时保持同一机位与窗口尺寸，关闭自动调节，分别测量 100%、100% 加 VRS 和 50%。排除启动与着色器编译帧，比较 GPU 时间和实际帧间隔。
