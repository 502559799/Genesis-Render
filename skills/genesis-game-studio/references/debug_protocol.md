# Genesis-Render Seed Debug Protocol

## Proactive Pre-Run Checklist
- Run `python3 tools/genesis_cli.py validate <project_dir>` (or MCP `genesis_validate_project`) before playtesting.
- Verify every asset path in `.scene.json` and scripts exists under `asset_root` (no absolute host paths).
- Verify every `require("...")` module lives under `scripts/` and uses no `..` traversal.
- Verify all global member accesses (`engine`, `world`, `renderer`, `physics`, `audio`, `input`, `storage`, `game_ui`) match `api_schema.json`.

## Engine Runtime Invariants
1. **Physics first-frame sync**: `ScriptSystem` (order 50) runs before `PhysicsSystem` (order 95). Call `physics:rayCast` / `physics:sweepSphere` inside `tick()` (frame >= 2), not inside `start()`.
2. **Deferred scene switching**: `engine:loadScene(path, true)` applies safely before the next tick's `world.update()`. Do not assume the new scene's entities exist on the same frame `loadScene` is called.
3. **GameUI lifecycle**: Call `game_ui:begin()` once at the top of `tick()` before drawing panels/buttons/labels. Never mix multiple scripts calling `game_ui:begin()` in the same frame; designate one HUD/UI controller script.
4. **Top-left 2D coordinates**: `CommandBuffer` 2D methods and `game_ui` both use top-left pixel coordinates `(0, 0)` to `(renderer.width, renderer.height)` across OpenGL, Vulkan, Metal, and WebGPU.
5. **Cross-platform scripting**: Use Lua 5.4 (`script_language: "lua"`) for guaranteed Desktop + WebGPU parity.
