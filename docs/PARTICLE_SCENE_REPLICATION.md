# 使用独立编辑器 1:1 复刻原版 `3d particles` 场景操作指南

本文档详细说明如何使用独立编辑器 `Genesis Editor`（`./build/bin/genesis_editor`）从零手动复刻 `GenesisDemo` 内置的原版 `3d particles` 场景（对应源码 `demo/demo_feature_scenes.cpp:107-226`），导出标准 `GENPKG01` `.gpkg` 资产包，并在 `GenesisDemo` 的 `Asset Package Browser` 中加载还原验收。

> **快捷一键生成命令**：除按下方步骤在 UI 中纯手工搭建外，也可运行命令行一键生成精确复刻工程与资产包：
> ```bash
> ./build/bin/genesis_editor --make-particles-replica assets/packages/particles_replica.gpkg
> ```
> 该命令会同时生成可编辑源场景 `assets/scenes/particles_replica.scene.json` 与运行时资产包 `assets/packages/particles_replica.gpkg`。

---

## 一、原版 `3d particles` 场景实体与参数清单

原版场景共包含 **10 个核心实体**（4 个灯光/相机/环境/地面基础节点 + 2 根静态碰撞遮挡柱 + 4 组不同特性的 3D 粒子发射器），参数对照如下：

| 序号 | 节点名称 | 节点类型 | 位置 `Position` | 核心组件与关键参数 |
|---|---|---|---|---|
| 1 | `MainCamera` | `Camera3D` | Orbit Target `(0, 1.2, 0)`, Dist `9.0`, Yaw `22°`, Pitch `18°` | `CameraComponent`: `FOV = 55°`, `Far = 300`, `Active = true`；`CameraControllerComponent`: `Orbit` 模式 |
| 2 | `Sun` | `DirectionalLight3D` | `(0, 6, 0)`，仰角 `45°` / 方位角 `35°` | `LightComponent`: `Directional`, `Intensity = 4.0`, `Color = (1.0, 0.96, 0.90)`, `CastShadow = true` |
| 3 | `Environment` | `WorldEnvironment` | `(0, 0, 0)` | `EnvironmentComponent`: `HDR = textures/sky_equirect.hdr`, `Intensity = 1.0`, `ShowSkybox = true` |
| 4 | `Particle Ground` | `MeshInstance3D` | `(0, 0, 0)` | `Primitive = plane (size 20)`，独立材质 `BaseColor = (0.12, 0.15, 0.19)`, `Roughness = 0.92`；`RigidBody(Static)` + `Collider(Plane)` |
| 5 | `Particle Occluder 0` | `MeshInstance3D` | `(-0.9, 0.9, 0.3)`，`Scale = (0.45, 1.8, 0.45)` | `Primitive = box (size 1)`，材质 `BaseColor = (0.32, 0.36, 0.42)`, `Roughness = 0.70`；`RigidBody(Static)` + `Collider(Box, half=0.5)` |
| 6 | `Particle Occluder 1` | `MeshInstance3D` | `(0.9, 0.9, -0.4)`，`Scale = (0.45, 1.8, 0.45)` | 同上（复制 `Particle Occluder 0` 修改坐标即可，材质已自动独立克隆） |
| 7 | `Particle Fountain` | `ParticleEmitter3D` | `(-2.2, 0.12, 0.0)` | **碰撞+加法混合喷泉**：`Capacity=1400`, `Rate=150`, `Cone(radius=0.08, angle=32°)`, `Life=[1.6, 2.8]`, `Speed=[2.8, 4.8]`, `Gravity=(0,-4.6,0)`, `Damping=0.08`, `Size=0.16`, `Additive=true`, `Collision=true (r=0.035, bounce=0.38, friction=0.18)`, `Seed=1337`, `Prewarm=0.45`，橙红三段渐变 + 挂载 `TextComponent` `"collision + additive"`（偏移 `(0, 2.5, 0)`） |
| 8 | `Particle One Shot` | `ParticleEmitter3D` | `(0.0, 1.2, -1.7)` | **一次性球面爆发**：`Capacity=128`, `OneShot=true`, `Rate=0`, `SphereSurface(r=0.12)`, `Life=[0.8, 1.4]`, `Speed=[1.5, 3.2]`, `Spread=180°`, `Gravity=(0,-1.8,0)`, `Size=0.13`, `Seed=77`，青蓝渐变 |
| 9 | `Particle Moving Local` | `ParticleEmitter3D` | `(2.0, 1.0, 0.0)` | **局部空间跟随发射器**：`Capacity=400`, `Rate=65`, `Box(0.12)`, `LocalCoords=true`, `Life=1.8`, `Speed=[0.15, 0.45]`, `Spread=45°`, `Size=0.10`, `Seed=912`，紫罗兰渐变 + `TextComponent` `"local-space follower"`（偏移 `(0, 1.4, 0)`）+ 参数化正弦轨迹（`Center=(2,1,0)`, `RadiusX=0.8`, `Speed=1.2`, `BobAmp=0.2`, `BobSpeed=1.7`） |
| 10 | `Particle World Ring` | `ParticleEmitter3D` | `(0.0, 2.5, 1.6)` | **世界空间自旋光环**：`Capacity=500`, `Rate=80`, `Ring(r=0.55)`, `LocalCoords=false`, `Life=[1.0, 2.0]`, `Speed=[0.2, 0.7]`, `Spread=25°`, `Size=0.09`, `Seed=445`，翠绿渐变 + 参数化自旋 `YawDegPerSec = 20.05°/s (0.35 rad/s)` |

