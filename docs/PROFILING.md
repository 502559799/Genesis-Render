# Profiling Genesis Render (Tracy 0.14+)

Genesis Render ships with **Tracy v0.14.1** client source vendored under
`src/external/tracy`. All engine instrumentation is compiled through the
backend-neutral `debug/profiler.hpp` macros (`GS_ZONE_*`, `GS_FRAME_MARK`,
`GS_PLOT_*`, `GS_MESSAGE_S`). When the CMake option is off (the default), every
macro is a zero-cost `do {} while (0)` and `TracyClient.cpp` is not compiled.

The same instrumentation is backend-independent, so identical CPU timelines
are produced for the **OpenGL, Vulkan, Metal and WebGPU** RHI backends on
Linux, macOS and Windows.

---

## 1. Build with the profiler client

```bash
# convenience wrapper
./build.sh --tracy

# or directly with CMake
cmake -S . -B build-profile -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DGENESIS_ENABLE_TRACY=ON
cmake --build build-profile -j
```

`GENESIS_ENABLE_TRACY=ON` defines `TRACY_ENABLE` and `TRACY_ON_DEMAND`
PUBLIC-ly on `GenesisEngine` (and therefore the demo and tests), adds
`src/external/tracy` to the include path and compiles
`src/external/tracy/TracyClient.cpp` once into the engine library.

> **On-demand mode** means the client only records while a Tracy GUI/capture
> is connected; an instrumented headless run without a profiler attached has
> minimal overhead and never blocks on the network.

### macOS / Metal

```bash
xcode-select --install
brew install cmake sdl2 tracy          # tracy provides the GUI server
cmake -S . -B build-profile -DGENESIS_ENABLE_TRACY=ON -DGENESIS_BACKEND_METAL=ON
cmake --build build-profile -j
./build-profile/bin/genesis_demo --backend metal
```

The Tracy client supports macOS directly; the engine zones do not reference
any GL/Vulkan symbols in common code. Metal GPU command timing is available
through Tracy's `TracyMetal.hmm` for integrators; the built-in engine zones
already measure RenderSystem / FrameGraph CPU recording time and frame
boundaries for every backend.

---

## 2. Connect the Tracy GUI

Use a Tracy GUI built from the **same 0.14.x** source (protocol versions are
matched to the vendored client):

```bash
# from a Tracy 0.14.1 checkout (https://github.com/wolfpld/tracy/tree/v0.14.1)
brew install tracy                     # macOS, or build profiler/ on Linux/Windows
tracy-profiler                         # then Connect to 127.0.0.1:8086
```

Then launch the demo normally:

```bash
./build-profile/bin/genesis_demo --backend gl --scene framegraph
# also works with: --backend vulkan | metal | webgpu
```

The timeline contains:

| Zone | Covers |
|---|---|
| `Engine::tick` | whole frame |
| `Input/pollEvents`, `UI/build (ImGui)`, `RHI/beginFrame`, `RHI/endFrame+present` | top-level phases |
| `ECS/world.update` and one **dynamic** `ECS::<SystemName>` zone per scheduler system | Lua/JS, camera, animation, physics, transform, RenderSystem sync |
| `Render/renderFrame`, `RenderSystem::executeFrame`, `syncFromWorld`, `renderAndCapture` | renderer entry points and GPU readback stalls |
| `FrameExecutor::run`, `Scene/gather+frustum cull`, `Scene/upload shared uniforms`, `Pipeline/forward|custom|framegraph`, `Frame/finish + UI composite` | built-in pipeline stages |
| `FrameGraph::compile`, `FrameGraph::execute` and a **dynamic `FG pass: <name>`** zone for every graph pass (`shadow_map`, `opaque_scene`, `ssao`, `bloom_*`, `composite`, …) | dynamic render graph |

Plots (`Engine/frame ms`, `Engine/fps`, `FrameGraph/live passes`,
`FrameGraph/execute ms`) appear in Tracy's plot view, and screenshot captures
emit a Tracy message.

---

## 3. Headless capture with `tracy-capture`

The repository does not build Tracy's own tools, but they are small to
compile from the matching release. A recorded trace can be produced without
the GUI (useful for CI / containers with lavapipe):

```bash
# build the command-line capture tool from tracy-0.14.1/capture
cmake -S tracy-0.14.1/capture -B /tmp/tcbuild -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/tcbuild -j

# 1) start the instrumented app (long enough to connect)
./build-profile/bin/genesis_demo --backend gl --headless --no-ui \
    --scene framegraph --frames 4000 --width 640 --height 400 &

# 2) record 8 seconds
/tmp/tcbuild/tracy-capture -a 127.0.0.1 -o genesis_fg.tracy -f -s 8
```

A successful run prints `Frames / Time span / Zones` and writes a compact
`.tracy` file openable in `tracy-profiler`.

---

## 4. Frame screenshots / sequence capture

Independent of Tracy's own protocol, the engine has a deterministic PNG
capture path that works on every backend, including headless software
rendering:

* **Profiler / Tracy panel** (Windows → Profiler / Tracy): one-shot
  `screenshot_<backend>.png`, or **Capture 30 / 120 frames** into
  `profiler_capture/frame_NNNNN.png`.
* **CLI**:
  ```bash
  genesis_demo --backend vulkan --scene framegraph \
      --record frames/ --record-fps 30      # fixed-step PNG sequence
  genesis_demo --backend gl --screenshot shot.png --frames 6
  ```
  `RenderSystem::renderAndCapture` renders to the row-0-top capture target
  and reads pixels back through the RHI (`readImagePixels`), encoding with the
  engine's built-in zlib PNG writer (no external image dependency).

When profiling a `--record` run with Tracy attached, every saved frame is
also bracketed by the normal frame/pass zones, so frame time spikes can be
correlated with the capture/readback cost.

---

## 5. Runtime UI

* **Windows → FrameGraph / PBR lab**: module toggles (shadows / SSAO / Bloom),
  shadow/AO/bloom/tonemap parameters, live pass table (order, live/culled,
  raster/callback, per-pass CPU record time), resource lifetime / pool-slot
  table and a copyable GraphViz DOT dump.
* **Windows → Profiler / Tracy**: compile-time Tracy status, frame/scene/
  present CPU time, draw/pass/command counts, FrameGraph summary and the PNG
  capture controls above.

The ECS scheduler already records per-system `last_duration_ms` regardless of
Tracy; those values are shown in the Engine/Inspector panels and are what the
Tracy `ECS::<name>` zones visualise on the timeline.
