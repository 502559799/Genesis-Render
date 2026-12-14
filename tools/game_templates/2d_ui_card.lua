local math_util = require("lib.math_util")
local studio = require('lib.studio')
local palette = require('lib.palette')(studio.theme)
local enemy_hp = math.floor(24 * studio.difficulty + 0.5)
local action_interval = 0.6 / studio.speed
local state = {
    phase = "title",
    turn = 1,
    player_hp = 30,
    player_max_hp = 30,
    player_shield = 0,
    enemy_hp = enemy_hp,
    enemy_max_hp = enemy_hp,
    cooldown = 0,
    seed = 42,
    log = "Welcome to Duel Arena",
}

local function reset_run()
    state.phase = "play"
    state.turn = 1
    state.player_hp = state.player_max_hp
    state.player_shield = 0
    state.enemy_hp = state.enemy_max_hp
    state.cooldown = 0
    state.log = "Choose a card or hold Space to strike!"
end

local function enemy_turn()
    state.cooldown = action_interval
    if state.enemy_hp <= 0 then
        state.phase = "victory"
        local wins = storage:get("wins", 0) + 1
        local points = storage:get("points", 0) + studio.points
        storage:set("wins", wins)
        storage:set("points", points)
        storage:flush()
        state.log = string.format("Victory! +%d points (%d total)", studio.points, points)
        return
    end
    local dmg = math.max(0, 5 - state.player_shield)
    state.player_shield = 0
    state.player_hp = math_util.clamp(state.player_hp - dmg, 0, state.player_max_hp)
    state.turn = state.turn + 1
    if state.player_hp <= 0 then
        state.phase = "defeat"
        state.log = "Defeated!"
    end
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            phase = state.phase,
            turn = state.turn,
            player_hp = state.player_hp,
            player_shield = state.player_shield,
            enemy_hp = state.enemy_hp,
            wins = storage:get("wins", 0),
            points = storage:get("points", 0),
            seed = state.seed,
        }
    end,
    reset = function()
        state.phase = "title"
        state.turn = 1
        state.player_hp = state.player_max_hp
        state.enemy_hp = state.enemy_max_hp
        state.player_shield = 0
        state.cooldown = 0
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function tick(dt, id)
    local w = renderer.width
    local h = renderer.height
    game_ui:begin()
    game_ui:panel(16, 16, w - 32, h - 32, palette.panel, palette.accent, 2)

    if state.phase == "title" then
        game_ui:label("GENESIS CARD DUEL", w * 0.5, h * 0.28, 30, palette.reward, "center")
        if game_ui:button("start", "Start Duel", w * 0.5 - 90, h * 0.52, 180, 46) then
            reset_run()
        end
        return
    end

    game_ui:label(string.format("Player HP %d/%d  Shield %d", state.player_hp, state.player_max_hp, state.player_shield), 36, 34, 18, color(0.65, 0.95, 0.72, 1))
    game_ui:progressBar(36, 60, w * 0.42, 18, state.player_hp / state.player_max_hp, color(0.24, 0.84, 0.46, 1))
    game_ui:label(string.format("Enemy HP %d/%d", state.enemy_hp, state.enemy_max_hp), w * 0.54, 34, 18, color(1.0, 0.62, 0.56, 1))
    game_ui:progressBar(w * 0.54, 60, w * 0.40, 18, state.enemy_hp / state.enemy_max_hp, color(0.90, 0.28, 0.28, 1))
    state.cooldown = math.max(0, state.cooldown - dt)
    local offset = 12 * state.cooldown / action_interval
    game_ui:label(state.log, w * 0.5, h * 0.42 + offset, 20, palette.reward, "center")

    if state.phase == "play" then
        local bw = math.max(96, (w - 112) / 3)
        local by = h - 96
        local strike = game_ui:button("card_strike", "Strike (8)", 36, by, bw, 50)
        local guard = game_ui:button("card_guard", "Guard (+6)", 56 + bw, by, bw, 50)
        local heal = game_ui:button("card_heal", "Heal (+6)", 76 + bw * 2, by, bw, 50)
        -- Manual cards resolve immediately; only held Space repeats on a timer.
        if guard then
            state.player_shield = state.player_shield + 6
            state.log = "Raised +6 shield!"
            enemy_turn()
        elseif heal then
            state.player_hp = math_util.clamp(state.player_hp + 6, 0, state.player_max_hp)
            state.log = "Healed +6 HP!"
            enemy_turn()
        elseif strike or (state.cooldown <= 0 and input:key("space")) then
            state.enemy_hp = math_util.clamp(state.enemy_hp - 8, 0, state.enemy_max_hp)
            state.log = "Dealt 8 damage!"
            enemy_turn()
        end
    else
        if game_ui:button("retry", "Play Again", w * 0.5 - 90, h - 96, 180, 46) then
            reset_run()
        end
    end
end
