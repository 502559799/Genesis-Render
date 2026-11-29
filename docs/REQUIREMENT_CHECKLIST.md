# v4 / v5 requirement checklist

This page maps every requested subtask to its implementation, demo entry point,
automated tests and documentation.

## First round (v4)

| Requirement | Implementation | Demo / entry | Tests | Docs |
|---|---|---|---|---|
| Read code/docs, build and run, fix bugs | Baseline clean build; OpenGL/Vulkan verified; fixed compute-era build/runtime issues | `./build.sh`, `genesis_tests`, `--selftest` | 119 tests, cross-backend MATCH | `docs/TEST_REPORT.md`, `docs/VERIFICATION.md` |
| Runtime effect asset package with scene/material/3-backend shaders/textures/scripts/config | `AssetPackage`, `AssetPackage` loader/extractor, JSON `SceneLoader`, packer | `--scene package --package FILE`, Asset package browser | `package.*` | `docs/ASSET_PACKAGES.md` |
| Offline asset authoring | `tools/genesis_pack.py` build/validate/list/extract; `assets/packages/*_src` | `scripts/build_demo_packages.sh` | packer validation + package tests | `docs/ASSET_PACKAGES.md` |
| JavaScript V8 parity with Lua + RTTI + scene building | `JSSystem`, generic RTTI binding, constructors, globals, `genesis.*` facade, Lua fallback | Lua / JS console, `--script file.js` | `js.rtti_scene_construction`, `package.cascade_scene_runs_from_package` | `docs/JS_SCRIPTING.md` |
| Physics: rigid bodies, collision detection, collider shapes, hinge; dedicated subpage | `PhysicsSystem`, `RigidBody`, `Collider`, `HingeJoint`, raycast, debug draw | `--scene physics --lab physics` | `physics.*` | `docs/PHYSICS.md` |
| Mini-game using multiple engine capabilities, packaged assets, physics | Cascade package + JS/Lua gameplay + HUD + scoring + restart | `--scene game`, Cascade game panel | `package.cascade_scene_runs_from_package` | `docs/CASCADE_GAME.md`, `docs/ASSET_PACKAGES.md` |
| 3D Gaussian splatting, dedicated page, limitations doc | PLY 3DGS parser, depth sort, screen-space Gaussian splats | `--scene gaussian --lab gaussian` | `gaussian.*` | `docs/GAUSSIAN_SPLATTING.md` |
| Self-test and README/architecture update | `--selftest` covers all scenes/panels; docs updated | `./build/bin/genesis_demo --selftest` | 0 errors | `README.md`, `ARCHITECTURE.md`, `架构设计文档.md` |

## Second round (v5)

| Requirement | Implementation | Demo / entry | Tests | Docs |
|---|---|---|---|---|
| 2D sprite-sheet sequence animation | `SpriteAnimationComponent`, `drawSprite` UV quads | Animation lab | `animation.sprite_and_vertex_animation_scene` | `docs/ANIMATION.md` |
| 3D vertex animation with compute shader | `VertexAnimationComponent`, compute-written vertex buffer, barriers | Animation lab | `compute.vertex_animation_kernel`, `animation.*` | `docs/ANIMATION.md` |
| Three backend implementations | GL 4.3+ SSBO/dispatch; Vulkan compute pipeline + barriers; Metal compute encoder + MSL | per backend `TEST_GPU` | GL + Vulkan executed; Metal code path implemented (macOS only) | `docs/ANIMATION.md`, `docs/BACKEND_COMPATIBILITY.md` |
| Refactor into 4 API types | `API::RenderingAPI`, `ComputeAPI`, `RayTracingAPI`, `EncoderDecoderAPI`, `Engine::apis()` | Engine APIs (4) panel | `api.four_facades`, all legacy tests | `docs/FOUR_APIS.md` |
| Rendering API | RHI/RenderSystem facade | existing scenes | all render tests | `docs/FOUR_APIS.md` |
| Compute API | storage buffers, kernels, dispatch, barriers, readback | Animation + RT pages | `compute.vertex_animation_kernel` | `docs/FOUR_APIS.md` |
| Ray Tracing API | GPU compute ray tracer, shadows/reflection, CPU fallback, hardware-RT extension point | Ray tracing lab | `raytracing.gpu_trace_to_texture` | `docs/RAY_TRACING.md` |
| Encoder & Decoder API | Raw/PNG in-process; H.264 + demux/mux through directly linked libavcodec/libavformat; hardware encoder detection + software fallback; **MediaPlayer** video + SDL audio playback | Encoder / Decoder lab, Media player | `codec.*`, `codec.media_player_decodes_video_and_audio` | `docs/ENCODER_DECODER.md` |
| Preserve old functionality | Existing code paths untouched; refactor is a facade layer | all scenes | 119 tests, cross-backend MATCH | `docs/TEST_REPORT.md` |

