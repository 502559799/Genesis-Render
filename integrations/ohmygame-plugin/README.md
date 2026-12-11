# OhMyGame Native Plugin for Genesis-Render

This plugin conforms to OhMyGame's `plugin-2.json` contract (`engines.ohmygame-api >= 2.3.0`) and registers `genesis-game` as a native engine project type with full `gameUse` playtest support (`open`, `inspect`, `act`, `capture`, `captureFrame`, `close`) plus `genesis_validate` and `genesis_pack` tools.

## Setup in OhMyGame
1. Point OhMyGame's local plugin loader to `integrations/ohmygame-plugin/`.
2. In **Settings -> Plugins -> Genesis-Render Engine**, set **Genesis-Render Repository Path** to your built checkout containing `build/bin/genesis_player` and choose your preferred backend (`metal`, `gl`, `vulkan`, or `webgpu`).
