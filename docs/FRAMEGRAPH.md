# FrameGraph — dynamic render-pipeline architecture

Genesis Render includes a Filament-inspired frame graph in
`src/genesis/framegraph/`.  It is backend-neutral (built only on the RHI
interfaces) and coexists with the original imperative `FrameExecutor`
forward/custom paths.  The graph is **rebuilt and compiled every frame** from
the active settings, so toggling SSAO / Bloom / Shadows changes the actual
render passes dynamically (unused work is culled at compile time).

> The generic graph library has no ECS / Material dependency; engine-specific
> pass callbacks reuse the existing `FrameExecutor` draw primitives.

---

## 1. Concepts

```cpp
fg::FrameGraph graph(device);
graph.setExtent(width, height);

// resources: graph-owned transients ...
fg::ResourceId color = graph.createTexture(fg::TextureDesc{
    .name = "hdr", .format = RGBA16_SFLOAT, .width=0, .height=0, .scale=1.f });
// ...or engine-owned external resources (camera target, depth, shadow map)
fg::ResourceId hdr = graph.importTexture("camera_hdr", hdrTexture);

// passes declare reads / writes, then an execute callback
graph.addPass("ssao")
     .read(depth, fg::Access::Sample)
     .writeColor(aoTarget, 0, RHI::LoadOp::Clear, clearBlack)
     .execute([&](const fg::ExecuteContext &ctx) { /* record RHI work */ });

graph.addPass("composite")
     .read(hdr).read(ao).read(bloom)
     .writeColor(present, 0, LoadOp::Clear)
     .sideEffect()                 // never culled (present/readback/UI)
     .execute(...);

graph.compile();                  // cull + order + lifetime/pool + resources
graph.execute(commandBuffer);     // barriers + begin/end render pass + callbacks
```

### Compile stages (`FrameGraph::compile`)

1. **Resolve** resource dimensions (`0` size × `scale` = graph extent) and fold
   every pass declaration into RHI texture usage flags.
2. **Dependency edges** producer → consumer.  The producer is captured on each
   `read()` declaration, so a later pass reusing (writing) the same transient
   for ping-pong does not retarget an earlier read edge.
3. **Backward culling** from enabled side-effect passes; passes whose output is
   never consumed are marked `culled` and their transient resources are not
   allocated.
4. **Stable topological order** (declaration order is the tie-break).
5. **Lifetime intervals** (`first..last` live pass) and **resource aliasing**:
   transients with the same physical description and non-overlapping lifetimes
   share one pooled GPU texture.
6. **Realise** pooled `RHITexture`s and per-pass render passes / framebuffers
   (cached by attachment pointer + `RenderPassDesc` hash).

### Pass kinds

* **Raster pass** — declares `writeColor()` / `writeDepth()`.  The graph emits
  `beginRenderPass` (with the correct clear/load ops and framebuffer), sets the
  full-screen viewport/scissor, invokes the callback and ends the pass.
* **Callback pass** — dependency-only `read()` / `write()` declarations, no
  graph render pass.  Used for engine passes that manage an imported target
  themselves (scene, shadow, overlay) and for transfers/compute.

Before a callback/raster pass the graph emits explicit `pipelineBarrier`
transitions for sampled / copy / storage reads (the Vulkan backend tracks
layouts; GL/Metal treat them as compatibility no-ops).

---

## 2. Engine integration

The engine frame path is selected by `RenderSettings::framegraph`
(or the `GENESIS_FRAMEGRAPH=1` environment variable for headless/CI).

`FrameExecutor::frameGraph()` (`src/genesis/renderer/render_system_frame.cpp`)
declares the production graph:

```
shadow_map (optional)          depth-only casters -> persistent shadow RT
opaque_scene                   skybox + PBR opaque/transparent + debug + 3D text
ssao -> ssao_blur_h -> _v      depth-reconstructed hemisphere SSAO (half res)
bloom_bright -> _h -> _v       HDR threshold + separable Gaussian (half res)
composite (side effect)        HDR + AO + Bloom -> tonemap/gamma -> present/capture
AfterPost / Overlay / ImGui    existing event + UI composition (unchanged)
```

The effect chain resources are engine-owned `RenderTexture`s created lazily by
`RenderSystem::ensureEffectChain()` at half resolution; the directional shadow
map is a fixed-size persistent target (`ensureShadowMap()`) whose colour-depth
is bound to set 0 / binding 7 of the PBR shader.  Importing persistent targets
into the graph is the Filament-equivalent of importing history/swapchain
resources; graph-owned transient pooling is exercised directly by the generic
unit tests.

Toggling `SSAO` / `Bloom` / `Shadows` removes their passes on the next
per-frame recompile; the FrameGraph panel shows the live/culled topology,
resource lifetimes, pool slots and per-pass CPU record time.

---

## 3. Shaders

All effect shaders are single-source GLSL in
`src/genesis/renderer/shaders/post/`:

| Shader | Role |
|---|---|
| `ssao.frag` | view-space position reconstruction from device depth + inverse projection, hash-rotated hemisphere kernel, range-checked occlusion |
| `fg_blur.frag` | 9-tap separable Gaussian (direction supplied per axis) |
| `bloom_bright.frag` | soft-knee HDR bright-pass / downsample filter |
| `fg_composite.frag` | HDR scene × AO + additive Bloom, exposure, Reinhard/ACES/clamp tonemap, gamma, vignette, orientation flip |
| `scene/shadow_depth.{vert,frag}` | 128-byte push-constant (`lightVP`, `model`) depth pre-pass; writes `gl_FragCoord.z` to colour so shadow sampling needs no depth-aspect/sampler-compare differences across backends |

The shared `FgParams` std140 block is mirrored by
`Render::FgParamsUBO` in `render_ubo.hpp`.  Regenerate the baked GLSL/SPIR-V/MSL
after editing:

```bash
./build.sh --shaders        # or: python3 scripts/build_shaders.py
```

---

## 4. Demo / UI / tests

* Scene **FrameGraph + PBR models** (`--scene framegraph`, aliases `fg`, `pbrlab`):
  Lit (Cook-Torrance gold), Subsurface/wax, Cloth/velvet (Charlie sheen) and
  Unlit/emissive spheres, casters and a shadow-receiving ground, with the full
  graph enabled.
* **Windows → FrameGraph / PBR lab**: module/quality parameters, pass and
  resource tables, GraphViz DOT (`FrameGraph::toDot()`, copy-to-clipboard).
* **Windows → Profiler / Tracy**: timing summary and PNG/sequence capture.
* Tests in `tests/test_framegraph.cpp` (run per GPU backend):
  graph-managed clear/readback, dead-pass culling, lifetime aliasing,
  ping-pong producer-edge retention, dynamic rebuild, and an engine
  integration capture that asserts the graph grows/shrinks with the modules.

---

## 5. Portability notes

* The graph only uses the `RHI::RHIDevice` / `RHICommandBuffer` interfaces, so
  it runs unchanged on OpenGL 4.1+, Vulkan 1.1+, Metal and WebGPU.
* Offscreen targets follow the engine convention: NDC `y=-1` lands in row 0;
  only the display/capture composite applies the row-order flip
  (`TargetRef::row0_top` / `u_fg3.y`).
* Descriptor sets and dynamic UBO offsets follow the same ring-buffer model as
  the built-in forward path; effect parameter blocks are slices of
  `FrameAllocator`'s uniform ring.