## Third round (v6): FrameGraph / PBR / Tracy / WebGPU

| Requirement | Implementation | Demo / entry | Tests / verification | Docs |
|---|---|---|---|---|
| Read code+docs, build & run locally, verify/fix existing features | Linux deps install, clean CMake/Ninja build (GL+VK), fixed missing local `result.glb` test/demo fallback (`ModelViewer::pickDefaultModel`), hardened null target | `./build.sh`, `genesis_tests`, `--selftest` | 139 tests / 78300 checks, GL↔VK mean diff 0.000 MATCH; `--selftest` 0 errors; GL/VK demo screenshots checked | `README.md`, `架构设计文档.md` |
| Filament-style FrameGraph + dynamic pipeline + new scene | `framegraph/` (handles, pass decls, cull/order/lifetime/pooling, barriers, RP/FB cache, DOT); engine `FrameExecutor::frameGraph()` shadow→scene→SSAO→Bloom→composite graph | `--scene framegraph` (`fg`), FrameGraph/PBR lab, `GENESIS_FRAMEGRAPH=1` | `framegraph.*` 6 cases × GL/VK (clear/readback, cull, aliasing, ping-pong edges, rebuild, engine capture) | `docs/FRAMEGRAPH.md`, §13.1 架构文档 |
| PBR: Cook-Torrance / IBL / SSAO / Bloom / dynamic shadows / tonemap+color / Lit·Subsurface·Cloth·Unlit | existing CT+IBL+ACES extended with shadow map+PCF, depth-reconstruct SSAO+blur, HDR soft-knee Bloom, material lobes + UBO/RTTI/JSON | FrameGraph scene material balls; lab sliders; Material editor; scene JSON | FG engine capture grows/shrinks passes; GL/VK screenshots; existing PBR/IBL tests still MATCH | §13.2, `docs/PBR.md`, `docs/FRAMEGRAPH.md` |
| Tracy v0.14+ profiler: full-chain zones, timing, frame capture, multi-backend (GL/Metal/Vulkan) | vendored Tracy **0.14.1**, `GENESIS_ENABLE_TRACY`/`--tracy`, `debug/profiler.hpp` GS_ZONE macros across Engine/ECS/Render/FG; FrameMark+plots; PNG/sequence capture panel+CLI | Profiler/Tracy panel, `--record`, `tracy-capture` | live `tracy-capture -s8`: 186 frames / 5673 zones / valid .tracy; instrumented demo runs headless GL; backend-neutral macros compile on all RHIs incl. Metal | `docs/PROFILING.md`, §13.3 |
| WebGPU backend for all effects + test model asset | `rhi/webgpu/` ~4.5k LOC (wgpu-native v29): SPIR-V passthrough + combined-sampler binary split + clip-Y rewrite, immediates(push-const), dynamic UBO, RP/FB, readback, blit/mipmap, X11 surface; `fetch_webgpu.sh` | `--backend webgpu`, `--scene webgpu` | **full `--backend webgpu` suite: 96 tests / 41106 checks / 0 fail / exit 0** (render/PBR/IBL/CB/text/UI/lua/compute/GS/RT/FG); demo + full ImGui + FG chain screenshots 0 validation error | `docs/WEBGPU.md`, §13.4, `assets/models/webgpu_validation.glb`, `assets/scenes/webgpu_showcase.scene.json` |
| UI interaction panel + docs/README | FrameGraph lab (graph/resource tables, params, DOT), Profiler panel (timing + capture), Scene/Windows menu + `--lab framegraph|profiler` | `--selftest` opens both panels | selftest traverses FrameGraph + WebGPU scenes, 0 errors | `README.md`, `ARCHITECTURE.md`, 架构文档 v6 |

## Fourth round (v7 / v2 fused): Animation / Particles / 4-Backend & Resize Hardening

