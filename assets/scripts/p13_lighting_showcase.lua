-- P1-3 Rendering Showcase: TAA + 4-Cascade CSM Shadows + Forward+ (32+ dynamic lights)
local g = genesis
local r = renderer

local elapsed = 0.0
local orbit_enabled = false
local orbit_angle = 0.0
local light_orbs = {}

local function find_orbs()
    light_orbs = {}
    for i = 1, 32 do
        local le = g.entity_find(string.format("DynLight_%02d", i))
        local oe = g.entity_find(string.format("LightOrb_%02d", i))
        if le then
            local px, py, pz = g.get_position(le)
            if px then
                table.insert(light_orbs, {
                    light = le,
                    orb = oe,
                    base_x = px,
                    base_y = py,
                    base_z = pz,
                    phase = i * 0.6180339 * 6.283185,
                    amp = (i <= 26) and 0.35 or 0.0,
                })
            end
        end
    end
end

local function sync_ui_from_settings()
    if not r or not r.settings then return end
    local s = r.settings
    g.ui_checked("p13_taa_toggle", s.taa)
    g.ui_checked("p13_fp_toggle", s.forward_plus)
    g.ui_checked("p13_heat_toggle", s.forward_plus_heatmap)
    g.ui_checked("p13_csm_tint_toggle", s.shadow_debug_cascades)
    g.ui_checked("p13_orbit_toggle", orbit_enabled)
    local csm_label = s.shadows and string.format("CSM: %dx", math.floor(s.shadow_cascades + 0.5)) or "CSM: OFF"
    g.ui_text("p13_csm_btn", csm_label)
end

local function update_status_text()
    if not r or not r.settings then return end
    local s = r.settings
    local line = string.format(
        "Lights: %d (%d local)  |  CSM: %s  |  Forward+: %s (%dx%d, max %d, avg %.1f)  |  TAA: %s (hist %d)",
        r.active_lights,
        r.fp_local_lights,
        s.shadows and string.format("%d cascades", r.shadow_cascades) or "OFF",
        s.forward_plus and "ON" or "OFF",
        r.fp_tiles_x,
        r.fp_tiles_y,
        r.fp_max_lights_per_tile,
        r.fp_avg_lights_per_tile,
        r.taa_active and "ON" or "OFF",
        r.taa_history_frames
    )
    g.ui_text("p13_stats", line)
end

function start(id)
    elapsed = 0.0
    orbit_angle = 0.0
    find_orbs()
    sync_ui_from_settings()
    update_status_text()
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        local s = r.settings
        return {
            active_lights = r.active_lights,
            local_lights = r.fp_local_lights,
            shadow_cascades = r.shadow_cascades,
            forward_plus = s.forward_plus,
            fp_tiles_x = r.fp_tiles_x,
            fp_tiles_y = r.fp_tiles_y,
            fp_max_per_tile = r.fp_max_lights_per_tile,
            taa = s.taa,
            taa_history = r.taa_history_frames,
        }
    end
}

function tick(dt, id)
    if not r or not r.settings then return end
    local s = r.settings
    elapsed = elapsed + (dt or 0.016)

    -- Sync toggle controls
    if g.ui_changed("p13_taa_toggle") then
        s.taa = g.ui_checked("p13_taa_toggle")
        r:resetTaaHistory()
    end
    if g.ui_changed("p13_fp_toggle") then
        s.forward_plus = g.ui_checked("p13_fp_toggle")
    end
    if g.ui_changed("p13_heat_toggle") then
        s.forward_plus_heatmap = g.ui_checked("p13_heat_toggle")
    end
    if g.ui_changed("p13_csm_tint_toggle") then
        s.shadow_debug_cascades = g.ui_checked("p13_csm_tint_toggle")
    end
    if g.ui_changed("p13_orbit_toggle") then
        orbit_enabled = g.ui_checked("p13_orbit_toggle")
    end
    if g.ui_clicked("p13_csm_btn") then
        if not s.shadows then
            s.shadows = true
            s.shadow_cascades = 1
        elseif s.shadow_cascades < 2 then
            s.shadow_cascades = 2
        elseif s.shadow_cascades < 4 then
            s.shadow_cascades = 4
        else
            s.shadows = false
        end
        local csm_label = s.shadows and string.format("CSM: %dx", math.floor(s.shadow_cascades + 0.5)) or "CSM: OFF"
        g.ui_text("p13_csm_btn", csm_label)
    end

    -- Subtle floating animation for local point lights + emissive beacons
    for _, item in ipairs(light_orbs) do
        if item.amp > 0.0 then
            local dy = math.sin(elapsed * 1.45 + item.phase) * item.amp
            local dx = math.cos(elapsed * 0.85 + item.phase) * (item.amp * 0.5)
            g.set_position(item.light, item.base_x + dx, item.base_y + dy, item.base_z)
            if item.orb then
                g.set_position(item.orb, item.base_x + dx, item.base_y + dy, item.base_z)
            end
        end
    end

    -- Optional gentle drift to inspect CSM texel stability and TAA temporal reprojection
    if orbit_enabled then
        orbit_angle = orbit_angle + (dt or 0.016) * 0.22
        local cam_e = g.entity_find("MainCamera")
        if cam_e then
            local x = math.sin(orbit_angle) * 5.2
            local z = 13.5 + math.cos(orbit_angle) * 2.5
            g.set_position(cam_e, x, 4.6, z)
        end
    end

    update_status_text()
end
