-- All coordinates here are logical pixels. The pointer and GameUI share the
-- same inset viewport in Editor, including on a Retina display.
local ui = {}
local ice, white = color(.21, 1, .96, 1), color(.96, .98, 1, 1)
local rose, gold = color(1, .24, .52, 1), color(1, .73, .27, 1)
local mist, ink = color(.69, .8, .94, 1), color(.025, .04, .102, 1)
local shade, panel = color(.02, .04, .10, .82), color(.04, .08, .16, .86)
local hover = color(.15, .31, .43, .98)
local base, x0, y0, w, h

local function box(x, y, width, height, col)
    game_ui:panel(x0+x*base, y0+y*base, width*base, height*base, col, nil, 0)
end

local function label(text, x, y, size, col, align)
    game_ui:label(text, x0+x*base, y0+y*base, size*base, col, align or "left", .05)
end

local function button(id, text, x, y, width, height, primary)
    return game_ui:button(id, text, x0+x*base, y0+y*base, width*base, height*base,
        primary and ice or panel, primary and white or hover, primary and ink or white, 16*base)
end

local function modal(s)
    local title = s.phase == "title"
    local paused = s.phase == "paused"
    local accent = title and ice or (paused and gold or rose)
    box(32, 66, 364, 408, shade)
    box(32, 66, 106, 4, accent)
    box(140, 66, 20, 4, white)
    label("07   /   AURORA  DISTRICT", 58, 92, 15, accent)
    if title then
        label("ION", 54, 112, 86, ice)
        label("OVERPASS", 56, 202, 51, white)
        label("Thread the traffic. Charge on close calls.", 58, 273, 15, mist)
        label(string.format("BEST   %06d  M", s.best), 58, 305, 18, white)
    else
        label(paused and "PIT STOP" or "IMPACT", 55, 126, 59, accent)
        label(string.format("%06d M", math.floor(s.distance)), 56, 199, 44, white)
        label(string.format("PASSED  %d      CLOSE CALLS  %d", s.passes, s.close), 58, 266, 16, mist)
        label(string.format("BEST   %06d  M", s.best), 58, 305, 18, white)
    end
    local id = title and "start" or (paused and "resume" or "retry")
    local text = title and "START RUN    >" or (paused and "RESUME    >" or "RETRY    >")
    local primary = button(id, text, 58, 348, 181, 48, true)
    local secondary = button(paused and "restart" or "sound", paused and "RESTART" or
        (s.mute and "AUDIO OFF" or "AUDIO ON"), 248, 348, 122, 48)
    label("A / D   STEER      W / SPACE   BOOST", 58, 417, 14, mist)
    label("P   PAUSE       R   RESET       M   SOUND", 58, 440, 13, mist)
    if primary then return id end
    if secondary then return paused and "restart" or "sound" end
end

function ui.draw(s)
    w, h = renderer.width, renderer.height
    base = math.min(w/960, h/540)
    x0, y0 = (w - 960*base)/2, (h - 540*base)/2
    game_ui:begin()
    if s.phase ~= "play" then return modal(s) end

    box(24, 20, 314, 72, shade)
    box(24, 20, 4, 72, ice)
    label(string.format("%03d", math.floor(s.speed*3.6+.5)), 42, 29, 42, white)
    label("KM/H", 127, 55, 14, ice)
    box(184, 35, 1.5, 40, mist)
    label("DISTANCE", 203, 30, 14, mist)
    label(string.format("%06d M", math.floor(s.distance)), 202, 49, 22, white)
    box(365, 20, 226, 37, shade)
    label(string.format("BEST  %06d M", math.max(s.best, math.floor(s.distance))), 478, 27, 17, mist, "center")
    if s.flash > 0 then
        box(366, 69, 224, 41, shade)
        label(string.format("CLOSE CALL   x%d", s.chain), 478, 77, 21, gold, "center")
    end
    local audio = button("sound", s.mute and "MUTED" or "SOUND", 731, 20, 102, 44)
    local pause = button("pause", "PAUSE", 841, 20, 95, 44)
    local left = button("left", "<", 24, 460, 61, 56)
    local right = button("right", ">", 92, 460, 61, 56)
    local press = button("boost", s.lock and "COOLING" or (s.boost and "SURGE" or "BOOST"),
                         749, 460, 187, 56, s.boost)
    for i = 0, 15 do
        box(749+i*11.8, 444, 9.4, 9, s.charge*16 > i and (s.lock and rose or ice) or panel)
    end
    if pause then return "pause" end
    if audio then return "sound" end

    local axis = 0
    if input:key("left") or input:key("a") then axis = axis-1 end
    if input:key("right") or input:key("d") then axis = axis+1 end
    if input:button(0) or left or right then
        local m = input.mouse
        local x, y = (m.x-x0)/base, (m.y-y0)/base
        if y >= 443 and x >= 749 and x <= 936 and y <= 516 then
            press = true
        elseif y > 92 and m.x >= 0 and m.x < w and m.y < h then
            if y >= 460 and y <= 516 and x >= 24 and x < 154 then
                axis = x < 89 and -1 or 1
            else
                axis = x < 480 and -1 or 1
            end
        end
    end
    return nil, axis, press or input:key("up") or input:key("w") or input:key("space")
end

return ui
