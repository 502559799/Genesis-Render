# P4-5 多人同步与双人对战

本轮提供一个主机、一个客户端的桌面联机能力。主机负责模拟、碰撞、计分和胜负，客户端发送控制输入并显示主机的结果。默认离线，场景和 Lua 都不能自动创建连接。

## 在 Editor 试玩

1. 从仓库根目录启动 `./build/bin/genesis_editor --assets assets --backend metal`。打开 **Scene → Load Template: Relay Arena Multiplayer (P4-5)**。Editor 自动切到 Game，选中左侧球拍 Cyan。右侧 Inspector 向下滚动可查看 MultiplayerSync。
2. 先离线试一局。点击 **SERVE** 或按空格发球。青色球拍用 W / S，橙红色球拍用方向键上下。先到 5 分的一方获胜，点击 **REPLAY** 或按空格重开。
3. 联机时在 Game 视口上方打开 **Multiplayer**，保留 `127.0.0.1` 和 `27845`，点 **Host**。切到主机模式会开始一场新比赛。主机显示等待，直到收到有效的客户端输入。
4. 在同一台电脑从仓库根目录执行下面的命令，启动第二个独立窗口。也可以在第二个 Editor 打开相同模板，选 **Join**。

```sh
./build/bin/genesis_player --assets assets --scene assets/scenes/relay_arena.scene.json --net-join 127.0.0.1:27845
```

5. 两端显示 **CONNECTED** 后回到主机发球。主机用 W / S 控制 Cyan，客户端用 W / S 或方向键上下控制 Coral。客户端不能发球或重置主机。同机双开只有前台窗口接收键盘，用切换焦点验证两端输入。两人同时对战可用两台电脑或离线共用键盘。
6. 局域网测试时，两端都填主机的局域网 IPv4，使用相同 UDP 端口。主机绑定该网卡，客户端指向该地址。仅在可信网络上使用，两端需加载同一版本的游戏。
7. 关闭客户端，主机应暂停并保留当前比分。重新运行客户端，接上后从主机的球位继续。点 **Disconnect**、离开 Game、暂停引擎模拟或替换场景会关闭本地会话。主机退出后没有主机迁移，新主机从新局开始。

也可以完全通过 Player 验收。先导出游戏包，再分别在两个终端运行 Host 和 Join。

```sh
./build/bin/genesis_editor --assets assets --workspace game --scene assets/scenes/relay_arena.scene.json --export-package /tmp/RelayArena.gpkg --frames 2
./build/bin/genesis_player --package /tmp/RelayArena.gpkg --net-host 127.0.0.1:27845
./build/bin/genesis_player --package /tmp/RelayArena.gpkg --net-join 127.0.0.1:27845
```

联机 Player 各自使用独立的临时解包目录，正常关闭会话时清理。两端同时加载同名游戏包时，另一端的文件仍可供按需加载。离线 Player 保留原有的按包名缓存方式。

## 如何在自己的游戏使用

给需要同步的节点通过 **Add Component → Multiplayer → MultiplayerSync** 添加组件。场景使用已有的 Transform、网格、材质、相机、灯光和原生 UI。普通布景与 HUD 不用挂同步组件。参考 [Relay Arena 场景](../assets/scenes/relay_arena.scene.json) 和 [Lua 规则](../assets/scripts/relay_arena.lua)。

```json
{
  "name": "Cyan",
  "transform": {"position": [-5.52, 0.215, 0]},
  "components": {"multiplayer_sync": {"network_id": 1, "smooth_ms": 30}}
}
```

| 字段 | 作用 |
|---|---|
| Network ID | 整数 1 到 65535，在场景内唯一。新增时自动选空闲 ID。两端按 ID 匹配，允许本地 ECS 实体编号、创建顺序不同。复制节点后检查 ID。 |
| Smoothing | 客户端位置与旋转的指数平滑时间常数，0 到 500 毫秒，默认 40。0 立即对齐。值越大显示越平滑，跟随延迟也越高。首次收到快照直接对齐。 |
| State | 运行时有符号 32 位整数，收到快照时立即更新。示例给两个球拍保存分数，给球保存对局阶段。场景和组件快照只序列化 ID 和平滑时间。 |

