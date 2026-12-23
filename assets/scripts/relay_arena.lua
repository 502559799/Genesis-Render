-- Only the host (or the local two-player game) runs the match.
local ready, rally, cyanWins, coralWins = 0, 1, 2, 3
local cyan, coral, pulse
local previousRole, vx, vz, delay
local function sync(node) return node:get("MultiplayerSync") end
local function place(node, x, z)
    node.Transform.position = vec3(x, node == pulse and 0.22 or 0.215, z)
end

local function reset()
    place(cyan, -5.52, 0)
    place(coral, 5.52, 0)
    place(pulse, 0, 0)
    sync(cyan).state, sync(coral).state, sync(pulse).state = 0, 0, ready
    vx, vz, delay = 0, 0, 0
end

function start()
    cyan, coral, pulse = world:find("Cyan"), world:find("Coral"), world:find("Pulse")
    previousRole = genesis.net_status().role
    if previousRole ~= "client" then reset() end
end

local function serve()
    local count = sync(cyan).state + sync(coral).state
    vx = count % 2 == 0 and 7.9 or -7.9
    vz = count % 4 < 2 and 3.25 or -3.25
    sync(pulse).state = rally
    place(pulse, 0, 0)
    delay = 0.45
end

local function axis(up, down)
    return (input:key(down) and 1 or 0) - (input:key(up) and 1 or 0)
end

local function move(node, dy, dt)
    local p = node.Transform.position
    place(node, p.x, math.max(-2.7, math.min(2.7, p.z + dy * dt * 8.4)))
end

local function advance(dt)
    if delay > 0 then delay = delay - dt return end
    local p = pulse.Transform.position
    local x, z = p.x + vx * dt, p.z + vz * dt
    if math.abs(z) > 3.35 then
        z = z > 0 and 6.7 - z or -6.7 - z
        vz = -vz
    end
    local side = vx > 0 and 1 or -1
    if p.x * side < 5.14 and x * side >= 5.14 then
        local pad = side == 1 and coral or cyan
        local impact = z - pad.Transform.position.z
        if math.abs(impact) <= 1.04 then
            x = side * 10.28 - x
            vx = -side * math.min(13.5, math.abs(vx) + 0.48)
            vz = impact * 7 + vz * 0.22
        end
    end
    if math.abs(x) >= 6.5 then
        local score = sync(x > 0 and cyan or coral)
        score.state = score.state + 1
        if score.state >= 5 then
            sync(pulse).state = x > 0 and cyanWins or coralWins
            place(pulse, 0, 0)
        else
            serve()
        end
    else
        place(pulse, x, z)
    end
end

function tick(dt)
    local net = genesis.net_status()
    local client, offline = net.role == "client", net.role == "offline"
    local waiting = not offline and (not net.connected or net.age_ms > 250)
    if net.role ~= previousRole and not client then reset() end
    previousRole = net.role
    local left, right = axis("w", "s"), axis("up", "down")
    local _, remote = genesis.net_input(0, client and (left ~= 0 and left or right) or 0, 0)
    local phase = sync(pulse).state
    if not client and not waiting then
        if phase ~= rally and (genesis.ui_clicked("Action") or input:keyPressed("space")) then
            reset()
            serve()
        end
        if sync(pulse).state == rally then
            -- Substep collision tests independently of display and transport rates.
            dt = math.min(dt, 0.08)
            while dt > 0 and sync(pulse).state == rally do
                local step = math.min(dt, 1/120)
                move(cyan, left, step)
                move(coral, offline and right or remote, step)
                advance(step)
                dt = dt - step
            end
        end
    end
    phase = sync(pulse).state
    genesis.ui_text("BlueScore", "CYAN    " .. sync(cyan).state)
    genesis.ui_text("RedScore", sync(coral).state .. "    CORAL")
    genesis.ui_text("Role", offline and "LOCAL" or client and "GUEST  /  CORAL" or "HOST  /  CYAN")
    genesis.ui_text("Link", offline and "TWO PLAYERS" or waiting and "WAITING FOR PEER" or "CONNECTED")
    genesis.ui_text("Controls", offline and "CYAN   W / S        +        CORAL   UP / DOWN" or
        client and "CORAL     W / S   OR   UP / DOWN" or "CYAN     W / S")
    local banner = ""
    if waiting then banner = client and "Looking for host..." or "Waiting for guest..."
    elseif phase == cyanWins then banner = "CYAN WINS"
    elseif phase == coralWins then banner = "CORAL WINS"
    elseif phase == ready and client then banner = "Host serves first" end
    genesis.ui_text("Banner", banner)
    genesis.ui_visible("Action", not client and not waiting and phase ~= rally)
    genesis.ui_text("Action", phase == ready and "SERVE   /   SPACE" or "REPLAY   /   SPACE")
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        local net = genesis.net_status()
        local p = pulse.Transform.position
        return {role = net.role, connected = net.connected, phase = sync(pulse).state,
                cyan = sync(cyan).state, coral = sync(coral).state,
                left = cyan.Transform.position.z, right = coral.Transform.position.z, x = p.x, z = p.z}
    end
}
