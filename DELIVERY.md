# Genesis Render v2（v7 融合版）交付入口

## 构建与运行（OpenGL / Vulkan / Metal / WebGPU 四后端默认全开）

```bash
./build.sh

# 四后端交互运行示例
./build/bin/genesis_demo --backend metal  --scene animation3d --lab animation3d
./build/bin/genesis_demo --backend vulkan --scene particles   --lab particles
./build/bin/genesis_demo --backend webgpu --scene framegraph  --lab framegraph
./build/bin/genesis_demo --backend gl     --scene animation3d
```

- `animation3d`（兼容 `--scene anim_showcase`）：关键帧/轨道编辑（含关键帧时间轴可视化、当前骨骼姿态一键录制、Catmull-Rom 自动切线）、`AnimationPlayer`、`Blend2` / `Add2` / `BlendSpace1D`、状态机（含 Any-State `*` 与浮点条件表达式）、glTF 多实例独立骨骼蒙皮（含动态阴影）、根运动、物理 Ragdoll（球窝关节、冲量与平滑恢复）与 JSON 持久化。
- `particles`（兼容 `--scene particle_showcase`）：确定性 3D 粒子池、6 套一键预设（`Fountain`/`Fire`/`Smoke`/`Sparks`/`Snow`/`Magic`）、连续/单次/定时爆发、`local`/`world` 坐标、颜色渐变/尺寸曲线、三维旋度湍流场、`sweepSphere` 几何碰撞、透明深度排序合批与配置 JSON 保存加载。
- `framegraph`：Filament 风格动态渲染图（`shadow_map -> opaque_scene -> ssao(+blur) -> bloom(bright+H/V blur) -> composite -> overlay`），支持 `Lit` / `Subsurface` / `Cloth` / `Unlit` 四种材质着色模型。
- `animation`：原有 2D sprite-sheet 与 GPU compute 顶点动画回归场景。

## 实机测试与全量验证

```bash
# 全量单元测试（CPU + OpenGL + Vulkan + Metal + WebGPU + 跨后端逐像素比对）
MTL_DEBUG_LAYER=1 GENESIS_VALIDATION=1 ./build/bin/genesis_tests

# 着色器构建事务与原子性测试
python3 tests/test_shader_generation.py

# 四大后端全场景自动化自检（均 0 warnings, 0 errors）
./build/bin/genesis_demo --backend gl     --headless --selftest
./build/bin/genesis_demo --backend vulkan --headless --selftest
./build/bin/genesis_demo --backend metal  --headless --selftest
./build/bin/genesis_demo --backend webgpu --headless --selftest
```

本机（macOS arm64, Apple M4 Max）实测结果：

- **`genesis_tests`**：**268 项测试 / 153,096 次断言 / 0 失败**；`pbr` 与 `features` 参考场景在 **OpenGL / Vulkan / Metal / WebGPU** 四后端全部 12 组两两对比 **`mean diff 0.000/255, worst 0 -> MATCH`**；开启 `MTL_DEBUG_LAYER=1` 与 `VK_LAYER_KHRONOS_validation` 全程 **0 条硬件校验警告/错误**。
- **`genesis_demo --selftest`**：OpenGL、Vulkan、Metal、WebGPU 四大后端全部 **`done: 0 error(s)`**。
- 详细测试数据见 [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md)，交互验证步骤见 [`docs/VERIFICATION.md`](docs/VERIFICATION.md)，架构与专题说明见 [`架构设计文档.md`](架构设计文档.md)、[`docs/ANIMATION.md`](docs/ANIMATION.md)、[`docs/PARTICLES.md`](docs/PARTICLES.md)、[`docs/METAL_VALIDATION.md`](docs/METAL_VALIDATION.md)、[`docs/WEBGPU.md`](docs/WEBGPU.md)。
