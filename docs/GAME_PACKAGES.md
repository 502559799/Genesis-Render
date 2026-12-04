# Flappy Bird / Gomoku 动态游戏资产包

两个游戏均已打包为引擎原生 `GENPKG01 / .gpkg` 文件：

- `assets/packages/flappy_bird.gpkg`
- `assets/packages/gomoku.gpkg`

## 动态运行

```bash
# 未显式指定 --scene 时，--package 自动进入 Package 场景并识别内置游戏
./build/bin/genesis_demo --backend gl --package assets/packages/flappy_bird.gpkg
./build/bin/genesis_demo --backend vulkan --package assets/packages/gomoku.gpkg
./build/bin/genesis_demo --backend webgpu --package assets/packages/flappy_bird.gpkg

# 显式形式等价
./build/bin/genesis_demo --scene package --package assets/packages/gomoku.gpkg
```

加载后自动切换到对应的 Flappy Bird 或 Gomoku 可玩场景，输入、AI、碰撞、计分和多后端渲染与内置场景一致。

## 包内容

每个源目录包含：

```text
package.json          名称、genesis.builtin_game、版本、游戏类型、entry
config/game.json     游戏类型与规则配置
README.md            运行说明
```

Flappy Bird 包显式设置 `pipe_speed=234`、`gap_height=176` 等非默认参数；Gomoku 包设置 `ai_delay_seconds=0.05`。测试直接检查这些值已进入实际游戏配置，防止“加载成功但仍运行默认配置”。

这是**声明式内置运行时资产**：玩法和 AI 是引擎内经过测试的 C++ 实现，包选择并配置对应实现。包不是任意原生代码或脚本的执行容器，也不会在加载时编译 C++。

## 运行流程

```text
AssetPackage::loadFromFile
  -> GENPKG01 / 路径 / 压缩 / CRC 校验
  -> GamePackage::loadDescriptor(package.json + config/game.json)
  -> 类型、版本、entry、配置键与数值范围校验
  -> configureFlappyFromPackage / configureGomokuFromPackage
  -> FlappyBirdGame::setConfig / GomokuGame::setConfig
  -> 现有 CommandBuffer / RHI 多后端运行
```

普通 `genesis-gpkg` 场景包仍走原 ECS Scene 加载路径。声明为 `genesis.builtin_game` 但描述或配置非法时，运行会明确报错，不静默使用默认规则。

## 重建与离线验证

```bash
tools/package_games.sh
python3 tools/genesis_pack.py validate assets/packages/flappy_bird.gpkg
python3 tools/genesis_pack.py validate assets/packages/gomoku.gpkg
python3 tools/test_game_packages.py
```

`genesis_pack.py list/extract` 同样支持这些包。离线测试覆盖列表、提取、配置和非法键拒绝；C++ 测试覆盖动态描述映射、AI 延迟、普通场景包兼容和 entry 单字节损坏后的 CRC/解压拒绝。

## 验证

运行 `genesis_tests --filter game_package` 检查对应能力。五条渲染路径、动态包启动及浏览器输入的复测步骤见 [macOS 验收说明](HYBRID_ACCEPTANCE.md)。
