# Genesis Standalone Editor — macOS 本地编译与全量验收指南

本文档提供在 macOS（Apple Silicon / Intel）上从源码编译 `GenesisEngine` + `GenesisEditor`、运行单元测试、执行 **Metal / OpenGL / Vulkan / WebGPU 四大后端**自检以及人工交互验收的完整步骤。

---

## 一、一键编译构建

在仓库根目录执行：

```bash
cmake -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DGENESIS_BUILD_EDITOR=ON \
  -DGENESIS_ENABLE_OPENGL=ON \
  -DGENESIS_ENABLE_METAL=ON \
  -DGENESIS_ENABLE_VULKAN=ON \
  -DGENESIS_ENABLE_WEBGPU=ON

cmake --build build -j8
```

构建完成后，`build/bin/` 下将生成以下核心可执行程序：
- `build/bin/genesis_editor`：**独立 Godot 4 风格场景与特效编辑器**
- `build/bin/genesis_editor_tests`：**独立编辑器核心、桥接、材质隔离与 `.gpkg` 往返测试套件**
- `build/bin/genesis_demo`：引擎综合演示宿主（含 `Asset Package Browser`）
- `build/bin/genesis_tests`：引擎原有单元测试套件

---

## 二、自动化回归与四后端自检命令

### 1. 运行编辑器专属单元测试与引擎回归测试
```bash
# 1) 独立编辑器 6 大模块 160 项断言测试（期望：0 failure(s)）
./build/bin/genesis_editor_tests

# 2) 引擎原有 131 项核心单元测试回归验证（期望：RESULT: PASS）
./build/bin/genesis_tests --no-window
```

### 2. 运行 macOS 四大图形后端端到端自检（`--selftest`）
```bash
for b in metal gl vulkan webgpu; do
  ./build/bin/genesis_editor --backend "$b" --selftest
done
```
期望输出依次打印：
- `[SelfTest] PASS on backend 'Metal'!`
- `[SelfTest] PASS on backend 'OpenGL'!`
- `[SelfTest] PASS on backend 'Vulkan'!`
- `[SelfTest] PASS on backend 'WebGPU'!`

---

## 三、人工交互核心体验验收清单（5 分钟全覆盖）

启动交互式编辑器（默认 Metal，可换 `--backend gl|vulkan|webgpu`）：
```bash
./build/bin/genesis_editor --backend metal
```

1. **左上方 `Scene` 层级树与显隐/锁定**：
   - 点击任意节点最右侧的 **`[眼睛]`** 图标，验证节点及其子树在 3D/2D 视口同步隐藏/显示；
   - 点击 **`[锁]`** 图标，验证在 3D 视口中点击该物体不会误选中或误拖动；
   - 拖拽一个子节点到另一个父节点上，验证父子关系更新且物体世界空间位置不发生跳变（把父节点拖给自身子节点时自动拦截环路）；
   - 点击 `+ Add` 按钮，验证可创建全部 17 类 3D/2D/音频/物理/粒子节点（包含新增修复的 `Cylinder` 与 `Capsule`）。
2. **右侧 `Inspector` 全量组件动态增删与 `[X]` 按钮**：
   - 选中任意节点，滑到 `Inspector` 底部点击 **`+ Add Component...`**，搜索并添加任意组件（如 `RigidBody`、`Collider`、`HingeJoint`、`Text 3D`、`AudioStreamPlayer 3D` 等）；
   - 点击任意非 `Transform` 组件标题栏最右侧醒目的红色 **`[X]`** 按钮直接移除该组件，随后按 **`Cmd+Z` / `Cmd+Shift+Z`** 验证组件及其全部参数无损撤销/重做；
   - 选中网格节点，按 `Cmd+D` 复制一份，修改副本的材质颜色或赋予 5 个贴图槽（BaseColor / MetallicRoughness / Normal / Occlusion / Emissive），验证原节点材质**绝不被连带污染**。
3. **左下角 `FileSystem` 与 `Import` 单源资产管线**：
   - 在 `FileSystem` 中浏览 `res://textures/` 或 `res://models/`，点击任意资产后切换到左上方 **`Import`** 页签，验证自动显示由 `engine.assets()` 驱动的导入类型与侧车参数，修改后点击 `Reimport` 立即生效；
   - 直接从 macOS Finder 拖入一张外部 PNG 图片到编辑器窗口，验证自动导入进 `res://imported_drops/` 并可在材质贴图槽立即选用。
4. **中央四工作区（`3D | 2D | Pipeline | Game`）与底部面板**：
   - 在 `3D` 视口按 `W / E / R` 切换平移/旋转/缩放 Gizmo，拉远/拉近镜头验证 Gizmo 保持约 94px 屏幕恒定大小，拖拽过程中按 `Esc` 验证立即取消回滚，点击右上角 XYZ 方向标验证平滑切换正交/轴向视角；
   - 切换到顶部 **`2D`** 页签，验证像素标尺、`1280×720` 安全框与 2D 节点选中/拖拽手柄；
   - 切换到顶部 **`Pipeline`** 页签，验证直接可视化编辑 `PipelineGraph` 渲染通道节点与预设；
   - 在底部 **`VFX Timeline`** 拖动 `Scrub` 时间滑条验证粒子确定性时间回溯；切换到 **`AI Copilot`** 点击 `Generate Scene` 验证异步生成完整新场景。
5. **1:1 粒子场景复刻与 `.gpkg` 跨宿主加载闭环**：
   ```bash
   # 生成（或通过菜单 Scene -> Load Template: 3D Particles Replica 导出）资产包
   ./build/bin/genesis_editor --make-particles-replica assets/packages/particles_replica.gpkg

   # 在原版 GenesisDemo 中加载导出的 .gpkg 实机运行
   ./build/bin/genesis_demo --backend metal --scene package --package assets/packages/particles_replica.gpkg

   # 将 .gpkg 重新导入回 Genesis Editor 继续编辑
   ./build/bin/genesis_editor --backend metal --import-package assets/packages/particles_replica.gpkg
   ```
