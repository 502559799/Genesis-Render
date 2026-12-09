# Genesis Render - architecture overview

The complete architecture document (class relations, frame sequence, backend
conventions, material / CommandBuffer / RTTI / text design, fixes) is
[`架构设计文档.md`](架构设计文档.md). This page is a short English summary.

## Layers

| Layer | Contents |
|---|---|
| RHI | One abstract device / command buffer interface with four native backends: OpenGL 4.1 core, Vulkan 1.1 (MoltenVK on macOS), Metal (Objective-C++, ARC, MSL 2.1), and WebGPU (wgpu-native v29 with native `CAMetalLayer` / X11 surface presentation, Dawn native & Emscripten browser targets). |
| FrameGraph (v6) | Backend-neutral Filament-style dynamic render graph (`src/genesis/framegraph`): resource handles, pass read/write declarations, per-frame compile (cull, order, lifetime aliasing/pooling), barriers and RP/FB cache with resize invalidation; engine graph adds shadow/SSAO/Bloom/composite passes. See `docs/FRAMEGRAPH.md`. |
| Profiling (v6) | Tracy 0.14.1 client behind `debug/profiler.hpp` (`GENESIS_ENABLE_TRACY`); zones across Engine/ECS/Render/FrameGraph, frame marks, plots and PNG capture. See `docs/PROFILING.md`. |
| Shaders | Single-source GLSL compiled offline into GLSL 410, SPIR-V, MSL 2.1 and WGSL (`scripts/build_shaders.py`, glslang + SPIRV-Cross + naga with atomic staging), 23 baked shaders in total. |
| Renderer | `RenderSystem` (ECS sync, IBL baking), `FrameExecutor` (forward or custom pipeline, command buffer interpreter, 2D/3D batching), `FrameAllocator` (per-frame dynamic UBO and vertex rings), `PipelineCache`, `RenderTexture`, `Material` library. |
| CommandBuffer | Recorded command lists (render targets, cameras, meshes with any material and matrix, scene, skybox, blits with 12 effects, 2D / 3D primitives, SDF text). They can be injected at six camera events, executed once, used as per-frame immediates, or build the whole frame (`PipelineMode::Custom`). |
| Text | SDF font atlas (distance transform), 2D and 3D text, `TextComponent` labels, outlines. |
| Reflection | `Reflect::Value / ObjectRef / TypeInfo / Registry`. 30+ engine types are registered (engine, world, entity, components, material, render texture, mesh asset, command buffer, renderer, settings, input, physics, animation and particles). |
| Script | Lua 5.4 **and JavaScript (V8)**. Both bindings are generic over the reflection registry, so scripts build complete scenes and render pipelines; each language has `start` / `tick` hooks and sandboxed globals. The legacy `genesis.*` API is kept for compatibility. |
| Physics | `PhysicsSystem` (order 95): rigid bodies, sphere/box/plane/capsule colliders, sequential-impulse contacts, friction/restitution/sleeping, hinge and body-local ball joints, triggers, ray casts and sphere sweeps. |
| Assets / Scene | JSON scene loader (`scenes/*.scene.json`, standalone materials, components, physics, scripts) and runtime `.gpkg` packages with zlib/CRC, offline packer and three-backend shader artifacts. |
| Gaussian | PLY 3DGS parser + CPU depth sort + screen-space alpha splats, isolated in `renderer/gaussian_splat.*` and a dedicated demo page. |
| Animation | `AnimationSystem` (92): sprite/compute compatibility plus typed clips/tracks (with Catmull-Rom auto tangents), `AnimationPlayer`, crossfades/events/loop-exact root motion, `Clip` / `Blend2` / `Add2` / `BlendSpace1D` / `StateMachine` (with `*` any-state and float expression conditions) trees. glTF skins/clips feed independent per-entity CPU skinning in `SkeletonSystem` (120) uploaded once per frame for both shadow and main passes. `RagdollActivationSystem` (93) and `RagdollPoseSystem` (96) bridge world-space physical bodies and skeleton poses. |
| Particles | `ParticleSystem` (130): deterministic fixed-step CPU pools, emission shapes/bursts, sub-step safe `local_coords` / world coordinates, gradients/curves, 3D curl turbulence, 6 built-in presets and sphere-sweep collision. Real transparent 3D quads are sorted with transparent meshes and batched through the existing RHI pipeline on every backend. |
| Vision & AI FX (v8) | `Genesis::Vision` (`src/genesis/vision`): self-contained in-process MediaPipe Tasks 7-model TFLite graph (`face_detector`, `face_landmarks_detector` 478-mesh, `face_blendshapes` 52 ARKit channels, `hand_detector`, `hand_landmarks_detector` 21 2D/3D joints, `gesture_embedder`, `canned_gesture_classifier` 8 classes) accelerated via Apple `Accelerate` (`cblas_sgemm`), plus optional macOS `Vision.framework` backend, pixel-space `square_long` ROI alignment, isotropic geometric invariants, hysteresis `ExpressionStateMachine`, `AVFoundation` live webcam capture (`NSCameraUsageDescription` embedded + `.app` bundle), and backend-neutral gesture/expression particle effects (`CommandBuffer::drawSprite` + `Blend2D`). See `docs/VISION.md`. |
| Audio & Reactive FX (v8) | `Genesis::Audio` (`src/genesis/audio`): Godot `master`-inspired `AudioServer` with multi-stage topological bus DAG, cycle-guarded `send` routing, strict DAW Solo isolation, two-phase forward-reference JSON bus layout serialization, **17 calibrated stereo DSP effects** (`Amplify`, RBJ `LowPass`/`HighPass`/`BandPass`/`Notch`, `EQ`/`EQ6`, `Compressor`, brickwall `Limiter`, Freeverb `Reverb`, `Delay`, `Chorus`, `Distortion`, granular `PitchShift`, `Panner`, `StereoEnhance`, `SpectrumAnalyzer`), `AudioStreamWAV`/`AudioStreamMP3` (`minimp3_ex` gapless)/`AudioStreamGenerator`, 1D/2D/3D spatial players with symmetric stereo point-source downmix, directional cones, air absorption and radial Doppler shift, quadrature dual-channel 1024-pt FFT (`Z = L + iR`, preserving out-of-phase `R = -L` energy) + beat flux detector, and `AudioSystem` (order 105) driving `AudioReactiveComponent` 3D particles (`--scene audio`). See `docs/AUDIO.md`. |
| Asset Pipeline & Import Dock (v8) | `Genesis::Assets` (`src/genesis/assets`) & `FileSystemImportStudio` (`demo/filesystem_import_studio.*`): Godot `master`-inspired `res://` asset pipeline supporting **1. `AnyFile`** (`Keep`/`RawBytes`/`TextFile`) and **2. `EngineImportable`** (`Texture2D`/`2DArray`/`3D`/`Cubemap`/`Atlas`/`Image`/`BitMap`, `Scene3D`/`MeshLibrary` with synthetic `__import_root__` zero-distortion skeletal `root_scale`, `AudioStream`, `VideoStream`, `FontSDF`, declarative JSON/scripts/shaders/splats/packages), non-destructive `.gdignore`, symlink-canonical `(st_dev, st_ino)` live hot-reload, sub-file dependency cascade auto-reimport, native 4-backend `Texture2DArray`/`Texture3D` GPU upload & slice readback, and 22-scene coverage auditing (`--scene asset_pipeline`). See `docs/ASSET_PIPELINE.md`. |
| APIs | Four public facades: `API::RenderingAPI`, `API::ComputeAPI`, `API::RayTracingAPI`, `API::EncoderDecoderAPI`; the legacy `render()`/`world()` paths remain compatibility aliases. |
| Media | `EncoderDecoderAPI` links libavcodec/libavformat/libswscale/libswresample directly (no subprocess) for H.264 encode/decode and `MediaPlayer` audio/video playback with SDL audio output. |
| UI | ImGui rendered through the RHI on all backends, plus a reflection-driven inspector. |

