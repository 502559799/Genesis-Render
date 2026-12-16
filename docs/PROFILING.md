# Profiling Genesis Render (Tracy 0.14+)

Genesis Render ships with **Tracy v0.14.1** client source vendored under
`src/external/tracy`. The [Editor Profiler](EDITOR.md#pipeline-profiler) and
Tracy share the frame instrumentation in `debug/frame_profile.hpp`. Additional
Tracy-only CPU zones, plots and messages use `debug/profiler.hpp`. The default
build omits `TracyClient.cpp` and still supports Editor capture.

## Shared frame capture

| Editor Record | Tracy connection | What runs |
|---|---|---|
| Off | None | No new frame records or GPU queries. Already submitted samples may finish. |
| On | None | Local history and slow-frame capture. |
| Off | Connected | Tracy consumes the runtime frame. No Editor history is appended. |
| On | Connected | Both consumers share one frame, its pass records and one set of backend timestamps. |

Use `GS_PROFILE_SCOPE(Render)` for a shared stage. For a byte count use
`Profile::Scope timing(GS_PROFILE_SITE(Upload), size)`. For a single call
use `Profile::measure(GS_PROFILE_SITE(Fence), [&] { return wait(); })`.
Each site retains its source location for Tracy. Keep `GS_ZONE_N` and
`GS_ZONE_DYNAMIC` for extra call-tree detail such as ECS systems. Avoid
placing a second zone around a shared scope. Tracy uses its own clock for
native CPU zones. The numeric frame and pass records use the same millisecond
samples as the Editor.

A submitted frame has one zero-based `pass_id` per pass, in recording order.
Match the Editor JSON and Tracy messages by `frame` and `pass_id`. Multiple
passes can share a graph node. The engine's frame index can differ from
Tracy's capture-local ordinal, especially after attaching mid-run.
`Engine/frame ms` spans tick plus host Editor tasks when present.
`Engine/tick interval ms` measures the interval between tick starts.
Only successful submissions produce the shared frame mark.

GPU completions are asynchronous. The recording thread publishes
`Genesis/GPU ms` alongside `Genesis/GPU source frame` when data becomes
available. Use the **Messages** view for `Genesis Frame`, `Genesis GPU`
and `Genesis Pass` rows. The adapter emits durations and does not construct
native Tracy GPU timeline zones. A duration alone cannot place an interval
on an absolute GPU timeline. Missing values appear as `n/a` or
`unavailable`. The adapter retains up to 16 pending frames, drops stale
results across reconnects and never blocks the driver callback thread.
See [backend timing coverage](EDITOR.md#pipeline-profiler).

For a local integration check with the matching Tracy tools, build with
`GENESIS_ENABLE_TRACY=ON` and run from the repository root.

```bash
python3 tools/test_tracy_profile.py --editor build-profile/bin/genesis_editor \
  --tools /path/to/tracy/bin --out /tmp/genesis-tracy-review \
  --backends metal vulkan gl webgpu
```

The test connects to each Editor over loopback, reads the recorded
`.tracy` files using `tracy-csvexport`, checks CPU source locations and
compares retained frame and pass values with JSON. It also runs the first
backend with `--no-profile` to verify independent Tracy capture.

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
any GL/Vulkan symbols in common code. Metal GPU durations come from the shared command buffer and
raster timestamp provider.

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
| `Engine::tick` | engine work through submission, followed by `Editor/tasks` in the Editor |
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