---

## 二、在 `Genesis Editor` 中一步步手工搭建流程

### 第 1 步：启动独立编辑器并新建空白基础场景
1. 启动编辑器：
   ```bash
   ./build/bin/genesis_editor --backend metal
   ```
2. 点击顶部菜单栏 **`Scene -> New Starter Scene`**，编辑器会自动初始化包含 `MainCamera`、`Sun`、`WorldEnvironment` 与 `Ground` 的干净起点场景。
3. 在左侧 `Scene` 树依次调整基础环境：
   - 选中 `MainCamera`：在右侧 `Inspector` 将 `FOV` 设为 `55.0`，点击 `+ Add Component...` 添加 `CameraController` 并设为 `Orbit`（Target `(0, 1.2, 0)`，Distance `9.0`，Yaw `22°`，Pitch `18°`）；
   - 选中 `Sun`：将 `Intensity` 设为 `4.0`，颜色设为暖白 `(1.0, 0.96, 0.90)`；
   - 选中 `WorldEnvironment`：在 `HDR Equirect` 下拉框中选择 `textures/sky_equirect.hdr`；
   - 选中 `Ground`（重命名为 `Particle Ground`）：`Mesh` 设为 `plane`、`Size = 20.0`，材质 `Base Color` 调为深岩灰 `(0.12, 0.15, 0.19)`、`Roughness = 0.92`；通过 `+ Add Component...` 添加 `RigidBody`（`Static`）和 `Collider`（`Plane`）。

### 第 2 步：搭建两根粒子碰撞遮挡柱
1. 在左侧 `Scene` 面板点击 **`+ Add`** -> 选择 **`MeshInstance3D`**，按 `F2` 重命名为 `Particle Occluder 0`。
2. 在右侧 `Inspector`：
   - `Transform 3D`：`Position = (-0.9, 0.9, 0.3)`，`Scale = (0.45, 1.8, 0.45)`；
   - `Mesh`：`Primitive = box`，材质颜色 `(0.32, 0.36, 0.42)`，`Roughness = 0.70`；
   - 点击 **`+ Add Component...`** 依次挂载 `RigidBody`（`Static`）和 `Collider`（`Box`，`Half Extents = (0.5, 0.5, 0.5)`）。
3. 选中 `Particle Occluder 0` 按 **`Cmd+D`** 复制出 `Particle Occluder 1`，将其 `Position` 改为 `(0.9, 0.9, -0.4)`。

