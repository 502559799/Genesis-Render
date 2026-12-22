local elapsed = 0.0
local gate_closed = true
local debug_mesh = true
local beacon_idx = 1
local beacon_spots = {
    {  5.8, 0.55,  4.8 },
    { -5.8, 0.55,  5.2 },
    {  5.5, 0.55, -5.5 },
    {  0.0, 0.55,  5.6 },
}

local function applyGateState()
    local gate = world:find("DynamicGate")
    if gate then
        local tr = gate.Transform
        tr.position = vec3(0.0, gate_closed and 0.85 or -1.4, 0.0)
        if gate:has("NavObstacle") then
            gate:get("NavObstacle").carve = gate_closed
        end
    end
end

local function applyBeaconSpot()
    local b = world:find("TargetBeacon")
    if b then
        local p = beacon_spots[beacon_idx]
        b.Transform.position = vec3(p[1], p[2], p[3])
    end
end

function start(entity_id)
    elapsed = 0.0
    gate_closed = true
    debug_mesh = true
    beacon_idx = 1
    applyGateState()
    applyBeaconSpot()
    genesis.nav_bake()
end

function tick(dt, entity_id)
    dt = math.min(dt, 0.05)
    elapsed = elapsed + dt

    if genesis.ui_clicked("nav_gate") or input:keyPressed("g") then
        gate_closed = not gate_closed
        applyGateState()
    end
    if genesis.ui_clicked("nav_beacon") or input:keyPressed("b") then
        beacon_idx = (beacon_idx % #beacon_spots) + 1
        applyBeaconSpot()
    end
    if genesis.ui_clicked("nav_debug") or input:keyPressed("n") then
        debug_mesh = not debug_mesh
        local nm = world:find("NavMeshVolume")
        if nm and nm:has("NavMesh") then
            nm:get("NavMesh").debug_draw = debug_mesh
        end
    end

    local c_st, c_leaf = genesis.bt_status("Chaser_Gamma")
    local a_st, a_leaf = genesis.bt_status("Guard_Alpha")
    local b_st, b_leaf = genesis.bt_status("Guard_Beta")
    local rem = genesis.nav_remaining("Chaser_Gamma")
    genesis.ui_text("nav_stats", string.format("Gate: %s | Chaser: %s (%.1fm)", gate_closed and "CLOSED" or "OPEN", c_leaf ~= "" and c_leaf or c_st, rem))
    genesis.ui_text("nav_guards", string.format("Alpha: %s | Beta: %s", a_leaf ~= "" and a_leaf or a_st, b_leaf ~= "" and b_leaf or b_st))
end

__GENESIS_PLAYTEST__ = {
    reset = function()
        start(0)
        genesis.bt_reset("Guard_Alpha")
        genesis.bt_reset("Guard_Beta")
        genesis.bt_reset("Chaser_Gamma")
    end,
    setSeed = function(s) math.randomseed(s or 42) end,
    snapshot = function()
        local c_st, c_leaf = genesis.bt_status("Chaser_Gamma")
        local a_st, a_leaf = genesis.bt_status("Guard_Alpha")
        local ch = world:find("Chaser_Gamma")
        local cx, cz = 0.0, 0.0
        if ch then
            local p = ch.Transform.position
            cx, cz = p.x, p.z
        end
        return {
            elapsed = math.floor(elapsed * 100) / 100,
            gate_closed = gate_closed,
            beacon_idx = beacon_idx,
            chaser_bt = c_st,
            chaser_leaf = c_leaf,
            chaser_nav = genesis.nav_status("Chaser_Gamma"),
            chaser_rem = math.floor(genesis.nav_remaining("Chaser_Gamma") * 100) / 100,
            chaser_x = math.floor(cx * 100) / 100,
            chaser_z = math.floor(cz * 100) / 100,
            alpha_leaf = a_leaf,
        }
    end
}
