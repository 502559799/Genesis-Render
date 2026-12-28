# M3-1 GPU 粒子模拟

## 在 Editor 中验收

打开 [gpu_particles_lab.scene.json](../assets/scenes/gpu_particles_lab.scene.json)，运行场景并切到游戏相机。左右两套粒子共用相同的种子、发射速率、寿命、曲线和力场。左侧金色底座是 CPU 参考组，右侧蓝色底座请求 GPU。两组应从青色环带升起，向外展开并过渡到紫色、橙色。相机透视会造成左右投影差异。标题 `GPU / REQUESTED` 表示资产的配置意图，实际路径看 Inspector。

1. 选中 `GPU / Vortex` 的 `ParticleEmitter3D`。支持计算的后端显示 **GPU | Compute + instanced draw**，VFX Timeline 对应轨道显示 **[GPU]**。本机 macOS OpenGL 4.1 显示 **CPU fallback**，仍应有完整画面。
2. 切换 **GPU Simulation** 并尝试撤销、重做。路径切换时发射器会重新按种子初始化并预热。**Restart** 可重播，**Burst +35** 可手动发射。暂停后再拖动时间轴，检查粒子不会在画面重绘时额外前进。
3. 保持 GPU 勾选，改成 **Alpha Blend** 或启用 **Local Space**，恢复播放。查看回退原因并确认特效继续显示。还原为 **Additive Glow**、**Camera Billboard** 和世界空间后会恢复 GPU。若资源创建失败，点 **Restart** 重新尝试。
4. 保存场景或使用 **Save .vfx.json** 再加载。只有请求开关持久化。打开旧场景时默认沿用 CPU。

## 适用范围

[M3-2](M32_PARTICLE_SURFACES.md) 在同一模拟路径上增加了网格实例绘制。下表中的单格纹理限制只适用于公告板。网格模式会忽略序列帧设置，切回公告板时恢复使用。

适合火花、光点、能量场等数量较多的加法混合特效。沿用 [P4-1](P41_VFX.md) 的组件、预设、发射形状、固定步进、延迟、循环、一次性发射、爆发和随机序列。上层逻辑仍可控制启停、重启和发射，并读取存活、过期与丢弃计数。

| 条件 | 执行方式 |
| --- | --- |
| 未设置 `gpu_simulation` 或设为 `false` | CPU，保留原粒子数组和渲染路径 |
| 设备支持计算，世界空间、加法混合、面向相机、单格纹理 | 可选 GPU，支持重力、阻尼、径向力、涡流、湍流、旋转、颜色、大小及速度曲线 |
| 碰撞、拖尾、子发射器事件、本地空间、分格动画、其他朝向或需要逐粒子深度排序 | CPU，并显示原因 |
| 每条曲线超过 8 个点、容量超出 1 至 131072、预热超过 180 步或寿命超过 1000 万个固定步 | CPU，并显示原因 |

场景简写可在 `components` 内使用以下配置。完整配置使用版本 1 的 `particle_emitter`，见示例场景。

```json
{
  "particle_emitter": {
    "preset": "magic",
    "gpu_simulation": true,
    "additive": true,
    "capacity": 4096,
    "emission_rate": 1200
  }
}
```

组件反射暴露可写的 `gpu_simulation` 和只读的 `gpu_active`。Editor 对象属性路径为 `particles.gpu_simulation`。旧脚本可继续沿用已有控制接口。C++ 直接访问 `particles[i]` 的业务要保留 CPU 模式，GPU 模式下活粒子的完整状态只在设备上。

## 实现与代价

- CPU 负责发射、随机数、容量、逐步力场和按到期时间维护存活数。每个新粒子上传 64 字节，每步力场 64 字节，每次调度额外上传 432 字节参数，有死亡时再写 4 字节清零计数器。常规帧无粒子读回。寿命按固定步向上取整，CPU 累加浮点年龄在临界值可能差一个步长。
- 计算着色器每组 64 个线程，按出生时刻积分，死亡时用原子计数压紧有效实例。两份 GPU 状态缓冲交替读写，合计每容量单位 160 字节。容量 20000 时约 3.05 MiB，另有按在途帧分配的命令缓冲和 CPU 到期记录。容量应接近实际峰值。
- 每帧先计算，各视图复用结果。没有固定步或新增粒子时复用上一份输出。沿用原场景粒子图层、深度测试、纹理和混合管线，每个可见发射器每个视图一次实例绘制。粒子组按发射器原点与透明物体排序，不逐粒子交错排序。与半透明玻璃或烟雾穿插时建议对照 CPU 路径。大面积重叠仍会消耗像素填充带宽。
- 暂停或倒拖时间轴时可丢弃已过期粒子的历史。若连续未渲染且存活粒子仍依赖超过 256 个未提交步，系统会重启到 CPU 以限制积压。改变容量或 GPU 固定帧率也会重启。设备资源创建失败后在下一次模拟更新回退。
- Player 的 `inspect` 和 `profile` 在 `quality` 下提供 `gpu_particle_emitters`、`gpu_particles`、`particle_dispatches`、`particle_upload_bytes`、`particle_fallbacks`。移动端 `--profile` 日志记录后四项。绘制数按视图累计，调度数按模拟批次累计，暂停时可见粒子仍在而调度为零。

