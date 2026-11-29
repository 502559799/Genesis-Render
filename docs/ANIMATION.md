# Animation System

Genesis now has two complementary animation paths:

1. The original **2D sprite-sheet** and **compute vertex-deformation** systems.
2. The backend-neutral **keyframe / AnimationPlayer / AnimationTree / Skeleton /
   root-motion / ragdoll** system described here.

The architectural reference is Godot master
`8f2e46bca3c1cca8f3b759a0eaf67e44082b81a4`, including its clip/track ownership,
weighted playback/fades, tree/state-machine evaluation, skeleton pose flow and
physical-bone lifecycle. Genesis uses an independent, smaller implementation;
this is not a Godot API compatibility layer.

## Runtime entry points

```bash
./build/bin/genesis_demo --backend gl      --scene animation3d --lab animation3d
./build/bin/genesis_demo --backend vulkan  --scene animation3d --frames 120 \
    --fixed-dt 0.0166667 --screenshot /tmp/animation3d_vk.png
./build/bin/genesis_demo --backend webgpu  --scene animation3d
./build/bin/genesis_demo --backend metal   --scene animation3d   # native macOS

# Original regression scene (unchanged feature scope)
./build/bin/genesis_demo --scene animation --lab animation
```

`animation3d` (also reachable via `--scene anim_showcase`) creates two entities
sharing one immutable GLB. Character A uses a state machine (including a `"*"`
any-state death transition) with an additive upper-body clip; character B
evaluates an Idle/Walk/Run `BlendSpace1DNode` driven by a continuous `speed`
parameter. The scene also includes ground collision, dynamic shadows,
skeleton/bounds debug drawing and a full ragdoll profile.

## Clips, tracks and keys

`src/genesis/animation/animation.hpp` defines:

- `AnimationClip`: name, duration, tracks, events and `None / Repeat / PingPong`
  loop modes.
- `AnimationTrack`: node index (`-1` is the entity), channel, target property,
  interpolation and sorted keys.
- Channels: **Position, Rotation, Scale, Value, Method**. Values can be bool,
  integer, float, Vec2/3/4, quaternion, color or string.
- Interpolation: nearest, linear and cubic Hermite. Quaternion interpolation
  chooses the shortest hemisphere and normalizes the result.
- Empty/single-key tracks, nonuniform key times, clamped ends, reverse playback,
  loop seams and event crossing have defined behavior.

`AnimationLibrary` owns shared clips by name. Model instances share clip data,
never playback state or skinned output vertices.

### Player

`AnimationPlayer` supports:

- play, backwards play, pause/resume, stop, seek and speed;
- weighted crossfades, queued playback and normalized rest-pose fallback;
- started/finished/changed/custom-event callbacks with reentrancy protection;
- Blend2 and additive pose composition through the tree;
- root-motion position/rotation extraction, accumulated across loop seams.

Value properties use paths such as `Transform.position`. Method events use
`Component.method`, resolved through the existing RTTI registry.

### AnimationTree and state machine

Available nodes are `ClipNode`, `Blend2Node`, `Add2Node`, `BlendSpace1DNode`
(1D parameter-driven blend space sorted by point position and serialized as
`"blend_space_1d"`) and `StateMachineNode`. `AnimationTrack::computeAutoTangents()`
computes smooth Catmull-Rom Hermite tangents for numeric/vector tracks. An Add2
clip uses an explicit reference pose. A state machine provides:

- immediate, synchronized and at-end transitions;
- crossfade duration, priority, reset, boolean conditions/triggers, float
  comparison expressions (such as `"speed >= 0.5"`, `"!grounded"`), and `"*"`
  any-state wildcard transitions;
- `start()`, `travel()` shortest-path routing and bounded same-frame transitions;
- current/previous state and transition-weight inspection for tools.

A tree evaluates against an `AnimationLibrary` without mutating an
`AnimationPlayer`. In the ECS integration, the active state-machine clip also
drives player root-motion/event tracking.

## glTF skins and clips

`ModelData` now retains:

- node parent, explicit local TRS and node/skin association;
- `SkinData::joints`, inverse-bind matrices and skeleton root;
- shared `AnimationClip` resources.

The cgltf importer reads STEP, LINEAR and CUBICSPLINE channels. glTF cubic
in/value/out triplets retain their per-second tangents; quaternion values are
normalized but derivative tangents are not. Invalid joints, matrices, sampler
sizes and non-finite keys are diagnosed. Morph-weight tracks are explicitly
reported as unsupported.

`assets/models/genesis_humanoid.glb` is original, reproducible content generated
without external tools:

