local SpriteAnim = require("lib.sprite_anim")
local Tilemap = require("lib.tilemap")
local Juice = require("lib.juice")
local level_data = require("lib.level1_data")
local studio = require('lib.studio')
local palette = require('lib.palette')(studio.theme)

local map = Tilemap.new(level_data)
local hero_anim = SpriteAnim.new("textures/hero_sheet.png", 4, 1, 9 * studio.speed)
local coin_anim = SpriteAnim.new("textures/coin_sheet.png", 4, 1, 8)
local pickup_radius = 24 / studio.difficulty
local goal_lift = 48 * math.max(0, studio.difficulty - 1)
local juice = Juice.new()
local canvas = nil
local bgm_voice = 0

local state = {
    phase = "title",
    px = 64, py = 240, vx = 0, vy = 0,
    pw = 24, ph = 28, on_ground = false,
    score = 0, coins = {}, goal_x = 560, goal_y = 256,
    seed = 42,
}

local function reset_level()
    state.phase = "play"
    state.vx, state.vy = 0, 0
    state.on_ground = false
    state.score = 0
    state.coins = {}
    for i = 1, #level_data.objects do
        local o = level_data.objects[i]
        if o.type == "player_spawn" then
            state.px = o.x - state.pw * 0.5
            state.py = o.y - state.ph * 0.5
        elseif o.type == "coin" then
            state.coins[#state.coins + 1] = { x = o.x, y = o.y, taken = false }
        elseif o.type == "goal" then
            -- Harder runs require jumping into the exit, still within one jump.
            state.goal_x, state.goal_y = o.x, o.y - goal_lift
        end
    end
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            phase = state.phase,
            px = state.px,
            py = state.py,
            score = state.score,
            on_ground = state.on_ground,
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
    canvas = CommandBuffer.new("platformer_2d")
    renderer:addCommandBuffer("after_post", canvas)
    bgm_voice = audio:playFile("audio/bgm.wav", -14.0, "Master", 1.0, true)
end

function tick(dt, id)
    local w = renderer.width
    local h = renderer.height
    juice:update(dt)
    local ox, oy = juice:offset()

    canvas:clear()
    canvas:drawTexture("textures/bg_sky.png", 0, 0, w, h, palette.tint)
    map:draw(canvas, ox, oy)

    game_ui:begin()
    if state.phase == "title" then
        game_ui:panel(w * 0.5 - 150, h * 0.5 - 72, 300, 144)
        game_ui:label(string.upper(studio.theme) .. " PLATFORMER", w * 0.5, h * 0.5 - 52, 24, palette.accent, "center")
        if game_ui:button("start", "Start Adventure", w * 0.5 - 92, h * 0.5, 184, 44) or input:keyPressed("space") then
            reset_level()
        end
        return
    end

    if state.phase == "play" then
        local move = 0
        if input:key("d") or input:key("right") then move = move + 1 end
        if input:key("a") or input:key("left") then move = move - 1 end
        state.vx = move * 165.0 * studio.speed
        if move < 0 then hero_anim.flip_x = true elseif move > 0 then hero_anim.flip_x = false end
        if (input:keyPressed("space") or input:keyPressed("w") or input:keyPressed("up")) and state.on_ground then
            state.vy = -310.0
            state.on_ground = false
            audio:playFile("audio/jump.wav", -6.0)
        end
        state.vy = math.min(480.0, state.vy + 760.0 * dt)

        local nx = state.px + state.vx * dt
        if not map:collideRect(nx, state.py, state.pw, state.ph) then state.px = nx end
        local ny = state.py + state.vy * dt
        if not map:collideRect(state.px, ny, state.pw, state.ph) then
            state.py = ny
            state.on_ground = false
        else
            if state.vy > 0 then state.on_ground = true end
            state.vy = 0
        end

        local cx, cy = state.px + state.pw * 0.5, state.py + state.ph * 0.5
        for i = 1, #state.coins do
            local c = state.coins[i]
            if not c.taken then
                local dx, dy = cx - c.x, cy - c.y
                if dx * dx + dy * dy < pickup_radius * pickup_radius then
                    c.taken = true
                    state.score = state.score + studio.points
                    audio:playFile("audio/coin.wav", -5.0)
                    juice:shake(4, 0.14)
                    juice:popup(string.format("+%d", studio.points), c.x, c.y - 12, palette.reward)
                    if state.score > storage:get("best_score", 0) then
                        storage:set("best_score", state.score)
                        storage:flush()
                    end
                end
            end
        end
        if math.abs(cx - state.goal_x) < 22 and math.abs(cy - state.goal_y) < 28 then
            state.phase = "victory"
            audio:playFile("audio/victory.wav", -4.0)
            juice:shake(7, 0.25)
        end
    end

    hero_anim:update(dt, math.abs(state.vx) > 5 or not state.on_ground)
    coin_anim:update(dt, true)
    for i = 1, #state.coins do
        local c = state.coins[i]
        if not c.taken then coin_anim:draw(canvas, c.x - 12 + ox, c.y - 12 + oy, 24, 24) end
    end
    canvas:drawRect(state.goal_x - 10 + ox, state.goal_y - 16 + oy, 20, 32, color(1.0, 0.32, 0.68, 0.92))
    hero_anim:draw(canvas, state.px - 6 + ox, state.py - 8 + oy, 36, 36, palette.tint)
    juice:draw(canvas, ox, oy)

    game_ui:label(string.format("Score: %d   Best: %d", state.score, storage:get("best_score", 0)), 16, 12, 18, palette.reward)
    if state.phase == "victory" then
        game_ui:panel(w * 0.5 - 120, h * 0.5 - 56, 240, 112)
        game_ui:label("STAGE CLEAR!", w * 0.5, h * 0.5 - 38, 22, color(0.35, 1.0, 0.55, 1), "center")
        if game_ui:button("retry", "Play Again", w * 0.5 - 75, h * 0.5 + 4, 150, 38) then reset_level() end
    end
end
