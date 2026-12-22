local elapsed = 0.0
local wall_up = true
local show_gizmos = true
local snap_idx = 1
local snapshots = { "Default", "ConcertHall", "MuffledPause", "DialogueFocus" }
local ping_count = 0

local function applyWallState()
    local wall = world:find("AcousticWall")
    if wall then
        wall.Transform.position = vec3(0.0, wall_up and 1.45 or -2.2, 0.2)
    end
end

local function applyGizmoState()
    local beacon = world:find("OrbitingBeacon")
    if beacon and beacon:has("AudioStreamPlayer3D") then
        beacon:get("AudioStreamPlayer3D").debug_draw = show_gizmos
    end
    local zone = world:find("HallReverbZone")
    if zone and zone:has("AudioReverbZone") then
        zone:get("AudioReverbZone").debug_draw = show_gizmos
    end
end

function start(entity_id)
    elapsed = 0.0
    wall_up = true
    show_gizmos = true
    snap_idx = 1
    ping_count = 0
    applyWallState()
    applyGizmoState()
    genesis.audio_apply_snapshot(snapshots[snap_idx], 0.0)
end

function tick(dt, entity_id)
    dt = math.min(dt, 0.05)
    elapsed = elapsed + dt

    if genesis.ui_clicked("aud_wall") or input:keyPressed("w") then
        wall_up = not wall_up
        applyWallState()
    end
    if genesis.ui_clicked("aud_snap") or input:keyPressed("m") then
        snap_idx = (snap_idx % #snapshots) + 1
        genesis.audio_apply_snapshot(snapshots[snap_idx], 0.45)
    end
    if genesis.ui_clicked("aud_duck") or input:keyPressed("d") then
        ping_count = ping_count + 1
        genesis.audio_play_3d("audio/ui_blip.wav", 0.0, 1.5, 2.5, 2.0, "SFX", 1.0, false)
    end
    if genesis.ui_clicked("aud_gizmo") or input:keyPressed("g") then
        show_gizmos = not show_gizmos
        applyGizmoState()
    end

    -- Orbit the 3D sound beacon around the stage so it alternates between clear LOS
    -- and occluded behind AcousticWall, while sweeping through HallReverbZone.
    local beacon = world:find("OrbitingBeacon")
    if beacon then
        local ang = -2.25 + elapsed * 0.55
        local bx = math.cos(ang) * 4.4
        local bz = -0.8 + math.sin(ang) * 2.8
        local by = 1.65 + math.sin(elapsed * 2.2) * 0.25
        beacon.Transform.position = vec3(bx, by, bz)
        local yaw_deg = math.deg(math.atan(math.cos(ang), -math.sin(ang)))
        beacon.Transform.euler = vec3(0.0, yaw_deg, 0.0)
    end

    local info = genesis.audio_player_info("OrbitingBeacon")
    local m_music = genesis.audio_bus_meter("Music")
    local m_master = genesis.audio_bus_meter("Master")
    local snap_name = genesis.audio_active_snapshot()
    if snap_name == "" then snap_name = snapshots[snap_idx] end

    genesis.ui_text("audio_spatial", string.format(
        "Wall: %s | Dist: %.1fm | Occ: %.0f%% | Rev: %.0f%%",
        wall_up and "UP" or "DOWN",
        info.distance or 0.0,
        (info.occlusion or 0.0) * 100.0,
        (info.reverb_send or 0.0) * 100.0
    ))
    genesis.ui_text("audio_mix", string.format(
        "Snap: %s | Master: %.1fdB | Duck GR: %.1fdB",
        snap_name,
        m_master.peak_l or -80.0,
        m_music.duck_db or 0.0
    ))
end

__GENESIS_PLAYTEST__ = {
    reset = function()
        start(0)
    end,
    setSeed = function(s) math.randomseed(s or 42) end,
    snapshot = function()
        local info = genesis.audio_player_info("OrbitingBeacon")
        local m_music = genesis.audio_bus_meter("Music")
        local m_master = genesis.audio_bus_meter("Master")
        return {
            elapsed = math.floor(elapsed * 100) / 100,
            wall_up = wall_up,
            snapshot = genesis.audio_active_snapshot(),
            ping_count = ping_count,
            distance = math.floor((info.distance or 0.0) * 100) / 100,
            occlusion = math.floor((info.occlusion or 0.0) * 100) / 100,
            reverb_send = math.floor((info.reverb_send or 0.0) * 100) / 100,
            reverb_bus = info.reverb_bus or "",
            music_duck_db = math.floor((m_music.duck_db or 0.0) * 10) / 10,
            master_active = m_master.active == true,
        }
    end
}
