# Native Metal Validation (macOS Apple M4 Max Verified)

This page documents all Metal RHI & windowing fixes and their native macOS
hardware verification results on **Apple M4 Max (`arm64`, macOS)**.

## Fixed failure paths

- **SDL2 Metal window creation & Retina HiDPI sizing**: `window_system.cpp`
  includes `<SDL2/SDL_metal.h>`, passes the real `SDL_WINDOW_METAL` flag
  (replacing a wrong `0x00000020` fallback constant), queries drawable pixel
  dimensions via `SDL_Metal_GetDrawableSize`, refreshes drawable size immediately
  after `RHIDevice::create` attaches `CAMetalLayer`, and restricts
  `SDL_GL_SwapWindow` strictly to `BackendType::OpenGL`.
- **`D32_SFLOAT_S8_UINT` depth texture sampling**: Apple Silicon Metal forbids
  `MTLSamplerMinMagFilterLinear` when sampling `MTLPixelFormatDepth32Float_Stencil8`.
  `RenderSystem` now uses a dedicated `fg_depth_layout_` + `nearest_clamp_`
  sampler whenever binding depth textures (e.g. FrameGraph `ssao`), eliminating
  Metal API validation aborts.
- **RenderPass compatibility check**: `MetalCommandBuffer::beginRenderPass`
  checks `passesCompatible(fb->pass, pass)` (attachment count, formats, and
  depth/stencil presence) instead of raw pointer equality, ensuring `pass_clear`
  and `pass_load` share cached framebuffers without dropping `overlay` / ImGui
  draws.
- **Balanced semaphore & device-lost handling**: `nextDrawable` is acquired
  before creating the visible frame command buffer; every successful `beginFrame`
  releases its frame semaphore exactly once (including error completions and
  early rollbacks via `rollbackFrameAcquire()`).
- **MSL 2.1 language target & composite function cache**: `MTLCompileOptions`
  pins `MTLLanguageVersion2_1`, and compiled `id<MTLFunction>` entries are keyed
  by `(code_hash, code_size, entry)` to avoid hash collisions.
- **Atomic shader generation**: `scripts/build_shaders.py` stages outputs in a
  temporary directory and atomically publishes them, while CMake `AUTO` mode
  preserves committed MSL/WGSL sources unless the full shader toolchain is
  available.

## Executed native macOS verification (`Apple M4 Max`)

All checks below were executed on native Apple Silicon hardware with
`MTL_DEBUG_LAYER=1` enabled:

```bash
# 1. Full parameterized CPU + 4-backend GPU suite (OpenGL, Vulkan, Metal, WebGPU)
MTL_DEBUG_LAYER=1 GENESIS_VALIDATION=1 ./build/bin/genesis_tests
# -> tests run: 268, failed: 0, checks: 153096, cross backend: MATCH (mean diff 0.000/255)

# 2. Automated full-engine selftest on Metal
MTL_DEBUG_LAYER=1 ./build/bin/genesis_demo --backend metal --headless --selftest
# -> [selftest] done: 0 error(s)

# 3. Visible CAMetalLayer window + ImGui + FrameGraph + Animation3D + Particles + dynamic resize
MTL_DEBUG_LAYER=1 ./build/bin/genesis_demo --backend metal --scene animation3d --width 960 --height 600 --frames 30
MTL_DEBUG_LAYER=1 ./build/bin/genesis_demo --backend metal --scene particles   --width 960 --height 600 --frames 30
MTL_DEBUG_LAYER=1 ./build/bin/genesis_demo --backend metal --scene framegraph  --width 960 --height 600 --frames 30
# -> 0 warnings, 0 errors, non-black oriented frames matching Vulkan/WebGPU pixel-for-pixel
```