## Backend conventions

- Offscreen targets always receive NDC y = -1 in row 0. Metal shaders use `--flip-vert-y`, and Vulkan and Metal map the front face CCW to clockwise, so all three rasterise identically.
- `TargetRef::row0_top` marks display targets (swapchain, capture). Only presentation, readback, 2D and UI look at it.
- `DeviceInfo` exposes the depth clip range, row order, depth format (probed) and frames in flight. The renderer contains no backend branches.
- Every per-frame uniform is a dynamic UBO slice, so descriptor sets never change while the GPU may be using them.

## Frame

`Engine::tick`: input, then the UI frame, `device.beginFrame`, `world.update`
(Lua 50, JavaScript 51, CameraController 90, Animation 92, RagdollActivation 93,
Physics 95, RagdollPose 96, Transform 100, Audio 105, Skeleton 120, Particles 130,
RenderSystem 200 sync), `renderFrame` (forward or custom pipeline with its
command buffer events, then the UI) and `device.endFrame`.

A frame can therefore mix C++ systems, Lua, V8, physics and recorded command
buffers; scripted logic runs before the solver, and the solver writes transforms
before the renderer syncs them.

With `RenderSettings::framegraph` (or `GENESIS_FRAMEGRAPH=1`) the frame is
additionally expressed as a compiled `FrameGraph`: `shadow_map -> opaque_scene
-> SSAO(+blur) -> Bloom(bright + H/V blur) -> tonemap composite -> overlay`,
with passes dynamically removed when their module is disabled.  PBR includes a
directional shadow map (PCF), depth-reconstructed SSAO, HDR soft-knee Bloom and
four material models (Lit Cook-Torrance, Subsurface wrap/transmission, Cloth
Charlie-sheen, Unlit).  The default forward executor and its pixel-parity
behaviour are unchanged.

## Verification

`./build.sh --test [--validation]` runs the full CPU and GPU test suites on all
available backends. On macOS arm64 (Apple M4 Max) **all four backends (OpenGL,
Vulkan/MoltenVK, Metal, WebGPU/wgpu-native)** execute in a single pass: **268
tests, 153,096 checks, 0 failures**, with all 6 backend pairs matching pixel for
pixel (`mean diff 0.000/255, worst 0`) and zero `MTL_DEBUG_LAYER` /
`VK_LAYER_KHRONOS_validation` warnings or errors. See `docs/TEST_REPORT.md`,
`docs/VERIFICATION.md`, `docs/ANIMATION.md`, `docs/PARTICLES.md`,
`docs/METAL_VALIDATION.md`, `docs/WEBGPU.md`, `docs/PHYSICS.md`,
`docs/ASSET_PACKAGES.md`, `docs/JS_SCRIPTING.md` and `docs/GAUSSIAN_SPLATTING.md`.