```bash
python3 scripts/gen_skeletal_asset.py
# 16 joints, real JOINTS_0/WEIGHTS_0 attributes, Idle/Walk/Run/Wave/Death
```

## Portable CPU skinning

`SkeletonSystem` runs at order **120**, after transforms and before rendering.
For each entity it evaluates model-space joint globals, then computes:

```text
jointPalette[j] = jointGlobal[j] * inverseBind[j]
```

CPU skinning uses the existing 88-byte `Vertex` layout. Positions, normals and
tangents are weighted and normalized; tangent handedness is retained. Weights
are normalized, while zero-weight or invalid-joint vertices keep their bind
pose. Skinned bounds are recomputed from actual positions.

No compute shader, storage buffer or new descriptor ABI is required. The same
implementation therefore runs on OpenGL, Vulkan, Metal and WebGPU, including
Apple OpenGL 4.1. The transient renderer uploads each independent mesh stream
through the frame allocator. Main meshes, custom `drawScene`, and shadow draws
select the same stream. Two entities never mutate the shared `ModelData` or a
shared `GpuMesh` output buffer. The original compute vertex-animation path also
uses per-entity buffer binding.

This favors portability and correctness. It is not a claim that CPU skinning is
faster than a future optional GPU-palette implementation; profile large crowds
before choosing an optimization.

## Ragdoll

`RagdollComponent` stores bone bodies, nearest physical parents, body offsets,
collider shapes, masses and whole/subtree selection. The bundled humanoid gets
box/capsule/sphere bodies and body-local ball-socket constraints with swing and
twist limits.

Physics bodies are **unparented world-space entities**. At order 93 activation
captures animated transforms; order 95 runs the fixed-step solver; order 96
converts body poses back into skeleton locals:

```text
boneGlobal = inverse(entityWorld) * bodyWorld * inverse(bodyOffset)
boneLocal  = inverse(currentParentGlobal) * boneGlobal
```

Ragdoll self-collision is filtered through collision groups/masks while world
collision remains enabled. Impulses, non-finite-pose rejection, repeated
activation/deactivation and a timed blend back to animation are supported.

## Frame order

```text
50  Lua / 51 JavaScript
90  camera controller
92  clip/player/tree sampling + root motion + legacy sprite/compute animation
93  ragdoll activation / world-space body setup
95  fixed-step physics
96  physical-bone to skeleton readback and animation recovery
100 TransformSystem
120 SkeletonSystem: joint globals, palettes, CPU skinning and bounds
130 ParticleSystem
200 RenderSystem: gather, transient upload, shadow/transparent/present
```

## Editor and persistence

Open **Windows → Animation3D / Skeleton / Ragdoll** to access:

- clip selection, transport, timeline seek, speed and crossfade;
- track/channel/target selection, interpolation, add/delete/move keys and value editing;
- Blend2/Add2 weights, state travel, Wave/Death triggers and live transition state;
- bone hierarchy/local TRS and bone/bounds debug drawing;
- whole-skeleton or right-arm ragdoll, limits, impulse and recovery;
- versioned clip and tree JSON save/load.

`animation_io.hpp` exposes the same persistence API to tools and tests. Runtime
playback state is not serialized as resource data.

## Validation

- `tests/test_animation_runtime.cpp`: interpolation, loops, reverse/event
  behavior, fades, callback reentrancy, root motion, additive/state machine and JSON.
- `tests/test_animation_skeleton.cpp`: identity/weighted skinning, glTF import,
  independent instances, sweep/joints and ragdoll lifecycle.
- `tests/test_animation_particles_gpu.cpp`: shared-model rendering, dynamic
  shadows and offscreen capture on each available backend.
- `--selftest` exercises both the panels and their runtime action methods.

Metal requires native macOS execution (`scripts/verify_macos.sh`). A Linux build
reports Metal as unavailable; that is not a native Metal pass.

## Original sprite / compute animation

`SpriteAnimationComponent` still advances sprite-sheet UV frames and records
textured quads through the existing batch path. `VertexAnimationComponent`
still creates a compute-written output buffer, dispatches `anim/vertex_anim.comp`
and records the compute-to-vertex barrier. OpenGL requires 4.3+ for compute;
Vulkan and Metal provide their native compute implementations. These paths and
`--scene animation` remain regression coverage, now with per-entity output
buffer binding instead of shared-mesh mutation.

## Current boundaries

The selected scope does not include IK, retargeting, morph targets, every Godot
BlendSpace/transition type, GPU skinning, or a drag-and-drop visual graph editor.
The supplied editor changes actual tracks/graph data and saves JSON; it is not a
claim of complete Godot editor parity.
