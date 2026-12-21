local cfg = require("lib.studio")
local theme = require("lib.palette")(cfg.theme)
local Round = require("lib.round")
local Pattern = require("lib.pattern")
local Pads = require("lib.pads")
local game = Round.new(math.ceil(10 * cfg.difficulty), 3, cfg.points)
local seed, clock, target, best, message = 42, 0, 0, 0, ""
local stream, attempt = nil, 0
game.phase = "title"

local function cue()
    target = stream:next()
    game:arm((1.6 - .65 * game.hits / game.goal) / cfg.speed)
end

local function reset()
    game:reset()
    game.phase, target, clock, message, attempt = "title", 0, 0, "", 0
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {phase=game.phase, hits=game.hits, lives=game.lives, score=game.score, combo=game.combo,
                target=target, best=best, seed=seed, attempt=attempt, remaining=game.remaining}
    end,
    reset = reset,
    setSeed = function(s) seed = s or 42 end
}

function start(id)
    best = storage:get("rush_best", 0)
end

function tick(dt, id)
    clock = clock + dt
    game_ui:begin()
    if game.phase ~= "play" then
        if Pads.menu(theme, "SIGNAL RUSH", "Tap the bright pad or press 1-4", game.phase, game.score, best, clock) then
            game:reset()
            stream = Pattern.new(seed + attempt, 4)
            attempt = attempt + 1
            message = "Follow the light"
            cue()
        end
        return
    end
    local cx, cy, s = Pads.header(theme, "SIGNAL RUSH", message, game)
    local choice = Pads.draw(theme, target, true)
    game_ui:label("CLICK  /  KEYS 1-4", cx, cy+139*s, 13*s, theme.accent, "center")
    if game:tick(dt) then
        message = "Time out"
    elseif choice == target then
        message = "+" .. game:hit() .. "   /   Keep going"
    elseif choice then
        game:miss()
        message = "Wrong pad"
    else
        return
    end
    if game.phase == "play" then
        cue()
    elseif game.score > best then
        best = game.score
        storage:set("rush_best", best)
        storage:flush()
    end
end