| Requirement | Implementation | Demo / editor | Tests / verification | Docs |
|---|---|---|---|---|
| Read source/docs, build/run baseline and preserve old features | Clean branch from baseline `338a4ad`; preserved `ModelViewer`, drag-and-drop GLB and all v4/v5/v6 scenes | existing scenes + `--selftest` across 4 backends | **268 tests / 153,096 checks / 0 fail**, 4-backend pixel-exact `MATCH` (`0.000/255`) | `docs/TEST_REPORT.md` |
| Metal startup black screen / error fix | `SDL_WINDOW_METAL` + Retina drawable sync, `D32S8` `Nearest` depth sampler, `passesCompatible()` RP check, balanced semaphore, device-lost handling | native Metal visible window + all ImGui editors | `MTL_DEBUG_LAYER=1` across 268 tests + windowed captures (`0 warnings, 0 errors`) | `docs/METAL_VALIDATION.md`, §14.7 |
| Vulkan window resize, minimize/restore & validation fixes | `0x0` minimize suspend/resume, semaphore-safe resize, per-image `render_finished`, depth-only `sample_view`, `RenderTarget` `SAMPLED_BIT`, position-only shadow vertex layout, `in_frame_` guard | dynamic window resize + `--backend vulkan` | `GENESIS_VALIDATION=1` across 268 tests incl. `resize.*` (`0 warnings, 0 errors`) | `docs/BACKEND_COMPATIBILITY.md`, §14.7 |
| Shader regeneration cannot erase Metal/WGSL variants | staged outputs, atomic publish, `--require-msl/--require-wgsl`, strict CMake `AUTO` toolchain check, WGSL coordinate fix | normal build / `--shaders` | `tests/test_shader_generation.py` (3/3 OK) | `docs/BUILD.md` |
| Keyframes, tracks, AnimationPlayer | typed values, TRS/Value/Method tracks, nearest/linear/cubic + `computeAutoTangents()`, loops/reverse/events, crossfade/queue, exact whole-cycle root motion | clip transport/dopesheet timeline/pose key capture, JSON save/load | `animation.*` CPU tests | `docs/ANIMATION.md` |
| AnimationTree and state machine | `Clip` / `Blend2` / `Add2` / `BlendSpace1D` / `StateMachine`, `*` any-state, float expressions, transition modes/priority/reset/travel | state/trigger/`BlendSpace1D` speed slider, tree JSON | runtime travel/blend/JSON roundtrip tests + demo selftest | `docs/ANIMATION.md` |
| Skeletal animation | glTF skins/clips/IBM import, shared immutable model, independent CPU skinning uploaded once per frame for both shadow and main passes | two characters, skeleton/bounds debug | `skeleton.*`, `animation3d.*` CPU + 4-backend GPU | `docs/ANIMATION.md` |
| Ragdoll | world-space physical bones, `BallJoint`, group filtering, whole/subtree, impulse, smooth recovery | ragdoll controls in Animation3D panel | solver/ragdoll lifecycle + 4-backend GPU scene | `docs/ANIMATION.md` |
| Complete particle feature set and editor | deterministic fixed-step pools, sub-step safe `local_coords`, shapes/bursts/curves/turbulence/6 presets/collision, sorted 3D quads | independent Particles scene and full emitter editor | `particles.*` CPU + 4-backend GPU | `docs/PARTICLES.md` |
| Multi-backend implementation (GL/Metal/Vulkan/WebGPU) | backend-neutral simulation, native `CAMetalLayer` WebGPU surface, unified RHI paths | `--backend gl|vulkan|metal|webgpu` | all 4 backends executed natively on Apple M4 Max | `docs/BACKEND_COMPATIBILITY.md`, `docs/TEST_REPORT.md` |

## Verification summary

```text
# v6 (this round, Ubuntu 22.04 + llvmpipe/lavapipe)
genesis_tests (GL + Vulkan): 139 run, 0 failed, 78300 checks, cross backend MATCH (mean 0.000/255)
framegraph tests: 6 cases x 2 backends OK
genesis_demo --backend gl --headless --selftest : [selftest] done: 0 error(s), exit 0
Tracy 0.14.1: tracy-capture 8s live trace OK (186 frames, 5673 zones)
WebGPU (wgpu-native v29 / lavapipe): full suite 96 run / 0 failed / 41106 checks / exit 0;
  webgpu_rhi cube+IBL tests OK; --scene webgpu and --scene framegraph demo captures 0 validation errors;
  full ImGui (FrameGraph/Profiler panels) on WebGPU verified

# v5 baseline
tests run      : 119
tests failed   : 0
checks         : 78084
cross backend  : MATCH
RESULT: PASS

./build/bin/genesis_demo --backend gl --headless --selftest
[selftest] done: 0 error(s)
```

## Honest platform limitations

- **Metal** cannot be compiled or run in this Linux container.  The Metal
  compute path and MSL kernel are implemented; the same backend-parameterised
  tests execute it on macOS.
- **Hardware ray tracing** (RT cores) is not enabled; the Ray Tracing API uses
  the portable GPU compute tracer, with documented `VK_KHR_ray_tracing` /
  Metal RT extension points.
- **Hardware video codecs** require a device (NVENC/VA-API/QSV/VideoToolbox).
  This container has none, so H.264 runs through libx264; the API reports the
  hardware entries as unavailable instead of claiming acceleration.
- Apple OpenGL caps at 4.1 and has no compute shaders; Metal covers compute,
  vertex animation and ray tracing on macOS.
