local cfg = require("lib.studio")
local theme = require("lib.palette")(cfg.theme)
local Round = require("lib.round")
local Pattern = require("lib.pattern")
local Pads = require("lib.pads")
local game = Round.new(math.ceil(5 * cfg.difficulty), 3, cfg.points)
local seed, best, clock, beat, attempt = 42, 0, 0, .6 / cfg.speed, 0
local stream, sequence, cursor, watch, feedback, flash = nil, {}, 1, 0, 0, 0
game.phase = "title"

local function demonstrate(extend)
    if extend then sequence[#sequence+1] = stream:next() end
    cursor, watch, feedback = 1, beat * #sequence, 0
end

local function reset()
    game:reset()
    game.phase, sequence, cursor, watch, feedback, clock, attempt = "title", {}, 1, 0, 0, 0, 0
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {phase=game.phase, level=#sequence, hits=game.hits, score=game.score, lives=game.lives,
                combo=game.combo, watching=watch > 0, cursor=cursor, best=best, seed=seed, attempt=attempt}
    end,
    reset = reset,
    setSeed = function(s) seed = s or 42 end
}

function start(id)
    best = storage:get("echo_best", 0)
end

function tick(dt, id)
    clock = clock + dt
    game_ui:begin()
    if game.phase ~= "play" then
        if Pads.menu(theme, "ECHO CIRCUIT", "Watch the lights. Repeat in order.", game.phase, game.score, best, clock) then
            game:reset()
            stream, sequence = Pattern.new(seed + attempt, 4), {}
            attempt = attempt + 1
            demonstrate(true)
        end
        return
    end
    local cx, cy, s = Pads.header(theme, "ECHO CIRCUIT", watch > 0 and "WATCH" or "YOUR TURN", game)
    local gap = math.min(22, 264 / #sequence) * s
    for i = 1, #sequence do
        local done = watch == 0 and i < cursor
        game_ui:panel(cx+(i-(#sequence+1)*.5)*gap-6*s, cy+142*s, 12*s, 6*s,
                      done and theme.reward or theme.accent, nil, 0)
    end
    if watch > 0 then
        local step = math.max(0, #sequence - watch / beat)
        local lit = step % 1 < .74 and sequence[math.floor(step)+1] or nil
        Pads.draw(theme, lit, false)
        watch = math.max(0, watch - dt)
        if watch == 0 then game:arm(4 / cfg.speed) end
        return
    end
    feedback = math.max(0, feedback - dt)
    local choice = Pads.draw(theme, feedback > 0 and flash or nil, true)
    if game:tick(dt) then
        if game.phase == "play" then demonstrate(false) end
    elseif choice then
        if choice ~= sequence[cursor] then
            game:miss()
            if game.phase == "play" then demonstrate(false) end
        elseif cursor == #sequence then
            game:hit()
            if game.phase == "play" then demonstrate(true) end
        else
            cursor, feedback, flash = cursor + 1, .15, choice
            game:arm(4 / cfg.speed)
        end
    end
    if game.phase ~= "play" and game.score > best then
        best = game.score
        storage:set("echo_best", best)
        storage:flush()
    end
end