### 第 3 步：创建四组 3D 粒子发射器与 3D 文字标签
1. **碰撞喷泉（`Particle Fountain`）**：
   - 点击 `+ Add` -> `ParticleEmitter3D`，设置 `Position = (-2.2, 0.12, 0.0)`；
   - 在 `ParticleEmitter3D` 组件栏选择贴图 `textures/particle_soft.png`，按上表填入 `Capacity = 1400`、`Rate = 150`、`Shape = Cone (r=0.08, angle=32)`、`Gravity = (0, -4.6, 0)`，勾选 `Additive` 与 `Scene Collision`（`Radius = 0.035, Bounce = 0.38, Friction = 0.18`），配置橙红三色渐变；
   - 点击底部 `+ Add Component...` -> 添加 **`Text 3D / HUD`** 组件，输入文本 `"collision + additive"`，`Offset = (0, 2.5, 0)`，`Size = 0.20`。
2. **一次性球面爆发（`Particle One Shot`）**：
   - 新增 `ParticleEmitter3D`，`Position = (0.0, 1.2, -1.7)`，勾选 `One Shot`，`Shape = SphereSurface (r=0.12)`，`Capacity = 128`，贴图选 `textures/particle_soft.png`，配置青蓝渐变。
3. **局部空间正弦跟随粒子（`Particle Moving Local`）**：
   - 新增 `ParticleEmitter3D`，`Position = (2.0, 1.0, 0.0)`，勾选 **`Local Coords`**，`Shape = Box (0.12, 0.12, 0.12)`，配置紫罗兰渐变；
   - 添加 `Text 3D / HUD` 组件，文本 `"local-space follower"`，`Offset = (0, 1.4, 0)`；
   - 展开 `Parametric Motion Track`，勾选 `Enable Orbit / Bob / Spin`，设置 `Center = (2, 1, 0)`、`Radius X = 0.8`、`Angular Speed = 1.2`、`Bob Amplitude = 0.2`、`Bob Speed = 1.7`。
4. **世界空间自旋粒子环（`Particle World Ring`）**：
   - 新增 `ParticleEmitter3D`，`Position = (0.0, 2.5, 1.6)`，取消勾选 `Local Coords`，`Shape = Ring (r=0.55)`，配置翠绿渐变；
   - 在 `Parametric Motion Track` 中勾选启用，将 `Yaw Spin (deg/s)` 设为 `20.05`。

### 第 4 步：在底部 `VFX Timeline` 预览并一键导出 `.gpkg`
1. 在底部 `VFX Timeline` 面板拖动 `Scrub` 滑条（`0 ~ 12s`），可确定性回放任意时刻的碰撞弹跳、正弦拖尾与世界环旋转效果；点击 `Particle One Shot` 旁的 `Restart` 可随时重触发爆发。
2. 按 `Cmd+S` 保存源工程至 `assets/scenes/particles_replica.scene.json`。
3. 点击顶部工具栏最右侧蓝色按钮 **`Export .gpkg`**，输出路径填写 `assets/packages/particles_replica.gpkg` 并确认，底部 `Output` 面板将打印零错误打包校验报告（含 `GENPKG01` 自校验通过信息）。

---

## 三、在 `GenesisDemo` 中实机加载验收

1. **通过 `GenesisDemo` 交互式 `Asset Package Browser` 窗口加载**：
   ```bash
   ./build/bin/genesis_demo --backend metal
   ```
   在主菜单打开 `Windows -> Asset package browser`，在列表中点击 **`particles_replica.gpkg`** 并点击 **`Load package`**，即可看到完整还原的碰撞喷泉、障碍柱弹跳、正弦移动局部粒子与旋转光环，且控制台 `0 warnings, 0 errors`。
2. **命令行直接指定资产包加载验证**：
   ```bash
   ./build/bin/genesis_demo --backend metal --scene package --package assets/packages/particles_replica.gpkg
   ```
3. **重导入回 `Genesis Editor` 二次编辑验证**：
   ```bash
   ./build/bin/genesis_editor --backend metal --import-package assets/packages/particles_replica.gpkg
   ```
