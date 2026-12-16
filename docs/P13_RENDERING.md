# TAA、级联阴影（CSM）与 Forward+ 验收说明

[Solar Colonnade 示例场景](../assets/scenes/p13_lighting_showcase.scene.json)展示了 P1-3 的三项核心渲染升级：4 级联实用切分阴影图（CSM）、支持最多 128 盏动态光的 Forward+ 分块剔除（场景内置 1 盏主方向光 + 26 盏动态点光 + 6 盏聚光灯，共 33 盏实时光源）以及带深度扩张重投影与 YCoCg 方差裁剪的时间抗锯齿（TAA）。交互 HUD 与轻柔动态灯光脚本位于 [p13_lighting_showcase.lua](../assets/scripts/p13_lighting_showcase.lua)。

## 人工验收步骤

从仓库根目录启动 Editor（默认加载示例场景）：

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p13_lighting_showcase.scene.json
```

1. **实时交互验收（Game 工作区或独立 Player）**：
   - 查看左上角 HUD 状态栏：`Lights: 33 (32 local) | CSM: 4 cascades | Forward+: ON (WxH, max ..., avg ...) | TAA: ON (hist ...)`。
   - 点击 `CSM: 4x` 依次切换 `4x -> OFF -> 1x -> 2x -> 4x`，观察近景细柱栏杆、中景柱廊与远景拱门阴影覆盖范围与清晰度的变化。
   - 勾选 `Cascade Tint`：检查柱廊地板与立柱由近到远呈现 4 段不同级联染色（绿 → 黄 → 橙 → 品红），且 12% 过渡带平滑无硬缝。
   - 勾选 `Tile Heatmap`：检查屏幕按 `16×16` 像素瓦片显示实时光源密度热力图（中央柱廊密集区偏红、两侧边缘偏冷蓝/绿），关闭 `Forward+` 核对关闭前后画面亮度与颜色一致（证明分块剔除无漏光）。
   - 切换 `TAA` 并留意前景右侧倾斜金属细栏杆与远景棋盘格边缘：开启 `TAA` 后高对比锯齿显著收敛平滑，且无高光黑点或拖影；勾选 `Orbit` 观察镜头缓动时 CSM 阴影边缘无抖动、TAA 重投影无明显鬼影。
2. **Editor 管线工作区与 Visual Pipeline Graph 验收（Pipeline / 3D 工作区）**：
   - 切换到 `Pipeline` 工作区，展开顶部 `TAA / CSM Shadows / Forward+` 面板，可在 Forward、FrameGraph 和 Visual Pipeline Graph 三条路径下实时调整级联数、最大阴影距离、级联染色、Forward+ 开关/瓦片尺寸（8/16/32/64px）/热力图、TAA 混合权重/方差裁剪/锐化与重置历史。
   - 在 Visual Graph 中点击 `+ Pass`，可添加 `Temporal AA (TAA)` 节点接入 `ScenePass -> TAA -> HdrComposite`，并在 `Directional Shadow` 节点上选择全局或独立级联数（1..4）；勾选 `Pass inspector` 可直接查看 `shadow_map` 的 2×2 四级联图集以及 `taa_resolve` 输出。
   - 切换到 `3D` 编辑视口：旋转/平移编辑器相机，验证 Editor 独立阴影图与独立 Forward+ Light Grid 在编辑态实时生效且不污染主相机状态。
3. **自动化测试复现**：

```sh
for b in metal vulkan opengl webgpu; do
  build/bin/genesis_tests --backend $b --filter p13_rendering || exit 1
