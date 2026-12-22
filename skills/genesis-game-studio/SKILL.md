---
name: genesis-game-studio
description: End-to-end AI game production workflow for the Genesis-Render C++ engine (archetype scaffolding, GDD, modular Lua/JS scripting, Seed Debug Protocol validation, 4-backend headless playtesting, and .gpkg packaging).
---

# Genesis Game Studio Skill

Follow this deterministic 5-phase pipeline when creating or iterating on a game for **Genesis-Render**:

## Phase 1: Classify & Scaffold
1. Choose the closest physics/interaction archetype (see `references/archetypes.md`):
   - `2d_platformer`: Side-view gravity platformer with 47-tile blob tilemap, sprite animation, coins/enemies, SFX/BGM.
   - `2d_top_down`: Top-down movement, survival, wave dodging and bullet-hell.
   - `2d_arcade`: 2D action, item collection and runner.
   - `2d_ui_card`: Card battle, turn-based RPG, quiz, strategy, visual novel.
   - `3d_physics_arcade`: 3D rigid-body physics, launcher, platformer, sandbox.
2. Call `genesis_init_project(dir, name, archetype, lang="lua")` (use `"lua"` for full Desktop + WebGPU parity; `"js"` when targeting V8 desktop builds).
3. Call `genesis_get_api_schema(out_dir=...)` for script types and `genesis_get_scene_schema` for serialized component keys, fields and UI events (or use the schemas supplied by Studio). **Never invent engine API names.**

## Phase 2: Compact GDD
Write `GAME_DESIGN.md` inside the project with:
- Core loop, controls, win/loss/retry conditions.
- Scene list (`genesis.project.json` -> `scenes`).
- Asset manifest (textures, models, audio relative to `asset_root`).
- Named UI controls, stable IDs, reusable prefabs and Lua bindings (`scripts/main.lua` + `scripts/lib/*.lua`).
- `__GENESIS_PLAYTEST__` snapshot fields to verify gameplay state.

## Phase 3: Implement Modular Gameplay
### Asset & Scene Layering Specification (Mandatory Boundary)
Follow this 4-layer architecture so every game stays Editor-inspectable, lightweight, and 4-backend deterministic:
1. **Persistent Named World Objects -> Real ECS Nodes + Components (`.scene.json`)**:
   - All 3D stages, props, lights, cameras, rigged `.glb` characters (`Skeleton` + `AnimationPlayer`), procedural PBR meshes, `RigidBody`/`Collider`, and named interactive actors (e.g., board, stones, pipes, player, bowls) MUST be real ECS entities in `scenes/*.scene.json` (or spawned via `world:create` + `setMesh/setMaterial` and cleaned up on `reset()`), so Genesis Editor can directly inspect, select, and edit them in the scene hierarchy.
   - For 2D archetypes (`2d_platformer`, `2d_top_down`, `2d_arcade`), keeping `MainCamera` + `GameController` is permitted for ultra-lightweight 2D tilemaps/sprites; when Editor-editable 2D staging is desired, mount `SpriteAnimation` / `Text` components on named scene nodes.
   - `components.sprite` with `screen_space:true`: `size` is a scalar width in logical pixels. Height follows the aspect of **one frame**. `screen_position` is the top-left (`[x,y,0]` / `vec3(x,y,0)`), not a center or a feet anchor. Use `columns=rows=frame_count=1` for a static image. `playing=false` freezes the frame; `visible=false` hides it. Check the source facing before applying `flip_h`. Layer the background below actors with `z_index`, then `after_post` effects, then GameUI.
   - In Studio asset plans give sprites a `role`: `actor` (default), `target`, `effect` (transient), or `variant` (alternate pose or later level). For multiple new GLBs declare each model's `parts` with unique ownership before generation. Keep interactive objects separate, align the primary instance with its named translation-only parent pivot, and reuse the same pivot for collisions, scoring and FX. Never assume the front direction of an unknown mesh.
   - For rigged 3D characters with multiple animation clips, attach `components.animation_tree` pointing to a reusable `animations/*.animgraph.json` (StateMachine with nested BlendSpace1D/2D, layered bone masks, and `clip_events`) and drive parameters, triggers, transitions and gameplay events from Lua via `genesis.anim_set_float` / `anim_set_bool` / `anim_trigger` / `anim_travel` / `anim_state` / `anim_event` / `anim_load_graph`.
   - For 3D AI navigation and NPC decision logic, use `components.nav_mesh` (2.5D NavMesh baking), `components.nav_obstacle` (dynamic box/cylinder carving), `components.nav_agent` (A* pathing + crowd avoidance + automatic `AnimationTree` speed sync), and `components.behavior_tree` referencing reusable `ai/*.bt.json` trees driven via `genesis.nav_*` / `genesis.bt_*`.
   - For audio mixing and 3D spatial acoustics, author reusable `audio/*.bus.json` layouts (Bus DAG, 17 DSP effects, sidechain auto-ducking, and Mix Snapshots) referenced via top-level `audio.bus_layout`, use `components.audio_player_3d` (distance attenuation, directional cone, Doppler, acoustic occlusion) and `components.audio_reverb_zone` (Sphere/Box reverb zones with smooth blend), and control mixing from Lua via `genesis.audio_*`.
