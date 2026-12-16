# 资源依赖闭包与内存预算验收说明

[Resource Closure & Memory Budget Studio 示例场景](../assets/scenes/p14_resource_budget_showcase.scene.json)演示了 P1-4 的两项核心能力：跨资产类型传递依赖闭包（含缺失引用与循环依赖检测、反向影响分析、未使用资产审计及 `.gpkg` 闭包清单嵌入）以及统一的 CPU/GPU 运行时内存预算与安全 LRU 回收。场景组合了 [DamagedHelmet.glb](../assets/models/DamagedHelmet.glb)、多文件 `.gltf/.bin` 模型、两个 [p14_prop_pod.prefab.json](../assets/prefabs/p14_prop_pod.prefab.json) Prefab 实例、IBL HDR 环境、音频流与带 `require("p14_budget_helpers")` 的 Lua 脚本（[p14_resource_budget_showcase.lua](../assets/scripts/p14_resource_budget_showcase.lua)、[p14_budget_helpers.lua](../assets/scripts/p14_budget_helpers.lua)）。

## 人工验收步骤

从仓库根目录启动 Editor：

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p14_resource_budget_showcase.scene.json
```

1. **实时交互与预算压测（Game 工作区）**：
   - 观察顶部 HUD 状态条：
     - 依赖闭包：`Closure: 22 assets, 14 edges, 0 missing, 0 cycles | Disk ... | Est CPU ... / GPU ...`（完整覆盖场景 → Prefab → glTF/bin → 贴图，以及场景 → Lua 主脚本 → `require` 辅助模块 → 贴图/音频）。
     - 内存预算：`Budget [OK] CPU .../256.00 MiB | GPU Tex .../512.00 MiB | GPU Tot .../1024.00 MiB | Evicted ...`。
   - 点击 `Warm Cold Textures` 预加载 4 张未绑定到活跃材质的冷纹理，观察 `CPU` 与 `GPU Tex` 实时上涨。
   - 点击 `Budget: NORMAL (256 MiB)` 切换为 `Budget: TIGHT (1 MiB)`，观察状态变为 `WARNING / EXCEEDED` 并自动触发冷缓存回收；再点击 `Trim / Evict Now` 核对 `Evicted` 计数增加、活跃场景材质（DamagedHelmet 与 Prefab 球体）保持完好且画面无闪烁。
2. **Editor 资源面板与单资产闭包检查（Resources / Import 面板）**：
   - 点击底部 `Resources` 标签页：左侧查看 `CPU Asset Cache`、`GPU Textures`、`GPU Meshes`、`GPU RenderTargets`、`Total GPU` 的彩色进度条、峰值与回收统计、可交互预算滑条（`CPU MiB`、`GPU Tex MiB`、`GPU Tot MiB`、`Auto-Evict`、`Trim / Evict Now`）以及按体积降序排列的 `Top Resident Resources`（标注 `Pinned` / `Cold`）；右侧点击 `Audit Live Scene Closure` 与 `Find Unused Assets` 查看实时分类体积与未引用资产清单。
   - 在左侧 `FileSystem` 选中 `assets/scenes/p14_resource_budget_showcase.scene.json` 或 `assets/prefabs/p14_prop_pod.prefab.json`，在 `Import` 面板底部展开 `Dependency Closure & Impact`，核对传递闭包节点、磁盘/估算 CPU/GPU 字节与反向依赖（`Used By`）。
3. **CLI 报告导出与自动化测试复现**：

```sh
build/bin/genesis_editor --headless --backend metal --workspace game \
  --scene assets/scenes/p14_resource_budget_showcase.scene.json --frames 8 \
  --resource-report /tmp/p14_resource_report.json

for b in metal vulkan opengl webgpu; do
  build/bin/genesis_tests --backend $b --filter p14_resource_budget || exit 1
done
build/bin/genesis_editor_tests
```

## 核心架构与边界

| 模块 | 实现要点 | 约束与边界 |
|---|---|---|
| **统一依赖闭包**（`src/genesis/assets/resource_closure.*`） | `scanAssetDirectRefs` 统一解析 `.scene.json`、`.prefab.json`、材质 JSON、`.gltf`/`.obj`/`.mtl`、序列帧（含 `pattern` 帧展开）、`.gvid.json` 及 Lua/JS 脚本（注释与字符串感知的只读词法扫描，提取 `require` 与字面量资产路径）；`computeDependencyClosure` / `computeLiveSceneClosure` 做 BFS 传递闭包与 3 色 DFS 环路检测，显式报告缺失引用与循环，并输出分类磁盘/CPU/GPU 体积估算。 | 脚本扫描不执行项目代码，因此仅覆盖字面量 `require` 与前缀匹配的字面量资产路径，动态拼接路径需在场景/清单中显式声明。 |
| **打包器闭包集成**（`editor/bridge/package_exporter.*`） | `exportSceneToGpkg` 自动计算并写入 `config/dependency_closure.json` 到 `.gpkg` 归档，结果结构体返回闭包节点数、缺失数、循环数与估算内存，支持 `max_package_bytes` 硬包体上限校验（超限时拒绝并清理输出文件）。 | 仍保留原有资源分目录改写与安全路径校验逻辑，未改变现有 `.gpkg` 二进制头格式。 |
| **CPU/GPU 内存预算与安全 LRU 回收**（`memory_budget.*`、`AssetPipeline`、`AudioServer`、`RenderScene/TextureCache`、`RenderSystem`） | 统一采集 CPU 纹理/模型/音频流与 GPU 纹理/IBL/字体/网格/BLAS/RenderTarget/环形缓冲的实时与峰值字节，按 `warning_threshold`（默认 80%）判定 `ok / warning / exceeded`。CPU 缓存按 LRU 回收冷项（下次访问透明重加载）；音频仅回收无活跃播放且无外部引用的冷流；GPU `TextureCache` 固定当前作用域及近 2 帧绘制材质的纹理，冷纹理经 `FrameAllocator::release` 延迟销毁并在材质再次准备时自动重加载。 | 活跃材质绑定的纹理、当前场景网格与管线核心 RenderTarget 视为 Pinned，不会被强制驱逐；GPU 纹理与网格字节按格式/Mip 链与缓冲大小精确统计，BLAS 采用按三角形索引数的保守估算。 |
