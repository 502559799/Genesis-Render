# 功能验证说明（v7）

本页说明如何复现验证；实际数字和平台限制以 `docs/TEST_REPORT.md` 为准。
历史 v6 文档保存在 `docs/legacy/VERIFICATION_v6.md`。

## 一键验证

```bash
./build.sh
MTL_DEBUG_LAYER=1 GENESIS_VALIDATION=1 ./build/bin/genesis_tests
python3 tests/test_shader_generation.py

# 四后端自动化自检
for b in gl vulkan metal webgpu; do
  ./build/bin/genesis_demo --backend $b --headless --selftest
done
```

本机（macOS Apple M4 Max）上 OpenGL、Vulkan、Metal、WebGPU 四大后端均默认启用并一次跑通全部 268 项单测与自检。

## 新动画能力

```bash
./build/bin/genesis_demo --scene animation3d --lab animation3d
./build/bin/genesis_tests --no-window --filter animation
./build/bin/genesis_tests --backend gl --filter animation3d
./build/bin/genesis_tests --backend webgpu --filter animation3d
```

在面板中依次验证：

1. 选择 clip，Pause/Resume/Stop/Play clip、时间轴、speed 和 crossfade。
2. Idle/Walk/Run travel，Wave/Death trigger，观察当前 state 和 transition blend。
3. 改 Blend2/Add2 权重，两个共享模型角色仍保持独立姿势。
4. 选择轨道/key，增删 key、改时间/Vec3/quat/插值；Save/Load clip 或 tree JSON。
5. 改骨骼局部 TRS，开关 bone/bounds debug；启用 ragdoll、Apply impulse、Recover。
6. 选择 right-arm subtree 后重复启停，确认只模拟对应子树并正确恢复。

自动测试对应 `animation.*`、`skeleton.*`、`animation3d.*`，覆盖插值、循环、反向
根运动、事件重入、混合/状态机、glTF skins/clips、CPU 蒙皮、独立实例、阴影、
球窝关节和 ragdoll 生命周期。无 UI 截图可排除面板遮挡：

```bash
./build/bin/genesis_demo --backend gl --headless --no-ui --scene animation3d \
  --frames 30 --fixed-dt 0.0166667 --screenshot /tmp/animation3d_no_ui.png
```

## 新粒子能力

```bash
./build/bin/genesis_demo --scene particles --lab particles
./build/bin/genesis_tests --no-window --filter particles
./build/bin/genesis_tests --backend gl --filter particles
./build/bin/genesis_tests --backend webgpu --filter particles
```

在面板中选择四种 emitter，验证 Restart/Restart all/Burst x64、enabled/emitting、
容量、rate、shape、life/speed、gravity/damping、local/world、seed/fixed FPS、
gradient/size curve、alpha/additive、碰撞及 JSON 保存加载。重点观察：

- 喷泉在地面反弹，柱体前后的粒子按不透明深度遮挡；
- one-shot 完成后显示 finished，restart 后以同 seed 重现；
- moving local 的已发射粒子跟随发射器，world ring 的旧粒子不跟随；
- 改变 blend mode、texture 和排序后没有 Overlay-only 穿透效果。

自动测试对应 `particles.*`，检查确定性、容量/寿命/burst、local coords、真实
场景几何、重力/地面碰撞和离屏亮度。

## Metal 启动与黑屏

Linux 上 `--backend metal` 应明确报告未编译并 exit 2，而不是黑屏或静默回退 GL。
工具链修复可在任何主机验证：

```bash
python3 tests/test_shader_generation.py
```

原生 Metal 必须按 `docs/METAL_VALIDATION.md` 在 macOS 上验证真实 swapchain、
300+ 帧、resize/minimize/restore、UI 和 clean shutdown。离屏截图、静态审查或
wgpu-native on Vulkan 均不能代替该验收。

## 既有功能回归

```bash
./build/bin/genesis_tests
./build/bin/genesis_tests --backend webgpu
./build/bin/genesis_demo --backend gl --headless --selftest
./build/bin/genesis_demo --backend vulkan --headless --selftest
./build/bin/genesis_demo --backend webgpu --headless --selftest
```

selftest 包含旧 sprite/compute 动画、PBR/IBL、FrameGraph、物理、Gaussian、
资源包、Lua/JS、媒体、材质/Inspector、CommandBuffer 和 Transform drag。
旧截图位于 `docs/images/`；本次三后端截图和日志位于
`artifacts/verification/final/`。
