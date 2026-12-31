# Four-Backend Compatibility Matrix (OpenGL / Vulkan / Metal / WebGPU)

Every engine capability—including FrameGraph, dynamic shadows/SSAO/Bloom,
Subsurface/Cloth PBR, keyframe/tree/skeletal animation, physical ragdolls, and
deterministic 3D particles—is implemented above or through `RHI::RHIDevice` and
verified natively on **macOS arm64 (Apple M4 Max)** across all four backends.

| Capability | OpenGL 4.1 | Vulkan 1.1+ (MoltenVK) | Metal (MSL 2.1) | WebGPU (wgpu-native v29) | Verification |
|---|---|---|---|---|---|
| PBR + IBL + HDR Tonemap + PostFX | ✅ | ✅ | ✅ | ✅ | 4-backend pixel-exact `pbr` & `features` (`mean diff 0.000/255`) |
| Filament-style FrameGraph + transient pooling | ✅ | ✅ | ✅ | ✅ | `framegraph.*` parameterized GPU tests + dynamic resize |
| Dynamic directional shadow + SSAO + Bloom | ✅ | ✅ | ✅ | ✅ | `framegraph.*`, `--scene framegraph` across all 4 backends |
| `Lit` / `Subsurface` / `Cloth` / `Unlit` shading | ✅ | ✅ | ✅ | ✅ | Material editor, JSON scenes, FrameGraph PBR showcase |
| `.gpkg` asset packages + JSON scenes + Lua/JS RTTI | ✅ | ✅ | ✅ | ✅ | `package.*`, `lua.*`, `js.*` |
| Physics (rigid bodies, colliders, hinge, ball joint, sweep) | ✅ | ✅ | ✅ | ✅ | `physics.*` CPU + Ragdoll & Particle collision GPU tests |
| [3D Gaussian Splatting](GAUSSIAN_SPLATTING.md) | CPU projection and sort | GPU compute | GPU compute | GPU compute | `genesis_tests --filter gaussian --all-backends` |
| 2D Sprite + 3D Compute Vertex Animation | ✅ (GL 4.3+ compute) | ✅ | ✅ | ✅ | `compute.vertex_animation_kernel`, `animation.*` |
| Ray Tracing API (GPU compute + CPU fallback on GL 4.1) | ✅ (CPU fallback on macOS GL 4.1) | ✅ (GPU compute) | ✅ (GPU compute) | ✅ (GPU compute) | `raytracing.gpu_trace_to_texture` |
| Clips, Player, `BlendSpace1D`, StateMachine, Root Motion | ✅ | ✅ | ✅ | ✅ | `animation.*` CPU + `animation3d.*` GPU |
| glTF Skins, Per-Entity CPU Skinning & Shadow Stream | ✅ | ✅ | ✅ | ✅ | `skeleton.*`, `animation3d.shared_skin_tree_shadow_and_ragdoll` |
| Ragdoll Physics & Smooth Animation Recovery | ✅ | ✅ | ✅ | ✅ | `animation3d.*` + interactive Ragdoll editor |
| Deterministic 3D Particles, Turbulence, Presets & Collision | ✅ | ✅ | ✅ | ✅ | `particles.*` CPU + GPU + `--scene particles` |
| Dynamic Window Resize & Minimize/Restore | ✅ | ✅ | ✅ | ✅ | `resize.dynamic_resize_with_framegraph_skinning_and_particles` |

## Native macOS 4-Backend Test Summary

```bash
MTL_DEBUG_LAYER=1 GENESIS_VALIDATION=1 ./build/bin/genesis_tests
```

```text
tests run      : 268
tests failed   : 0
checks         : 153096
check failures : 0
cross backend  : MATCH (all 6 backend pairs mean diff 0.000/255, worst 0)
RESULT: PASS
```

> Note: Apple's macOS OpenGL driver is capped at OpenGL 4.1 (no compute shaders);
> compute vertex animation and GPU compute ray tracing run natively on **Vulkan,
> Metal, and WebGPU** on macOS, while OpenGL transparently uses CPU ray tracing
> fallback and supports CPU skeletal skinning + 3D particles identically.
