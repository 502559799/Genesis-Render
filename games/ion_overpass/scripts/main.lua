local race = require("lib.race")
local instruments = require("lib.instruments")
local s = {seed=42, best=0, mute=false}
local pilot, pursuit, camera, road, rain, jets
local cars, spans, sounds = {}, {}, {}
local lastPhase, lastWidth, lastHeight

local function sound(name)
    if not s.mute then sounds[name]:play(0) end
end

local function mix()
    for name, clip in pairs(sounds) do
        if clip.loop then
            clip.paused = s.mute or s.phase ~= "play"
        elseif s.mute or s.phase ~= "play" then
            clip:stop()
        end
    end
end

local function saveBest()
    local d = math.floor(s.distance)
    if d > s.best then
        s.best = d
        storage:set("distance", d)
        storage:flush()
    end
end

local function reset(phase)
    for _, clip in pairs(sounds) do clip:stop() end
    race.reset(s, cars, phase)
    lastPhase = nil
    if phase == "play" then
        sounds.Drive:play(0)
        sounds.Motor:play(0)
    end
    mix()
end

-- Bounded command buffers for atmospheric effects only. Geometry, including
-- the road surface and every collision body, is rendered by the scene camera.
local drizzle = color(.58, .83, 1, .21)
local hot = color(.3, 1, 1, .94)
local halo = color(.06, .39, 1, .62)
local function effects()
    rain:clear()
    jets:clear()
    local w, h = renderer.width, renderer.height
    local scale = h / 540
    for i = 1, 74 do
        local x = ((i*.618034 + s.time*.034) % 1) * w
        local y = ((i*i*.137 + s.time*(.8+.11*(i%9))) % 1) * h
        local length = (5+i%8+9*s.surge)*scale
        rain:drawLine(x, y, x + (x/w - .5)*length, y + length, drizzle, math.max(.7, scale))
    end
    if s.surge < .1 or s.phase == "over" then return end
    local yaw = math.rad(-s.vx * 1.15)
    local sn, cs = math.sin(yaw), math.cos(yaw)
    for side = -1, 1, 2 do
        -- Local exhaust centres on the Apex mesh, rotated with the body.
        local x = s.x + side*.575*cs + sn*2.19
        local z = 2.19*cs - side*.575*sn
        local origin = vec3(x, .328, z)
        local len = (1.68+.14*math.sin(s.time*61))*s.surge
        jets:drawLine3D(origin, vec3(x+sn*len, .328, z+cs*len), halo, .15*s.surge)
        jets:drawLine3D(origin, vec3(x+sn*len*.77, .328, z+cs*len*.77), hot, .065*s.surge)
    end
end

local function present()
    -- Static menus retain their command buffers. Don't dirty every world
    -- transform or material each frame while a run is paused.
    if s.phase ~= "play" and lastPhase == s.phase and lastWidth == renderer.width and lastHeight == renderer.height then
        return
    end
    lastPhase, lastWidth, lastHeight = s.phase, renderer.width, renderer.height
    local title = s.phase == "title"
    pilot.Transform.position = vec3(s.x, 0, 0)
    pilot.Transform.euler = vec3(0, -s.vx*1.15, 0)
    for _, car in ipairs(cars) do
        car.transform.position = vec3(car.x, 0, car.z)
        local visible = car.z > -200
        if visible ~= car.visible then
            car.mesh.visible, car.lights.visible, car.visible = visible, visible, visible
        end
    end
    for _, span in ipairs(spans) do
        local p = span.start
        span.transform.position = vec3(p.x, p.y, (p.z + s.distance - 14) % 224 - 210)
    end
    road.uv_offset = vec2(0, -((s.distance/24) % 1))
    if title then
        pursuit.position = vec3(-3.25, 2.13, 6.3)
        pursuit.euler = vec3(-7, -12, 0)
        camera.fov = 48
    else
        pursuit.position = vec3(s.cameraX, 3.05 - s.surge*.21, 7.15 + s.surge*.38)
        pursuit.euler = vec3(-10, s.cameraX*1.04, -s.vx*.18)
        camera.fov = 56 + s.surge*8
    end
    sounds.Motor.pitch_scale = .67 + s.speed * .018
    effects()
end

function start()
    storage:setNamespace("ion_overpass")
    s.best = storage:get("distance", 0)
    s.mute = storage:get("muted", false)
    pilot = world:find("Pilot")
    local eye = world:find("Pursuit")
    pursuit, camera = eye.Transform, eye:get("Camera")
    road = renderer:findMaterial("Road")
    for i = 0, 6 do
        local span = world:find("Span"..i).Transform
        spans[i+1] = {transform=span, start=span.position}
        local car = world:find("Traffic"..i)
        cars[i+1] = {transform=car.Transform, start=car.Transform.position, mesh=car:get("Mesh"),
                     lights=world:find("Traffic"..i.."Lights"):get("Mesh")}
    end
    for _, name in ipairs({"Drive", "Motor", "Surge", "Pass", "Impact"}) do
        sounds[name] = world:find(name):get("AudioStreamPlayer")
    end
    jets = CommandBuffer.new("ion_exhaust")
    renderer:addCommandBuffer("after_transparent", jets)
    rain = CommandBuffer.new("ion_rain")
    renderer:addCommandBuffer("after_post", rain)
    reset("title")
end

function tick(dt)
    local action, axis, throttle = instruments.draw(s)
    local confirm = input:keyPressed("space") or input:keyPressed("enter")
    local pause = input:keyPressed("p") or input:keyPressed("escape")
    if action == "sound" or input:keyPressed("m") then
        s.mute = not s.mute
        storage:set("muted", s.mute)
        storage:flush()
        mix()
    elseif action == "restart" or input:keyPressed("r") then
        saveBest()
        reset("play")
    elseif s.phase == "title" or s.phase == "over" then
        if action == "start" or action == "retry" or confirm then reset("play") end
    elseif s.phase == "paused" then
        if pause or action == "resume" or confirm then
            s.phase = "play"
            mix()
        end
    elseif s.time > 0 and #physics:contactsFor(pilot) > 0 then
        -- Physics runs after Lua. Consume the last fixed-step trigger before
        -- moving traffic, so the collision pose remains visible on impact.
        s.phase = "over"
        saveBest()
        mix()
        sound("Impact")
    elseif pause or action == "pause" then
        s.phase = "paused"
        mix()
    else
        race.advance(s, cars, dt, axis, throttle, sound)
    end
    present()
end

__GENESIS_PLAYTEST__ = {
    setSeed = function(n) s.seed = n or 42 end,
    reset = function() reset("title") end,
    snapshot = function()
        return {phase=s.phase, score=math.floor(s.distance), best=s.best, x=s.x, time=s.time,
                speed=s.speed, energy=s.charge, boosting=s.boost, passed=s.passes, close=s.close,
                muted=s.mute, seed=s.seed, traffic=cars[1] and cars[1].z or 0}
    end,
}
