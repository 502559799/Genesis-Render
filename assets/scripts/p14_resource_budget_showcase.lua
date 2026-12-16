-- P1-4 Resource Dependency Closure & Memory Budget interactive showcase
local g = genesis
local helpers = require("p14_budget_helpers")

local elapsed = 0.0
local tight_mode = false
local last_closure = nil
local last_action = "Ready"

local function refresh_closure()
    last_closure = g.scene_closure_summary()
end

local function refresh_hud()
    local snap = g.memory_budget_snapshot()
    if not last_closure then refresh_closure() end

    local c_line = string.format(
        "Closure: %d assets, %d edges, %d missing, %d cycles  |  Disk %s  |  Est CPU %s / GPU %s",
        last_closure.nodes, last_closure.edges, last_closure.missing, last_closure.cycles,
        helpers.format_bytes(last_closure.disk_bytes),
        helpers.format_bytes(last_closure.est_cpu_bytes),
        helpers.format_bytes(last_closure.est_gpu_bytes)
    )
    g.ui_text("p14_closure_lbl", c_line)

    local m_line = string.format(
        "Budget [%s]  CPU %s/%s  |  GPU Tex %s/%s (%d)  |  GPU Tot %s/%s  |  Evicted %d (%s)  |  %s",
        string.upper(snap.overall_status),
        helpers.format_bytes(snap.cpu_used), helpers.format_bytes(snap.cpu_budget),
        helpers.format_bytes(snap.gpu_tex_used), helpers.format_bytes(snap.gpu_tex_budget),
        math.floor(snap.gpu_tex_items),
        helpers.format_bytes(snap.gpu_total_used), helpers.format_bytes(snap.gpu_total_budget),
        math.floor(snap.evicted_items), helpers.format_bytes(snap.evicted_bytes),
        last_action
    )
    g.ui_text("p14_budget_lbl", m_line)
    g.ui_text("p14_budget_mode_btn", tight_mode and "Budget: TIGHT (Manual)" or "Budget: NORMAL (256 MiB)")
end

function start(id)
    elapsed = 0.0
    tight_mode = false
    last_action = "Ready"
    refresh_closure()
    refresh_hud()
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        local snap = g.memory_budget_snapshot()
        if not last_closure then refresh_closure() end
        return {
            closure_nodes = last_closure.nodes,
            closure_missing = last_closure.missing,
            closure_cycles = last_closure.cycles,
            closure_complete = last_closure.complete,
            cpu_used = snap.cpu_used,
            gpu_tex_used = snap.gpu_tex_used,
            gpu_total_used = snap.gpu_total_used,
            evicted_items = snap.evicted_items,
            overall_status = snap.overall_status,
            tight_mode = tight_mode,
        }
    end
}

function tick(dt, id)
    elapsed = elapsed + (dt or 0.016)

    local hero = g.entity_find("HeroHelmet")
    if hero then
        g.set_rotation(hero, 0.0, elapsed * 24.0, 0.0)
    end

    if g.ui_clicked("p14_warm_btn") then
        local loaded = 0
        for _, tex in ipairs(helpers.COLD_TEXTURES) do
            if g.preload_texture(tex) then loaded = loaded + 1 end
        end
        g.preload_audio(helpers.NOTIFICATION_SFX)
        local stress = g.preload_cold_stress(3, 2048) -- 3 x 2K RGBA8+mips (~64 MiB GPU cold cache)
        last_action = string.format("Warmed %d cold tex + %d x 2K (~64 MiB)", loaded, stress)
    end

    if g.ui_clicked("p14_budget_mode_btn") then
        tight_mode = not tight_mode
        if tight_mode then
            -- Keep auto_evict=false in TIGHT demo mode so bars turn RED and manual Trim visibly reclaims memory.
            g.set_memory_budget(64, 128, 256, false)
            last_action = "Tight budget ON (click Trim to evict)"
        else
            g.set_memory_budget(256, 512, 1024, true)
            last_action = "Restored default budget"
        end
    end

    if g.ui_clicked("p14_evict_btn") then
        -- In TIGHT mode enforces budget; in NORMAL mode purges all cold caches so the button always demonstrates eviction.
        local n, bytes = g.enforce_memory_budget(not tight_mode)
        last_action = string.format("Evicted %d (%s)", n, helpers.format_bytes(bytes))
    end

    if g.ui_clicked("p14_audit_btn") then
        refresh_closure()
        last_action = "Re-audited live closure"
    end

    refresh_hud()
end
