local elapsed = 0.0
local dead = false
local speed = 0.55
local upper_wave = 0.0
local footstep_count = 0
local wave_peak_count = 0
local last_event = "none"

function start(entity_id)
    elapsed = 0.0
    dead = false
    speed = 0.55
    upper_wave = 0.0
    footstep_count = 0
    wave_peak_count = 0
    last_event = "none"
    genesis.anim_set_float("Hero_StateMachine", "speed", speed)
    genesis.anim_set_float("Hero_StateMachine", "upper_wave", upper_wave)
    genesis.anim_set_bool("Hero_StateMachine", "dead", false)
end

function tick(dt, entity_id)
    dt = math.min(dt, 0.05)
    elapsed = elapsed + dt

    if genesis.ui_changed("anim_speed") then
        speed = genesis.ui_value("anim_speed")
        genesis.anim_set_float("Hero_StateMachine", "speed", speed)
    end
    if genesis.ui_changed("anim_upper_wave") then
        upper_wave = genesis.ui_value("anim_upper_wave")
        genesis.anim_set_float("Hero_StateMachine", "upper_wave", upper_wave)
    end

    if genesis.ui_clicked("anim_wave") or input:keyPressed("w") then
        dead = false
        genesis.anim_set_bool("Hero_StateMachine", "dead", false)
        genesis.anim_trigger("Hero_StateMachine", "wave")
    end
    if genesis.ui_clicked("anim_death") or input:keyPressed("k") then
        dead = not dead
        genesis.anim_set_bool("Hero_StateMachine", "dead", dead)
    end
    if genesis.ui_clicked("anim_run") or input:keyPressed("r") then
        speed = (speed < 0.85) and 1.0 or 0.0
        genesis.ui_value("anim_speed", speed)
        genesis.anim_set_float("Hero_StateMachine", "speed", speed)
    end

    -- Smoothly orbit 2D BlendSpace cursor on Hero_BlendSpace2D so directional blending is continuously visible
    local mx = math.sin(elapsed * 0.9) * 0.85
    local my = 0.5 + math.cos(elapsed * 0.7) * 0.48
    genesis.anim_set_float("Hero_BlendSpace2D", "move_x", mx)
    genesis.anim_set_float("Hero_BlendSpace2D", "move_y", my)

    -- React to animation clip events fired by AnimationTree!
    if genesis.anim_event("Hero_StateMachine", "footstep") then
        footstep_count = footstep_count + 1
        last_event = "footstep #" .. tostring(footstep_count)
        genesis.vfx_burst("FootstepDust", 10)
    end
    if genesis.anim_event("Hero_StateMachine", "wave_peak") then
        wave_peak_count = wave_peak_count + 1
        last_event = "wave_peak #" .. tostring(wave_peak_count)
        genesis.vfx_burst("FootstepDust", 16)
    end

    local state, prev, weight = genesis.anim_state("Hero_StateMachine")
    local label_state = state
    if prev and prev ~= "" then
        label_state = prev .. "->" .. state .. string.format(" (%.0f%%)", weight * 100)
    end
    genesis.ui_text("anim_stats", string.format("State: %s | Speed: %.2f | Mask: %.2f", label_state, speed, upper_wave))
    genesis.ui_text("anim_event_line", string.format("Events: footstep=%d wave=%d | Last: %s", footstep_count, wave_peak_count, last_event))
end

__GENESIS_PLAYTEST__ = {
    reset = function()
        start(0)
        genesis.ui_value("anim_speed", 0.55)
        genesis.ui_value("anim_upper_wave", 0.0)
        genesis.anim_travel("Hero_StateMachine", "Locomotion")
    end,
    setSeed = function(s) math.randomseed(s or 42) end,
    snapshot = function()
        local st, prev, w = genesis.anim_state("Hero_StateMachine")
        return {
            elapsed = math.floor(elapsed * 100) / 100,
            state = st,
            previous_state = prev,
            transition_weight = math.floor(w * 100) / 100,
            speed = math.floor(speed * 100) / 100,
            upper_wave = math.floor(upper_wave * 100) / 100,
            dead = dead,
            footsteps = footstep_count,
            wave_peaks = wave_peak_count,
            move_x = math.floor(genesis.anim_get_float("Hero_BlendSpace2D", "move_x", 0.0) * 100) / 100,
            move_y = math.floor(genesis.anim_get_float("Hero_BlendSpace2D", "move_y", 0.0) * 100) / 100,
        }
    end
}
