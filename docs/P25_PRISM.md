# P2-5 GPU Ray Queue 与间接光追

## 在 Editor 中验收 Prism

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p25_prism.scene.json
```

打开 Game 后，先看顶部的实际执行路径。支持计算的后端应显示 GPU indirect。顶部的 px 数字是上一渲染帧实际使用的 Hybrid 分辨率。tiles max 表示该分辨率能覆盖的最大块数，镜头移动时保持不变。启用队列或切换网格的当帧显示 Queue requested，下一帧再根据实际派发结果确认路径。要看哪些块真正入队，请用 Tiles。

| 操作 | 预期画面 | 对应原理 |
|---|---|---|
| 关闭 Queue，再打开 | 关闭诊断显示后，同一镜头的反射、阴影、AO、GI 应保持一致 | 改变派发范围，保持相同的光照函数和采样种子 |
| 打开 Tiles | 入队的块覆盖橙色网格，跳过的区域偏蓝 | 任一像素需要光追就保留整个 8×8 块，物体边缘会包含少量天空 |
| 打开 Split | 左侧只保留光栅直接光，橙色网格集中在右侧 | 左半屏的光追效果掩码为零。分界线不对齐时保留跨界块 |
| 选择 Sky only，随后点 Scene | 纯天空时橙色网格消失，返回后重新出现 | 间接参数每帧重置。零工作组时仍有完整天空 |
| 关闭 Tiles 和 Split，切换 GI | 接触处、暗面及反射附近会改变 | GI 控制一次漫反射间接光，与间接派发是两项独立功能 |
| Close up / Wide view | 可见物体占屏比例和网格覆盖范围变化 | 需求由该帧 GBuffer 决定 |

在 Pipeline 工作区选择 **Hybrid Ray Query** 节点，使用 **GPU Ray Queue** 和 **Show tiles**。也可在独立 Demo 的 hybrid_rt 编辑面板切换。普通 Forward 场景没有这个节点。旧场景默认关闭队列。

### 分辨率和按钮联动

- Hybrid 图源原来固定为 384 像素宽。在 960×540 的窗口中，384×216 只有目标像素数的 16%，放大会使轮廓出现明显台阶。图源现在跟随场景渲染目标，包含 Render Scale 和动态分辨率。为限制每帧槽的 GBuffer 和射线缓冲开销，超过 1920×1080 的像素总量时按比例缩小，每轴最小 16 像素。直接派发和队列派发共用这套规则。单独的 HybridPipeline 仍按调用者指定的尺寸渲染。
- Tiles 的橙色网格用于查看 8×8 工作组覆盖。块内各像素独立求交。检查画质时请关闭 Tiles。启用 Tiles 会联动开启 Queue，关闭 Queue 会同时关闭 Tiles。Close up 或 Wide view 都会退出 Sky only。
- 游戏输入保留一帧中按下和松开的两个事件标记。Editor Game 视口结合 ImGui 的点击和 SDL 的按下事件判断按钮，避免相邻帧各发生一次完整点击时被当成长按。同一按钮一帧内多次按下仍只产生一个布尔标记。

## GPU 做了哪些工作

1. 保留原 GBuffer。ResetRayQueue 用 GPU 拷贝把间接参数恢复为三个 uint32 值 `{0, 1, 1}`。
2. ClassifyRayTiles 按 8×8 像素检查覆盖、光照开关、半屏条件和金属度。需要追踪的块只做一次全局原子追加。空块在分类阶段直接生成天空或直接光，避免残留上一帧的颜色。
3. IndirectTrace 以队列长度作为 X 方向工作组数。着色器从队列恢复原始像素坐标，继续使用原有的阴影、AO、反射及一次 GI 查询。随后沿用降噪、拷贝及输出流程。
4. 调度器声明参数缓冲的传输写、着色器读写与间接命令读，以及颜色缓冲的读写依赖。队列存放在颜色缓冲尾部，每个候选块额外占 16 字节，避免超过 WebGPU 的八个存储缓冲绑定限制。参数和复位缓冲各占 12 字节。按帧槽隔离资源，缩放时重建绑定。

队列以屏幕块组织工作。射线仍在块内按需发射，未实现按单条射线排序或逐次反弹的多级队列。每帧提交一次间接命令，即使 GPU 最终执行零个工作组。渲染循环没有读取队列长度。C++ 验证工具可在提交完成后调用 `HybridPipeline::captureTileCount`，显式读回 12 字节。

## 能力边界与兼容性

- RHI 矩阵中的 `hybrid_ray_queue` 对应计算着色器间接派发。Metal 可用原生内联求交，Vulkan 可用原生内联查询或计算 BVH，WebGPU 使用计算 BVH。macOS OpenGL 4.1 没有计算着色器，保留全屏片元 BVH。
- `ray_queue` 继续表示原生 TraceRaysIndirect，单独报告 Vulkan 的特性协商和加载结果。Hybrid 不要求此项开启。Apple Silicon 上的 MoltenVK 只验证了计算 BVH 路径。
- 目前每个候选块对应一个工作组。单轴超过 65,535 块时回退全屏，创建队列资源失败也回退。分类和原子操作有成本，场景覆盖率很高时建议先测量。
- 可移植 C++ `RayQueue` 现在要求带 Indirect 用途的 GPU 缓冲、4 字节对齐的偏移和连续三个 uint32 工作组数。旧代码若传入可映射的像素尺寸，需要改为工作组数，直接派发请调用 `TraceRay`。Vulkan 原生 RT 接口仍使用射线启动尺寸。外部自定义命令缓冲需实现新增的 `dispatchIndirect` 接口。
- 节点 mode 的位值 1、2、4、8 分别控制 GI、半屏、队列和网格。Lua 可用 `renderer:hybridMode(id)` 读取，用 `renderer:setHybridMode(id, flags)` 更新。RHI 报告的 `frame.hybrid_ray_queue` 汇总间接命令数、容量和诊断开关。width 和 height 记录最后一个成功渲染的 Hybrid 图源的实际尺寸，Lua 通过 `renderer.hybrid_width` 和 `renderer.hybrid_height` 读取。

## 复测

```sh
cmake --build build --target GenesisTests GenesisEditor GenesisEditorTests GenesisDemo -j 8
for backend in metal vulkan opengl webgpu; do
    GENESIS_VALIDATION=1 GENESIS_P25_CAPTURE_DIR=/tmp/p25 \
        build/bin/genesis_tests --backend "$backend" --filter p25_prism || exit 1
