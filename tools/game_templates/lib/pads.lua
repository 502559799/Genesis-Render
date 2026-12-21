-- GameUI in logical pixels. Call game_ui:begin() once before using these helpers.
local Pads = {}
local ink, white = color(.035,.048,.095,1), color(.95,.97,1,1)
local idle, hover = color(.14,.19,.30,1), color(.22,.29,.43,1)
local muted, danger = color(.67,.76,.88,1), color(1,.45,.49,1)

local function layout()
    local w, h = renderer.width, renderer.height
    return w * .5, h * .5, math.min(w / 360, h / 360)
end

function Pads.draw(theme, lit, enabled)
    local cx, cy, s = layout()
    local pressed
    for i = 1, 4 do
        local x = cx + (-148 + ((i-1) % 2) * 153) * s
        local y = cy + (-80 + math.floor((i-1) / 2) * 85) * s
        local active = i == lit
        local bg, fg = active and theme.accent or idle, active and ink or white
        local text = tostring(i)
        game_ui:panel(x, y+4*s, 143*s, 75*s, active and theme.reward or ink, nil, 0)
        if enabled then
            local clicked = game_ui:button("pad_"..text, text, x, y, 143*s, 75*s,
                                          bg, active and bg or hover, fg, 28*s)
            if clicked or input:keyPressed(text) then pressed = i end
        else
            game_ui:panel(x, y, 143*s, 75*s, bg, nil, 0)
            game_ui:label(text, x+71*s, y+21*s, 28*s, fg, "center", 0)
        end
    end
    return pressed
end

function Pads.header(theme, title, status, round)
    local cx, cy, s = layout()
    game_ui:panel(0, 0, renderer.width, renderer.height, theme.background, nil, 0)
    game_ui:label(title, cx-148*s, cy-159*s, 16*s, theme.accent)
    game_ui:label(string.format("%05d", round.score), cx+148*s, cy-161*s, 19*s, theme.reward, "right")
    game_ui:label(status, cx, cy-126*s, 19*s, white, "center")
    local progress = round.duration > 0 and round.remaining / round.duration or 0
    game_ui:progressBar(cx-148*s, cy-94*s, 296*s, 5*s, progress, progress < .25 and danger or theme.accent)
    local summary = string.format("%d / %d      COMBO %d      LIVES %d", round.hits, round.goal, round.combo, round.lives)
    game_ui:label(summary, cx, cy+107*s, 15*s, muted, "center")
    return cx, cy, s
end

function Pads.menu(theme, title, hint, phase, score, best, clock)
    local cx, cy, s = layout()
    game_ui:panel(0, 0, renderer.width, renderer.height, theme.background, nil, 0)
    local first = phase == "title"
    local heading = first and title or (phase == "victory" and "STAGE CLEAR" or "SIGNAL LOST")
    local subtitle = first and hint or string.format("SCORE %d     /     BEST %d", score, best)
    game_ui:label(heading, cx, cy-138*s, 32*s, white, "center")
    game_ui:label(subtitle, cx, cy-88*s, 15*s, muted, "center")
    for i = 1, 4 do
        local active = math.floor(clock * 3) % 4 == i - 1
        local h = (active and 49 or 21) * s
        game_ui:panel(cx+(i-2.5)*49*s-19*s, cy-h/2, 38*s, h, active and theme.reward or theme.accent, nil, 0)
    end
    return game_ui:button(first and "start" or "retry", first and "START   [SPACE]" or "RETRY   [SPACE]",
                          cx-105*s, cy+69*s, 210*s, 48*s, theme.accent, theme.reward, ink, 18*s)
           or input:keyPressed("space")
end

return Pads
