local math_util = require("lib.math_util")
local studio = require('lib.studio')
local palette = require('lib.palette')(studio.theme)
local zone_radius = 1.2 / studio.difficulty
local state = { score = 0, x = 0.0, jump = 0, jumps = 0, seed = 42, time = 0 }
local hud = nil

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            score = state.score,
            x = state.x,
            height = 4 * state.jump * (1 - state.jump),
            jumps = state.jumps,
            seed = state.seed,
            best = storage:get("best_score", 0),
        }
    end,
    reset = function()
        state.score = 0
        state.x = 0.0
        state.jump = 0
        state.jumps = 0
        state.time = 0
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function start(id)
    hud = CommandBuffer.new("m0_hud")
    renderer:addCommandBuffer("overlay", hud)
end

function tick(dt, id)
    local me = entity(id)
    local step = 2.5 * studio.speed * dt
    if input:key("d") or input:key("right") then
        state.x = math_util.clamp(state.x + step, -3.0, 3.0)
    end
    if input:key("a") or input:key("left") then
        state.x = math_util.clamp(state.x - step, -3.0, 3.0)
    end
    -- The HUD maps the full [-3, 3] track to 216 pixels.
    state.time = state.time + dt
    local zone_x = (3 - zone_radius) * math.sin(state.time * 1.8 * studio.difficulty)
    local in_zone = math.abs(state.x - zone_x) <= zone_radius
    if input:keyPressed("space") then
        state.jump = 1
        state.jumps = state.jumps + 1
        if in_zone then state.score = state.score + studio.points end
        if state.score > storage:get("best_score", 0) then
            storage:set("best_score", state.score)
            storage:flush()
        end
    end
    state.jump = math.max(0, state.jump - dt / 0.5)
    me.Transform.position = vec3(state.x, 0.5 + 4 * state.jump * (1 - state.jump), 0)

    hud:clear()
    if studio.theme ~= "neon" then
        local tint = palette.tint
        hud:drawRect(0, 0, renderer.width, renderer.height, color(tint.r, tint.g, tint.b, 0.18))
    end
    hud:drawRect(14, 14, 240, 66, palette.panel)
    hud:drawText(string.format("Score: %d  Jumps: %d", state.score, state.jumps), 24, 22, 20, palette.reward)
    hud:drawRect(26, 56, 216, 8, palette.background)
    hud:drawRect(134 + (zone_x - zone_radius) * 36, 56, zone_radius * 72, 8, palette.accent)
    hud:drawRect(131 + state.x * 36, 51, 6, 18, in_zone and palette.reward or color(1, 0.3, 0.3))
end