done
python3 tests/test_shader_generation.py
build/bin/genesis_editor_tests
```

## 核心实现与四后端边界

| 模块 | 实现要点 | 约束与边界 |
|---|---|---|
| **CSM 级联阴影**（`shadow_csm.*`、`pbr_mesh.frag`） | 采用 PSSM 实用切分（`lambda` 混合对数与线性分布，1..4 级联）、每级联旋转不变包围球与世界原点纹素对齐（消除相机转向/移动抖动）；单 Pass 内通过行空间 `cmd->setViewport/setScissor` 绘制到 2×2 `RGBA16F` 图集，片元侧执行 16-tap 旋转 Vogel Disk PCF、按级联缩放法线/坡度偏移与 12% 级联边界平滑混合。 | 仅主方向光（`lights[0]`）投射 CSM 阴影；图集在 4 后端均使用 `row0_top = false` 行空间坐标，故采样公式完全一致。 |
| **Forward+ 分块多光**（`forward_plus.*`、`render_system*.cpp`） | `kMaxLights` 提升至 `128`（`LightsUBO` 8560 字节，< 16 KB 全平台 UBO 限制），方向光排在 `u_lights[0..dir-1]`，局部点光/聚光经视空间球体切平面投影（聚光灯收紧圆锥包围球，含 1px 抗 TAA 抖动边距）+ 4 侧面精确瓦片视锥剔除，编码为 `(tiles_x * 8) × tiles_y` 的 `RGBA8_UNORM` 纹理绑定在 set 0 binding 6（每 Tile 最多 31 盏局部光）。 | 采用 CPU 精确视锥剔除 + `RGBA8` 索引纹理而非 Compute SSBO，从而在 OpenGL 4.1（macOS 无 Compute/SSBO）、Vulkan、Metal 和 WebGPU 保持 100% 行为一致；当场景静态且瓦片数据未变化时跳过纹理上传。 |
| **TAA 时间抗锯齿**（`taa.hpp`、`post/taa.frag`） | 几何阶段应用 16 点 Halton(2,3) 亚像素抖动（兼容透视与正交投影，仅作用于 HDR 3D 场景目标，不影响 2D HUD）；后处理阶段通过 3×3 最近深度扩张、未抖动 `cur_inv_vp / prev_vp` 重投影、Karis 最大分量色调加权 + YCoCg 3×3 方差盒裁剪、速度自适应权重衰减与受限锐化输出到双缓冲 HDR 历史，镜头跳变（位移 > 8m 或视角突变 > ~45°）/缩放/切场景自动重置历史。 | 默认 `taa_enabled = false` 以保证既有单帧像素回归测试无抖动偏移；开启后在 Forward、FrameGraph、Visual Pipeline Graph（支持自动接入或显式 `GraphNodeKind::TAA` 节点）均可运行；静态/刚体与相机运动由深度重投影处理，不含逐骨骼/蒙皮物体的专用运动矢量缓冲。 |
| **着色器变体与 WebGPU WGSL** | GLSL 410、Vulkan SPIR-V 1.1、Metal MSL 2.1 由 `glslangValidator` + `spirv-cross` 编译并在四后端实测通过；本次改动涉及的 4 个着色器（`scene/pbr_mesh.vert`、`scene/pbr_mesh.frag`、`scene/skybox.frag`、`post/taa.frag`）同步更新了 WGSL 并已通过本机 `wgpu-native` 内置 Naga 校验器零报错验证（`p13_rendering_gpu.wgsl_naga_validation`），未改动着色器完整保留既有 WGSL。 | 本机未安装独立 `naga-cli` 二进制，亦未在浏览器实机运行 WebGPU，但桌面四后端 + `wgpu-native` Naga WGSL 模块校验 + Emscripten `GenesisWebPlayer` 链接均已验证通过。 |

## 场景 JSON 与脚本接口

- `render` 区块新增字段：`shadow_map_size`、`shadow_cascades`（1..4）、`shadow_max_distance`、`shadow_cascade_lambda`、`shadow_debug_cascades`、`forward_plus`、`forward_plus_tile_size`（8..64）、`forward_plus_heatmap`、`taa`、`taa_blend`、`taa_variance_gamma`、`taa_sharpen`。
- 脚本反射接口：`renderer.settings.{framegraph, shadows, shadow_map_size, shadow_cascades, shadow_max_distance, shadow_cascade_lambda, shadow_strength, shadow_pcf_radius, shadow_debug_cascades, forward_plus, forward_plus_tile_size, forward_plus_heatmap, taa, taa_blend, taa_variance_gamma, taa_sharpen}`，以及只读统计 `renderer.{active_lights, shadow_cascades, fp_tiles_x, fp_tiles_y, fp_local_lights, fp_max_lights_per_tile, fp_avg_lights_per_tile, taa_active, taa_history_frames}` 和 `renderer:resetTaaHistory()`。
