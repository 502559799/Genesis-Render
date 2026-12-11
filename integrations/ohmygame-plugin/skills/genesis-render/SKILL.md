---
name: genesis-render
description: Author, validate, playtest, and package 2D/3D games targeting the Genesis-Render C++ engine inside OhMyGame.
---

# Genesis-Render Engine Workflow

- Maintain `genesis.project.json` (Schema v1), `.scene.json` (Schema v2), and modular Lua/JS scripts under `scripts/`.
- Use `game_ui:begin()` + `game_ui:button(...)` for menus/HUD and expose `__GENESIS_PLAYTEST__ = { snapshot, reset, setSeed }`.
- Use OhMyGame's Asset Canvas for 2D/3D/audio generation, saving final assets relative to `asset_root` (`textures/`, `models/`, `audio/`).
- Run `genesis_validate` before playtesting with `game_use`, then package with `genesis_pack`.
