# Ion Overpass

[工程入口](../games/ion_overpass/genesis.project.json) · [可编辑场景](../games/ion_overpass/scenes/main.scene.json) · [玩法脚本](../games/ion_overpass/scripts/main.lua)

在雨夜高架上穿行，尽量跑得更远。高速时需要提前换道，近距离超车可以连续补充增压能量。参考了 [OpenGame 示例的题材与通用玩法](https://github.com/nexu-io/opengame/tree/bdf0223d51e1d0d638d6c5bc006db1a19e6a5b21/templates/games/neon-drift)，本项目的场景、车辆、界面、音乐、音效和脚本独立制作。

![原生 Player 增压行驶实拍](../games/ion_overpass/.studio/preview.png)

## Mac 上试玩

在仓库根目录执行。已配置好构建目录时可跳过第一行。游戏本身不需要 Python、模型服务或网络。

```bash
cmake -S . -B build -DGENESIS_BUILD_EDITOR=ON -DGENESIS_BUILD_TOOLS=ON -DGENESIS_BUILD_TESTS=ON
cmake --build build --target GenesisEditor GenesisPlayer -j 6
./build/bin/genesis_editor --backend metal --workspace center
```

点 `Game Center → Ion Overpass → Preview`，在 `Game` 视口点击 `START RUN`。如果没有卡片，点 `Refresh`，或在 `Folders` 扫描仓库的 `games/` 目录。也可以直接运行以下任一命令：

```bash
./build/bin/genesis_editor --backend metal --scene "$PWD/games/ion_overpass/scenes/main.scene.json" --workspace game
./build/bin/genesis_player --project games/ion_overpass --backend metal
```

- 空格或 Enter 开始、继续或重试。车辆自动前进，A/D 或左右方向键转向；也可在 HUD 以下按住画面左半边或右半边，或使用左下角两个方向按钮。
- 按住 W、上方向键、空格或右下角 `BOOST` 增压。松开自然回能，擦肩超车触发 `CLOSE CALL`，3.8 秒内能连击，最多 5 倍。耗空后需恢复到 32% 才能继续增压。
- P 或 Esc 暂停与恢复，M 切换声音，R 重开。碰撞时结算行驶米数。碰撞或按 R 时更新最高纪录，静音偏好在切换时保存。源工程的存档在 `.genesis_save/ion_overpass.json`；独立包使用自己的存储目录，不会继承工程的纪录。

## 如何核验与修改

1. 标题画面检查白色车身、深色玻璃、青色排气口和红色尾灯。起跑后追车镜头回正。保持中线不转向会撞车；重试后先从侧面绕过中间车辆，确认可以超车、增压、回能并继续跑。暂停时里程、车流和音频应同时停止。
2. 在 `3D` 查看 `Pilot`、`Traffic0`–`Traffic6`、追车相机 `Pursuit` 及 `Span0`–`Span6` 下的灯柱、反光标、楼宇和桥拱。模型默认使用 GLB 各子网格的原始材质；只有显式点击 `Override all slots` 才会将一个可编辑材质覆盖到整车。该操作可以撤销。
3. `Continue editing` 打开的是仓库里的源工程。建议先复制工程，在未起跑时编辑、保存和导出。Editor 的场景导出会序列化当前世界，行驶中导出可能把当时的交通位置当成下一次的起点。下方 CLI 则直接打包磁盘上的工程。
4. 在标题画面点 `Export .gpkg`，用下方 Player 命令将包路径换为刚导出的文件，核对模型、驾驶、暂停、碰撞和声音。Editor 导出当前场景及其依赖；要分发完整工程包，使用 CLI。

```bash
python3 -B tools/genesis_cli.py validate games/ion_overpass
python3 -B tools/genesis_cli.py pack games/ion_overpass -o build/ion-overpass.gpkg
./build/bin/genesis_player --package build/ion-overpass.gpkg --backend metal --width 1280 --height 720
```

## 运行时分工

- [场景](../games/ion_overpass/scenes/main.scene.json)使用常规 ECS、GLB、PBR 材质、相机与灯光。主车是无重力动态刚体，七辆交通车是运动学刚体。Lua 控制街机驾驶的速度与位姿，`physics:contactsFor` 读取引擎碰撞触发器的实际接触，决定本局是否结束。擦肩的横向距离只用于奖励。
- [race.lua](../games/ion_overpass/scripts/lib/race.lua) 管理横向惯性、速度、蓄能、连击和带种子的车流。主车纵向保持在原点，交通车与七组 32 米长的桥段循环使用，按行驶距离滚动路面 UV。近处有立体几何，远处城市与日蚀使用世界空间背景贴图，湿路和尾灯光晕使用美术纹理，并非实时反射。
- [main.lua](../games/ion_overpass/scripts/main.lua) 负责状态切换、物理接触、镜头、存档、音频及场景同步。`AudioStreamPlayer` 播放配乐、随车速变调的引擎声和三种单次音效。`CommandBuffer` 只绘制雨丝和增压尾焰。[instruments.lua](../games/ion_overpass/scripts/lib/instruments.lua) 使用原生 GameUI 和 Input，按视口缩放布局。封面仅供 Game Center 使用。

## 自动回归与离线素材

需要 Python 3.10+、Pillow、NumPy 和已构建的 Editor、Player。测试在临时工程中输入按键和点击，检查声部、暂停、碰撞、最高纪录、近距离超车、车流回收，并比较工程、CLI 包和 Editor 包的驾驶状态与两帧截图。`dummy` 只验证音频运行状态，试听请用上面的正常启动命令。

```bash
cmake --build build --target GenesisEditorTests GenesisGameLibraryTests -j 6
SDL_AUDIODRIVER=dummy ./build/bin/genesis_editor_tests
ctest --test-dir build --output-on-failure -R '^genesis_game_library_tests$'
GENESIS_STUDIO_GPU=metal SDL_AUDIODRIVER=dummy python3 -B tools/test_ion_overpass.py -v
```

将 `metal` 换成已构建的 `gl`、`vulkan` 或 `webgpu` 可在相应原生后端复验。双帧对照比较的是**同一后端**的工程与包，并不要求不同后端像素完全相同。

模型、贴图、音频都已随工程提供。[vehicles.py](../tools/ion_overpass/vehicles.py)、[city.py](../tools/ion_overpass/city.py)、[sound.py](../tools/ion_overpass/sound.py) 只用于离线重建各自的资产。`city.py --scene` **会覆盖** `scenes/main.scene.json`，手工调整关卡后不要直接运行。