done
```

137×83 离屏测试使用 Hybrid 默认几何，容量 198 块。Metal、Vulkan 和 WebGPU 在完整效果下读回 144 块，半屏为 80，关闭全部效果或转向天空为 0。测试还会比较直接和间接路径的像素差、非法参数、分辨率变化、按钮点击、场景保存重载与 OpenGL 回退。Prism 在 960×540、Render Scale 1.0 时使用 960×540，容量为 8160 块。回归覆盖同帧快速点击、切换当帧 HUD、0.75 和 1.0 渲染比例在各帧槽间往返。

Apple M4 Max 上，Metal 使用原生 inline query，Vulkan 经 MoltenVK 使用 compute BVH。对比 960×540 的 8 组截图，排除顶部 120 行 HUD，近景中有 3 个像素的通道差值超过 1/255，最大差值为 18/255。其余 7 组的通道差值均不超过 1/255。两个后端各自在关闭 Tiles 后切换 Queue，场景像素完全一致。

使用去掉 HUD 的 Prism 固定相机，Editor 实际渲染尺寸为 928×606。每组采集 180 帧，去掉前 30 帧。下表为一次复测的全帧 GPU 中位耗时，包含 Editor 工作。各组帧间隔中位数约 8.3 ms。

| 后端 | 画面 | 直接派发 | 队列派发 |
|---|---|---:|---:|
| Metal | 全屏 Hybrid | 5.126 ms | 5.777 ms |
| Metal | 半屏光栅对照 | 4.003 ms | 3.828 ms |
| Vulkan | 全屏 Hybrid | 5.333 ms | 6.167 ms |
| Vulkan | 半屏光栅对照 | 5.911 ms | 5.998 ms |

提高分辨率增加了光追和降噪开销。本次测试中队列在全屏时更慢，跳过空块的收益会受覆盖率、分类开销和平台影响。性能敏感的场景可调低 Render Scale，并在目标设备上对比两种派发方式。