## 自动验证

```sh
cmake --build build --target GenesisTests GenesisEditor GenesisEditorTests GenesisPlayer -j 6
SDL_AUDIODRIVER=dummy build/bin/genesis_tests --filter m31 --all-backends
SDL_AUDIODRIVER=dummy build/bin/genesis_tests --filter particles --all-backends
SDL_AUDIODRIVER=dummy build/bin/genesis_editor_tests
build/bin/genesis_player --scene assets/scenes/gpu_particles_lab.scene.json \
  --backend metal --headless --width 960 --height 540 --frames 60 \
  --fixed-dt 0.016666667 --screenshot /tmp/genesis-m31.png
```

在 Apple M4 Max 上，Metal、Vulkan 经 MoltenVK、原生 WebGPU 都执行计算和实例绘制。OpenGL 4.1 验证 CPU 回退。测试专用读回对比 97 个粒子的 14 个标量，两次采样最大绝对误差约 1.2 × 10⁻⁷。同相机切换路径的画面平均绝对误差低于 0.000003，通道按 0 到 1 归一化。此外验证了预热、不同出生时刻、过期压紧、无步重绘、五秒连续跳转、释放和重启，以及 Editor 对象属性和 VFX 资产往返。

同一场景打包后还通过了浏览器与移动模拟器验证。下表记录右侧发射器的一帧采样。各端采样时刻不同，存活数会变化。Android 模拟器初次开机时应用被系统挂起，等待开机完成后重测，连续两次收到出帧统计并检查了前台截图。iOS 设备构建已完成。本次未在实体手机上运行。

| 平台 | 后端 | GPU 实例 | 调度 | 回退 | 上传字节 |
| --- | --- | ---: | ---: | ---: | ---: |
| Chrome | WebGPU | 4541 | 1 | 0 | 3060 |
| Android API 35 模拟器 | Vulkan | 4529 | 1 | 0 | 3060 |
| iOS 18.1 模拟器 | Metal | 4548 | 1 | 0 | 3060 |

## 性能对照

Release 桌面 Player，960 × 540，无窗口、固定 1/60 秒。由对照场景移除所有名称含 ` / ` 的实体，仅保留其中的 `GPU / Vortex`，移到 `[0,-1.1,0]`。设置容量 20000、每秒发射 12000、基础大小 0.018，分别关闭和开启 `gpu_simulation`。用 `--playtest-ipc` 打开场景，执行 `{"op":"profile","warmup":60,"samples":180}`。下表为同一台机器最终构建的一轮单场景采样，单位 ms。最后一帧有 19787 个 GPU 实例、一次调度、上传 12468 字节。两组均为 5 次绘制。

| 后端 | CPU 模拟帧耗时 P50 | GPU 模拟帧耗时 P50 | CPU 模拟帧耗时 P95 | GPU 模拟帧耗时 P95 | GPU 设备耗时 P50，关闭 → 开启 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Metal | 2.661 | 0.239 | 2.883 | 0.444 | 0.340 → 0.198 |
| Vulkan | 2.807 | 0.283 | 3.028 | 0.484 | 0.354 → 0.191 |
| WebGPU 原生 | 3.372 | 0.302 | 3.796 | 0.370 | 0.354 → 0.173 |

帧耗时取 `wall_ms`，包含主线程更新、渲染提交和等待。设备耗时来自异步 GPU 时间戳，原生 WebGPU 开启组有 166 个有效样本，其余各组为 180 个。主要收益在 CPU 积分、排序、顶点展开和上传。设备耗时受负载影响，前一轮测量中 Metal 的设备耗时从 0.180 ms 增至 0.193 ms，而帧耗时从 2.654 ms 降至 0.230 ms。不能据此保证 GPU 本身也会更快。结果不代表屏幕刷新率或手机性能，小规模粒子建议先保留默认 CPU 并按实测选择。