2. **3D VFX & Trails vs. High-Frequency Transient FX**:
   - For editable 3D explosions, fire, smoke, magic/skill AoE rings, hit sparks, and weapon/projectile ribbon trails, prefer native `components.particle_emitter` (built-in textures `builtin:soft|spark|ring|smoke|star`, presets `explosion|fire|smoke|sparks|magic|trail|skill_nova|hit_impact`, stretched/horizontal billboards, flipbooks, particle trails, sub-emitters) and `components.trail_renderer`, or reusable `vfx/*.vfx.json` assets driven from Lua via `genesis.spawn_vfx` / `vfx_play` / `vfx_burst` / `vfx_stop` / `vfx_finished`.
   - Ephemeral/high-count 2D objects (bullet curtains, floating damage/score popups, selection rings, 3D aiming guide lines) stay in Lua pools rendered via a single pre-created `CommandBuffer` (`after_post` or `after_transparent`), never polluting the Editor scene tree.
3. **Persistent menus, HUD and controls -> editable scene nodes**:
   - Prefer `components.ui_layout` and `components.ui_widget` on named entities for title, pause, results, HUD, labels, images, progress bars and action buttons. Anchor and style in the scene, group reusable panels into `prefabs/*.prefab.json`. Give interactive controls unique stable IDs for `click_button`. Hide inactive panels, do not rebuild them every frame.
   - Lua responds to `genesis.ui_clicked("start")`, `genesis.ui_changed(...)` and updates data with `genesis.ui_text`, `ui_value`, `ui_visible`. Do not reassign authored layout and style every tick. The CLI seed is an example of gameplay, not a requirement to keep its immediate HUD.
   - Use `game_ui` only for unsupported transient interactions (e.g. joystick) or gameplay imagery. Preserve existing script UI on incremental edits unless migration is approved. Never render the same control twice.
4. **Gameplay Logic & Playtest Probe -> Modular Lua (`scripts/main.lua` + `scripts/lib/*.lua`)**:
   - Keep Lua 5.4 modules sandboxed under `scripts/lib/*.lua`, drive ECS transforms/components cleanly, accumulate deterministic `dt` (never wall-clock `engine.time` for reset-sensitive visuals), and expose `__GENESIS_PLAYTEST__ = { snapshot, reset, setSeed }`.

- **Never ship plain colored rectangles when real art & audio fit**:
  - Call `genesis_generate_image` (`kind="sprite"|"background"|"tileset_3x3"`, `frames=N`, `remove_bg=true`) for 2D sprites/backgrounds/tilesets, or `genesis_process_spritesheet` (`remove_bg`/`grid_split`/`video_to_sheet`). Pass `provider="external"` when a local external image provider is configured in `~/.config/genesis-render/providers.local.json`.
  - Call `genesis_generate_tilemap` (3x3 -> 7x7 47-tile blob + ASCII map) for 2D platformer/top-down levels.
  - Call `genesis_generate_audio` for SFX presets (`jump`, `coin`, `laser`, `hit`, `explosion`, `victory`, etc.) and looping ABC-notation BGM.
  - For 3D games, call `genesis_generate_3d_asset(prompt=..., out_glb=..., project_dir=...)` to generate real 2K PBR GLB models via any configured external 3D provider (`~/.config/genesis-render/providers.local.json` or `GENESIS_3D_API_URL`), or `genesis_search_assets(media_type="model", copy_to_project=...)` to reuse built-in GLBs.
- Keep helpers in `scripts/lib/*.lua` (`sprite_anim`, `tilemap`, `juice`, `math_util`) and load them via sandboxed `require("lib.xxx")`.
- Verify planned widget IDs and kinds in the Player's `scene_ui` at open and inspect actual visible `ui_widgets` during both project and package replay.
- Always expose `__GENESIS_PLAYTEST__ = { snapshot = ..., reset = ..., setSeed = ... }`.
- Use `storage:set/get/flush` for high scores or save progression.
- Use `engine:loadScene("scenes/...", true)` for safe deferred scene transitions.

## Phase 4: Proactive Static Validation (Seed Debug Protocol)
1. Run `genesis_debug_protocol(action="proactive", project_dir=project_dir)` (or `genesis_validate_project`) before launching the engine.
2. Fix every `[UNKNOWN_API]`, `[ASSET_MISSING]`, `[REQUIRE_MISSING]`, `[SCENE_SCHEMA]`, and `NO_UNBOUNDED_CB_IN_TICK` error until `ok == true` and `errors == []`.
3. Whenever you diagnose and resolve a recurring runtime/build bug, record it with `genesis_debug_protocol(action="record", ...)` so the protocol promotes recurring failures into reusable rules.
4. Consult `references/debug_protocol.md` for common Genesis-Render invariants.

## Phase 5: Headless Playtest, Genesis-Bench & Multi-Platform Publishing
1. Call `genesis_playtest_open(project=project_dir, backend="metal", headless=true)`.
2. Verify `script_errors == []` and inspect `ui_widgets` + `snapshot`.
3. Drive real gameplay with `genesis_playtest_act`: click the Start button (`{"type":"click_button","id":"start"}`), send keyboard/mouse inputs, verify `snapshot` state changes (movement, score, damage, win/loss/retry).
4. Inspect `screen_sprites` and GameUI image UVs/tints. Call `genesis_playtest_capture` on Title and active gameplay frames; confirm actors, environment and HUD appear together in the PNG. End test actions during play with each generated actor and target, plus one planned background, clearly visible for at least 100 ms. Compare both samples against standalone package replay with the same seed, timestep and inputs. State changes, asset paths and a nonblank HUD alone do not prove the gameplay is visible.
5. Close the session (`genesis_playtest_close`) and run `genesis_bench_evaluate(target=project_dir, all_backends=true)` to confirm Playability Score >= 85 and 4-backend (OpenGL/Vulkan/Metal/WebGPU) parity.
6. Package with `genesis_pack_gpkg` for desktop/Editor, and publish zero-recompile browser builds via `genesis_export_web(target=project_dir, out_dir=...)`.