`genesis.net_status()` 返回 `role`、`connected`、`age_ms`、`sent`、`received`、`rejected`。角色为 `offline`、`host` 或 `client`。每帧调用 `genesis.net_input(x, y, buttons)`，客户端提交两个范围为 -1 到 1 的轴和 16 位按钮掩码，主机得到远端的三个值。未连接时远端输入为零。发送持续按下的状态，网络会合并帧，单帧按键没有可靠送达保证。

```lua
local net = genesis.net_status()
local axis = (input:key("s") and 1 or 0) - (input:key("w") and 1 or 0)
local _, guestY = genesis.net_input(0, axis, 0)
local score = world:find("Cyan"):get("MultiplayerSync")
-- 客户端读取 score.state 刷新 HUD。主机在游戏逻辑中使用 guestY 控制客方。
if net.role == "client" then return end
if net.role == "host" and (not net.connected or net.age_ms > 250) then return end
```

在客户端避免让脚本、动画或物理再次写入已同步的 Transform。引擎在场景更新前接收，在模拟完成后发布主机快照。位置和四元数都是相对于父节点的本地值，父级层次和缩放需由两端保持一致。

## 排查与边界

- Game 上方的 TX / RX 表示成功发送和接受的包数。ms 是距上次有效收包的时间，不能用作往返延迟。打开 Multiplayer 查看本地端口、同步节点数和拒收数。客户端一直等待时检查主机面板、地址、端口、场景版本和防火墙。
- 每局支持 1 到 32 个预先存在的同步节点。握手比较按 ID 排序的同步节点 ID 和名称。该检查不覆盖脚本和材质。修改同步节点集合、名称或 ID 会结束当前连接，需要重新建立。
- 传输使用非阻塞 UDP，目标约 30 Hz，每帧最多处理 32 个包。每个完整快照含 24 字节头和每节点 36 字节数据，3 节点为 132 字节，32 节点为 1176 字节，均不含 IP 和 UDP 头。离线不创建网络线程或套接字。
- 超过 250 毫秒无输入包，主机将远端输入归零，示例暂停比赛。3 秒未收到有效包则重置握手并自动重试。主动离开会尽力通知对端。序号、会话标识和来源校验用于过滤旧包和异常数据。
- 当前 UDP 实现在 macOS 与 Linux 桌面启用。Web 和移动端可用离线逻辑，未接入该传输。桌面 WebGPU 是渲染后端，不能据此判断浏览器支持 UDP。
- 没有公网认证、加密、中继、NAT 穿透、房间匹配、动态生成同步、回滚预测或通用 RPC。仅适用于可信本机与局域网。

## 自动验证

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisEditorTests GenesisTests -j 6
python3 tools/genesis_cli.py validate assets/scenes/relay_arena.scene.json --json
python3 -m unittest discover -s tools -p 'test_studio_component_schema.py'
./build/bin/genesis_editor_tests
./build/bin/genesis_tests --filter Multiplayer
./build/bin/genesis_tests --all-backends --filter package
python3 tools/playtest_multiplayer.py --backend metal --package /tmp/RelayArena.gpkg --captures /tmp/relay-metal
```

最后一项用真实的两个 Player 进程在本机回环上握手，点击发球，验证反向输入、球位、断线暂停、重新加入、比分、胜负和重开，随后检查私有解包目录已释放。去掉 `--package` 可直接测试源场景。可将 `metal` 换成已构建的 `gl`、`vulkan` 或 `webgpu`。这里的四后端验证使用同一台 Mac，Linux 和跨机器网络仍需单独实测。
