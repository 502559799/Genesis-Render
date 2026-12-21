local elapsed = 0.0
local bursts = 0
local spawned_impacts = 0
local last_spawned_id = 0

local function triggerExplosion()
    genesis.vfx_play("VFX_Explosion")
    bursts = bursts + 1
end

local function triggerImpact()
    local x = ((spawned_impacts % 3) - 1) * 1.4
    local root, err = genesis.spawn_vfx("vfx/hit_impact.vfx.json", nil, "RuntimeImpact_" .. tostring(spawned_impacts + 1), x, 0.55, 1.35)
    if root then
        spawned_impacts = spawned_impacts + 1
        last_spawned_id = root
    elseif err then
        print("spawn_vfx error: " .. tostring(err))
    end
end

function start(entity_id)
    elapsed = 0.0
    bursts = 0
    spawned_impacts = 0
    last_spawned_id = 0
end

function tick(dt, entity_id)
    dt = math.min(dt, 0.05)
    elapsed = elapsed + dt

    -- Orbit the comet ribbon entity cleanly during standalone Player/Game preview.
    local comet = world:find("VFX_CometTrail")
    if comet then
        local a = elapsed * 2.6
        local tr = comet.Transform
        tr.position = vec3(3.2 + math.cos(a) * 0.72, 1.25 + math.sin(elapsed * 2.1) * 0.35, math.sin(a) * 0.72)
    end

    if genesis.ui_clicked("vfx_burst") or input:keyPressed("space") then
        triggerExplosion()
    end
    if genesis.ui_clicked("vfx_spawn") or input:keyPressed("e") then
        triggerImpact()
    end
    if genesis.ui_clicked("vfx_clear_trail") or input:keyPressed("c") then
        genesis.vfx_clear_trail("VFX_CometTrail")
    end

    local total_alive = 0
    local names = {"VFX_Explosion", "VFX_Explosion_DeathSmoke", "VFX_Campfire", "VFX_Campfire_Smoke", "VFX_SkillNova", "VFX_SkillNova_ArcaneVortex", "VFX_CometTrail"}
    for _, n in ipairs(names) do
        local ent = world:find(n)
        if ent and ent:has("Particles") then
            total_alive = total_alive + ent:get("Particles").alive
        end
    end
    local comet_pts = 0
    if comet and comet:has("TrailRenderer") then
        comet_pts = comet:get("TrailRenderer").point_count
    end
    genesis.ui_text("vfx_stats", string.format("Particles: %d  |  Trail Pts: %d  |  Spawned VFX: %d", total_alive, comet_pts, spawned_impacts))
end

__GENESIS_PLAYTEST__ = {
    reset = function()
        elapsed = 0.0
        bursts = 0
        spawned_impacts = 0
        last_spawned_id = 0
        genesis.vfx_restart("VFX_Explosion")
        genesis.vfx_restart("VFX_Campfire")
        genesis.vfx_restart("VFX_SkillNova")
        genesis.vfx_clear_trail("VFX_CometTrail")
    end,
    setSeed = function(s) math.randomseed(s or 42) end,
    snapshot = function()
        local exp = world:find("VFX_Explosion")
        local comet = world:find("VFX_CometTrail")
        local smoke = world:find("VFX_Explosion_DeathSmoke")
        local finished_impact = last_spawned_id > 0 and genesis.vfx_finished(last_spawned_id) or false
        return {
            elapsed = math.floor(elapsed * 100) / 100,
            bursts = bursts,
            spawned_impacts = spawned_impacts,
            explosion_alive = (exp and exp:has("Particles")) and exp:get("Particles").alive or 0,
            sub_smoke_emitted = (smoke and smoke:has("Particles")) and smoke:get("Particles").emitted or 0,
            trail_points = (comet and comet:has("TrailRenderer")) and comet:get("TrailRenderer").point_count or 0,
            impact_finished = finished_impact,
        }
    end
}
