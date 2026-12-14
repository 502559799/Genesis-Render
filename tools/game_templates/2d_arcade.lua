local math_util = require("lib.math_util")
local studio = require('lib.studio')
local palette = require('lib.palette')(studio.theme)
local target_half = 10 / math.sqrt(studio.difficulty)
local state = { phase = "title", px = 160, py = 120, tx = 240, ty = 90, score = 0, seed = 42 }
local canvas = nil

local function start_run()
    state.phase = "play"
    state.px = renderer.width * 0.3
    state.py = renderer.height * 0.5
    state.tx = renderer.width * 0.72
    state.ty = renderer.height * 0.5
    state.score = 0
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            phase = state.phase,
            px = state.px,
            py = state.py,
            score = state.score,
            best = storage:get("best_score", 0),
            seed = state.seed,
        }
    end,
    reset = function()
        state.phase = "title"
        state.score = 0
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function start(id)
    canvas = CommandBuffer.new("arcade_2d")
    renderer:addCommandBuffer("after_post", canvas)
end

function tick(dt, id)
    local w = renderer.width
    local h = renderer.height
    canvas:clear()
    canvas:drawRect(0, 0, w, h, palette.background)

    game_ui:begin()
    if state.phase == "title" then
        game_ui:panel(w * 0.5 - 140, h * 0.5 - 70, 280, 140)
        game_ui:label("2D ARCADE RUNNER", w * 0.5, h * 0.5 - 52, 22, palette.reward, "center")
        if game_ui:button("start", "Start Game", w * 0.5 - 75, h * 0.5, 150, 42) or input:keyPressed("space") then
            start_run()
        end
        return
    end

    local spd = 190.0 * studio.speed * dt
    if input:key("d") or input:key("right") then state.px = math_util.clamp(state.px + spd, 20, w - 20) end
    if input:key("a") or input:key("left") then state.px = math_util.clamp(state.px - spd, 20, w - 20) end
    if input:key("s") or input:key("down") then state.py = math_util.clamp(state.py + spd, 20, h - 20) end
    if input:key("w") or input:key("up") then state.py = math_util.clamp(state.py - spd, 20, h - 20) end

    local dx = state.px - state.tx
    local dy = state.py - state.ty
    local reach = 28 / studio.difficulty
    if input:keyPressed("space") then
        -- Space reaches the entire playfield at the default difficulty.
        reach = math.sqrt(w * w + h * h) / (studio.difficulty * studio.difficulty)
    end
    if dx * dx + dy * dy < reach * reach then
        state.score = state.score + studio.points
        local pickups = state.score / studio.points
        state.tx = 40 + ((pickups * 370) % math.max(80, math.floor(w - 80)))
        state.ty = 50 + ((pickups * 230) % math.max(80, math.floor(h - 90)))
        if state.score > storage:get("best_score", 0) then
            storage:set("best_score", state.score)
            storage:flush()
        end
    end

    canvas:drawRect(state.tx - target_half, state.ty - target_half, target_half * 2, target_half * 2, palette.reward)
    canvas:drawRect(state.px - 12, state.py - 12, 24, 24, palette.accent)
    game_ui:label(string.format("Score: %d   Best: %d", state.score, storage:get("best_score", 0)), 18, 14, 18, palette.reward)
end
