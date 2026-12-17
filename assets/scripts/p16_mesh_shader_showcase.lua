-- P1-6 Mesh / Task Shader Showcase: high-poly Meshlets with hardware Object+Mesh culling
local g = genesis
local r = renderer

local elapsed = 0.0
local orbit_enabled = false
local orbit_angle = 0.0
local view_names = { [0] = "View: PBR", [1] = "View: Meshlets", [2] = "View: Cone" }
local hero_entity = nil

local function view_label(mode)
    local m = math.floor((mode or 0) + 0.5)
    return view_names[m] or "View: PBR"
end

local function sync_ui()
    if not r or not r.settings then return end
    local s = r.settings
    g.ui_checked("p16_mesh_toggle", s.mesh_shader)
    g.ui_checked("p16_frustum_toggle", s.meshlet_frustum_cull)
    g.ui_checked("p16_cone_toggle", s.meshlet_cone_cull)
    g.ui_checked("p16_freeze_toggle", s.meshlet_freeze_cull)
    g.ui_checked("p16_orbit_toggle", orbit_enabled)
    g.ui_text("p16_view_btn", view_label(s.meshlet_debug_mode))
end

local function update_stats()
    if not r or not r.settings then return end
    local line = string.format(
        "Path: %s | Meshlets: %d vis / %d frustum / %d cone (%d total) | Draws: %d",
        r.meshlet_path,
        r.meshlet_visible,
        r.meshlet_frustum_culled,
        r.meshlet_cone_culled,
        r.meshlet_total,
        r.draw_calls
    )
    g.ui_text("p16_stats", line)
end

function start(id)
    elapsed = 0.0
    orbit_angle = 0.0
    hero_entity = g.entity_find("HeroHelmet")
    sync_ui()
    update_stats()
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        local s = r.settings
        return {
            mesh_shader = s.mesh_shader,
            frustum_cull = s.meshlet_frustum_cull,
            cone_cull = s.meshlet_cone_cull,
            freeze_cull = s.meshlet_freeze_cull,
            debug_mode = s.meshlet_debug_mode,
            path = r.meshlet_path,
            total_meshlets = r.meshlet_total,
            visible_meshlets = r.meshlet_visible,
            frustum_culled = r.meshlet_frustum_culled,
            cone_culled = r.meshlet_cone_culled,
            meshlet_draws = r.meshlet_draws,
            draw_calls = r.draw_calls,
        }
    end
}

function tick(dt, id)
    if not r or not r.settings then return end
    local s = r.settings
    elapsed = elapsed + (dt or 0.016)

    if g.ui_changed("p16_mesh_toggle") then
        s.mesh_shader = g.ui_checked("p16_mesh_toggle")
    end
    if g.ui_changed("p16_frustum_toggle") then
        s.meshlet_frustum_cull = g.ui_checked("p16_frustum_toggle")
    end
    if g.ui_changed("p16_cone_toggle") then
        s.meshlet_cone_cull = g.ui_checked("p16_cone_toggle")
    end
    if g.ui_changed("p16_freeze_toggle") then
        s.meshlet_freeze_cull = g.ui_checked("p16_freeze_toggle")
        if not s.meshlet_freeze_cull then
            r:resetFrozenMeshletCull()
        end
    end
    if g.ui_clicked("p16_view_btn") then
        local next_mode = (math.floor(s.meshlet_debug_mode + 0.5) + 1) % 3
        s.meshlet_debug_mode = next_mode
        g.ui_text("p16_view_btn", view_label(next_mode))
    end

    orbit_enabled = g.ui_checked("p16_orbit_toggle")
    sync_ui()

    -- Gentle turntable rotation for the central DamagedHelmet sculpture
    if hero_entity and not s.meshlet_freeze_cull then
        g.set_rotation(hero_entity, 0.0, elapsed * 18.0, 0.0)
    end

    -- Smooth camera orbit to inspect frozen frustum + backface normal-cone hollowed hemispheres
    if orbit_enabled then
        orbit_angle = orbit_angle + (dt or 0.016) * 0.45
        local cam_e = g.entity_find("MainCamera")
        if cam_e then
            local radius = 15.5
            local x = math.sin(orbit_angle) * radius
            local z = math.cos(orbit_angle) * radius
            local y = 5.4 + math.sin(math.min(orbit_angle, 1.5707963)) * 3.8
            g.set_position(cam_e, x, y, z)
            local yaw_deg = math.deg(math.atan(x, z))
            local pitch_deg = -math.deg(math.atan(y - 2.2, radius))
            g.set_rotation(cam_e, pitch_deg, yaw_deg, 0.0)
        end
    end

    update_stats()
end
