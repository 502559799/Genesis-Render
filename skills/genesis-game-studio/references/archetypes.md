# Genesis-Render Archetype Templates

## 0. `2d_platformer`
- **Use for**: Side-scrolling action platformers, metroidvania, coin-rush jump games.
- **Assets & Libs**: Ships `lib/sprite_anim.lua`, `lib/tilemap.lua` (7x7 47-tile blob collision + draw), `lib/juice.lua` (screen shake + floating popups), generated `textures/bg_sky.png`, `textures/hero_sheet.png`, `textures/coin_sheet.png`, `textures/terrain_7x7.png`, and WAV SFX/BGM (`jump`, `coin`, `victory`, `bgm`).
- **Controls**: `A/D` or Arrows to move, `Space/W/Up` to jump.
- **Playtest hooks**: `phase`, `px`, `py`, `score`, `on_ground`, `best`, `seed`.

## 1. `2d_arcade`
- **Use for**: Top-down action, runner, twin-stick shooter, bullet-hell, dodge/collect games.
- **Rendering**: `CommandBuffer` on `after_post` (`drawRect`, `drawTexture`, `drawLine`) + `game_ui` on `overlay` for Title/HUD/GameOver.
- **Controls**: WASD/Arrows + Space/Mouse.
- **Playtest hooks**: `phase`, `px`, `py`, `score`, `best`, `seed`.

## 2. `2d_ui_card`
- **Use for**: Deckbuilders, turn-based card battles, quiz fighters, dialogue/choice games, management UI.
- **Rendering**: Pure `game_ui` (`panel`, `label`, `progressBar`, `button`, `image`) with semantic button IDs (`start`, `card_*`, `retry`).
- **Controls**: Mouse clicks on `game_ui:button` (directly drivable via `click_button` in Playtest).
- **Playtest hooks**: `phase`, `turn`, `player_hp`, `enemy_hp`, `wins`, `seed`.

## 3. `3d_physics_arcade`
- **Use for**: 3D physics launchers, bowling/knockdown, rolling ball, 3D obstacle/platformer games, 3D board games, 3D fighting/action arenas.
- **Scene & Layering**: All persistent world actors (arena/board, props, characters, obstacles, collectibles, lights, camera) MUST be real ECS nodes with PBR materials/meshes/models in `scenes/main.scene.json` (or cleanly spawned/destroyed via `world:create`/`world:destroy`), directly editable in Genesis Editor. Use `CommandBuffer` only for transient FX/guides (`drawLine3D`, hit sparks, popups) and `game_ui` for all menus/HUD.
- **Controls**: Keyboard/mouse + `Transform` / `AnimationPlayer` / `physics:applyImpulse` / `physics:rayCast`.
- **Playtest hooks**: `phase`, `score`, `best`, `seed`, plus archetype-specific actor/turn/round telemetry.
