-- Neon Dodge: move through gaps in rotating waves. All positions are in viewport pixels.
local cfg = require("lib.studio")
local palettes = {
    neon   = {color(.22, .96, 1, 1), color(1, .25, .63, 1), color(.035, .039, .12, 1)},
    ocean  = {color(.33, 1, .78, 1), color(.36, .61, 1, 1), color(.02, .08, .16, 1)},
    sunset = {color(1, .84, .43, 1), color(1, .36, .25, 1), color(.14, .045, .12, 1)},
    forest = {color(.56, 1, .44, 1), color(1, .75, .31, 1), color(.025, .1, .085, 1)}
}
local accent, hazard, bg = table.unpack(palettes[cfg.theme])
local white, muted = color(.94, .97, 1, 1), color(.64, .71, .84, 1)
local grid, glass = color(.48, .66, .94, .10), color(.027, .037, .085, .96)
local canvas, phase, clock, elapsed, score, best = nil, "title", 0, 0, 0, 0
local x, y, waves, next_wave, orbs = 0, 0, 0, 0, {}

local function reset()
    phase, elapsed, score, waves, next_wave, orbs = "play", 0, 0, 0, .35, {}
    x, y = renderer.width * .5, renderer.height * .65
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {phase=phase, px=x, py=y, score=score, best=best, waves=waves, hazards=#orbs}
    end,
    reset = function() reset(); phase = "title" end,
    setSeed = function() end -- wave order is deterministic
}

function start(id)
    canvas = CommandBuffer.new("neon_dodge")
    renderer:addCommandBuffer("after_post", canvas)
    best = storage:get("best_score", 0)
end

local function ring(cx, cy, radius, count, angle, speed)
    for i = 1, count do
        local a = angle + 2 * math.pi * i / count
        local dx, dy = math.cos(a), math.sin(a)
        orbs[#orbs + 1] = {x=cx + radius * dx, y=cy + radius * dy, vx=speed * dx, vy=speed * dy}
    end
end

local function movement(h, scale, area)
    if input.touch_enabled then
        local stick = game_ui:joystick("move", area.left + 70 * scale, h - area.bottom - 66 * scale, 48 * scale)
        if stick.x ~= 0 or stick.y ~= 0 then return stick.x, stick.y end
    end
    local dx, dy = 0, 0
    if input:key("a") or input:key("left") then dx = dx - 1 end
    if input:key("d") or input:key("right") then dx = dx + 1 end
    if input:key("w") or input:key("up") then dy = dy - 1 end
    if input:key("s") or input:key("down") then dy = dy + 1 end
    return dx, dy
end

local function update(dt, w, h, scale, dx, dy)
    local step = dt * 240 * cfg.speed * scale / math.max(1, math.sqrt(dx * dx + dy * dy))
    x = math.max(12, math.min(w - 12, x + dx * step))
    y = math.max(42, math.min(h - 12, y + dy * step))
    elapsed = elapsed + dt
    score = math.floor(elapsed) * cfg.points
    if elapsed >= next_wave then
        waves = waves + 1
        local ramp = math.min(1, elapsed / 45)
        local cx = w * (.5 + .32 * math.sin(waves * 1.6))
        ring(cx, 40, 7 * scale, 16 + math.floor(8 * ramp), waves * .45, scale * (96 + ramp * 52) * cfg.difficulty)
        next_wave = elapsed + (1.2 - .52 * ramp) / math.sqrt(cfg.difficulty)
    end
    for i = #orbs, 1, -1 do
        local b = orbs[i]
        b.x, b.y = b.x + dt * b.vx, b.y + dt * b.vy
        if b.x < 0 or b.x > w or b.y < 0 or b.y > h then
            orbs[i] = orbs[#orbs]
            orbs[#orbs] = nil
        elseif (x - b.x)^2 + (y - b.y)^2 < (7 * scale)^2 then
            phase = "over"
            if score > best then
                best = score
                storage:set("best_score", best)
                storage:flush()
            end
            return
        end
    end
end

function tick(dt, id)
    local w, h = renderer.width, renderer.height
    if w < 2 or h < 2 then return end
    local scale = math.max(.6, math.min(w / 640, h / 360))
    clock = clock + dt
    canvas:clear()
    canvas:drawRect(0, 0, w, h, bg)
    for i = 0, w, 36 do canvas:drawLine(i, 0, i, h, grid, 1) end
    for j = (clock * 18) % 36, h, 36 do canvas:drawLine(0, j, w, j, grid, 1) end
    game_ui:begin()
    local area = renderer.safe_area
    if phase == "play" then
        local dx, dy = movement(h, scale, area)
        -- Substep large deltas so a fast orb cannot jump across the player.
        local n = math.max(1, math.ceil(math.min(dt, .1) * 120))
        for _ = 1, n do
            update(math.min(dt, .1) / n, w, h, scale, dx, dy)
            if phase ~= "play" then break end
        end
    end
    for _, b in ipairs(orbs) do
        local r = 3.5 * scale
        canvas:drawRect(b.x - r, b.y - r, r * 2, r * 2, hazard)
        canvas:drawRect(b.x - 1, b.y - 1, 2, 2, white)
    end
    if phase ~= "title" then
        local r = 9 * scale
        canvas:drawLine(x, y-r, x-r, y+r, accent, 2)
        canvas:drawLine(x, y-r, x+r, y+r, accent, 2)
        canvas:drawLine(x-r, y+r, x+r, y+r, accent, 2)
        canvas:drawRect(x-2, y-2, 4, 4, white)
    else
        for i = 0, 71 do
            local a, r = clock * .26 + i * math.pi / 36, (126 + 16 * math.sin(i * .7 + clock)) * scale
            canvas:drawRect(w*.5 + math.cos(a)*r*1.6, h*.5 + math.sin(a)*r, 4, 4, i%3 == 0 and accent or hazard)
        end
    end
    game_ui:label(string.format("SCORE  %05d", score), area.left+18, area.top+12, 16, accent)
    game_ui:label(string.format("BEST  %05d", best), w-area.right-18, area.top+12, 16, muted, "right")
    if phase ~= "play" then
        local cx, cy = w*.5, h*.5
        canvas:drawRect(cx-161, cy-90, 322, 180, glass)
        canvas:drawRect(cx-161, cy-90, 322, 3, accent)
        game_ui:label(phase == "title" and "NEON DODGE" or "SIGNAL LOST", cx, cy-70, 31, white, "center")
        local hint = input.touch_enabled and "Drag the stick. Avoid the waves." or "WASD / arrows to move. Avoid the waves."
        game_ui:label(hint, cx, cy-25, 14, muted, "center")
        local caption = (phase == "title" and "Start" or "Retry") .. (input.touch_enabled and "" or "  [Space]")
        if game_ui:button("launch", caption, cx-85, cy+13, 170, 43)
            or input:keyPressed("space") then reset() end
    end
end
