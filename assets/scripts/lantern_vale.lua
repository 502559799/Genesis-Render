-- Lantern Vale: the ECS owns terrain, camera, movement and collision.
local g = genesis
local scout, finish, won
local grace, buffered = 0, 0

function start(id)
    scout = id
    finish = g.entity_find("Finish")
    won = false
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        if not scout then return {state = "loading"} end
        local x, y, vx, vy, grounded = g.body2d_state(scout)
        return {state = won and "won" or "playing", x = x, y = y, grounded = grounded}
    end
}

function tick(dt, id)
    local x, y, vx, vy, grounded = g.body2d_state(id)
    if y > 750 or g.input_key_pressed("r") then
        g.body2d_teleport(id)
        grace, buffered, won = 0, 0, false
        return
    end
    if finish and g.body2d_overlap(id, finish) then won = true end
    local dir = 0
    if not won then
        if g.input_key("a") or g.input_key("left") then dir = dir - 1 end
        if g.input_key("d") or g.input_key("right") then dir = dir + 1 end
        grace = grounded and 0.09 or math.max(0, grace - dt)
        buffered = (g.input_key_pressed("space") or g.input_key_pressed("up")) and 0.12 or math.max(0, buffered - dt)
        if grace > 0 and buffered > 0 then
            vy, grace, buffered = -630, 0, 0
        end
    end
    local speed = (x < 0 and dir < 0 or x > 2260 and dir > 0) and 0 or dir * 315
    g.body2d_velocity(id, speed, vy)

    -- HUD coordinates stay fixed while the camera follows the scout.
    g.cmd_fill2d(18, 18, 348, 64, 0.04, 0.10, 0.18, 0.89)
    g.cmd_fill2d(18, 18, 4, 64, 1, 0.76, 0.25, 1)
    g.text2d(34, 29, 19, won and "TRAIL COMPLETE" or "LANTERN VALE", 1, 0.89, 0.56, 1)
    g.text2d(34, 56, 14, won and "Press R to run again" or "A / D   Move     Space   Jump     R   Restart", 0.92, 0.99, 1, 1)
    g.cmd_fill2d(22, 80, 344 * math.min(1, math.max(0, (x - 144) / 2024)), 2, 1, 0.77, 0.27, 1)
end
