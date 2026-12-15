-- SI units. Keep the player close to the origin even on very long runs.
-- Initial car poses come from the scene; recycled traffic always has an exit.
local race = {}
local lanes = {-4.2, 0, 4.2}

function race.reset(s, field, phase)
    s.phase, s.time, s.distance, s.passes = phase, 0, 0, 0
    s.x, s.vx, s.speed, s.cameraX = 0, 0, 28, 0
    s.charge, s.boost, s.lock, s.surge = 1, false, false, 0
    s.chain, s.chainTime, s.flash, s.close = 0, 0, 0, 0
    s.rng, s.lane = s.seed, 2
    for _, car in ipairs(field) do
        car.x, car.z, car.passed, car.gap = car.start.x, car.start.z, false, math.huge
    end
end

local function random(s)
    -- Traffic has its own sequence; rendering effects never consume it.
    s.rng = s.rng * 48271 % 2147483647
    return s.rng / 2147483647
end

function race.advance(s, field, dt, axis, accelerate, play)
    s.time = s.time + dt
    s.flash = math.max(0, s.flash - dt)
    s.chainTime = math.max(0, s.chainTime - dt)
    if s.chainTime == 0 then s.chain = 0 end
    if s.charge >= .32 then s.lock = false end
    local boost = accelerate and not s.lock and s.charge > 0
    if boost and not s.boost then play("Surge") end
    s.boost = boost
    if boost then
        s.charge = math.max(0, s.charge - dt * .36)
        if s.charge == 0 then s.lock = true end
    else
        s.charge = math.min(1, s.charge + dt * .083)
    end
    s.surge = s.surge + ((boost and 1 or 0) - s.surge) * (1 - math.exp(-5 * dt))
    local cruise = 41 + math.min(16, s.distance * .005)
    local target = cruise + (boost and 24 or 0)
    s.speed = s.speed + (target - s.speed) * (1 - math.exp(-(boost and 2.7 or 1.4) * dt))
    local travel = s.speed * dt
    s.distance = s.distance + travel

    -- Tyre grip damps lateral speed even after releasing the steering key.
    s.vx = s.vx + (axis * 9.8 - s.vx) * (1 - math.exp(-8 * dt))
    s.x = s.x + s.vx * dt
    if math.abs(s.x) > 5.43 then
        s.x = s.x > 0 and 5.43 or -5.43
        s.vx = 0
        s.speed = math.max(25, s.speed - 32 * dt)
    end
    s.cameraX = s.cameraX + (s.x * .91 - s.cameraX) * (1 - math.exp(-7 * dt))

    -- A shared traffic speed preserves the gaps across the whole queue.
    local far = 0
    for _, car in ipairs(field) do
        car.z = car.z + travel - 17 * dt
        far = math.min(far, car.z)
        if math.abs(car.z) <= 4.75 then
            car.gap = math.min(car.gap, math.abs(s.x - car.x))
        end
        if not car.passed and car.z > 4.75 then
            car.passed = true
            s.passes = s.passes + 1
            if car.gap < 3.08 then
                s.chain = math.min(5, s.chain + 1)
                s.chainTime, s.flash, s.close = 3.8, .97, s.close + 1
                s.charge = math.min(1, s.charge + .10 + s.chain * .035)
                play("Pass")
            end
        end
    end
    for _, car in ipairs(field) do
        if car.z > 11 then
            local gap = 42 - math.min(12, s.distance * .004) + random(s) * 13
            s.lane = (s.lane + math.floor(random(s) * 2)) % 3 + 1
            far = far - gap
            -- Vary placement within each lane so camping on a divider is unsafe.
            car.x = lanes[s.lane] + (random(s) - .5) * .94
            car.z, car.passed, car.gap = far, false, math.huge
        end
    end
end

return race
