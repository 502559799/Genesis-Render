# Genesis-Render Archetype Templates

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
- **Use for**: 3D physics launchers, bowling/knockdown, rolling ball, 3D obstacle/platformer games.
- **Rendering**: PBR 3D scene (`MainCamera`, `Sun`, procedural meshes or `.glb` models, `RigidBody` + `Collider`) + `game_ui` / `CommandBuffer` overlay HUD.
- **Controls**: Keyboard/mouse + `physics:applyImpulse` / `physics:rayCast` / `physics:contactsFor`.
- **Playtest hooks**: `score`, `x`, `jumps`, `best`, `seed`.
