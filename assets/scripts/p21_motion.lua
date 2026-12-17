-- Compare the same rig under three independent workloads.
local g, r = genesis, renderer
local moving, far, clock = true, true, 0

local function rig(name)
    return world:find(name).Skeleton
end

local function snapshot()
    local arm, runner = rig("Reach"), rig("Runner")
    return { gpu = r.skin_gpu, cpu = r.skin_cpu, dispatches = r.skin_dispatches,
        solved = arm.ik_solved, stride = runner.lod_stride,
        sampled = runner.sampled_frames, held = runner.held_frames }
end
__GENESIS_PLAYTEST__ = {snapshot = snapshot}

function start(id)
    world:find("Walk").AnimationPlayer.current_clip = "Walk"
    local runner = world:find("Runner").AnimationPlayer
    runner.current_clip = "Walk"
    runner.speed = 2.0
end

function tick(dt, id)
    local arm, runner = rig("Reach"), rig("Runner")
    if g.ui_clicked("motion_skin") then
        local gpu = not arm.gpu_skinning
        for _, name in ipairs({"Walk","Reach","Runner"}) do rig(name).gpu_skinning = gpu end
    end
    if g.ui_clicked("motion_ik") then arm.ik_enabled = not arm.ik_enabled end
    if g.ui_clicked("motion_lod") then runner.animation_lod = not runner.animation_lod end
    if g.ui_clicked("motion_target") then moving = not moving end
    if g.ui_clicked("motion_distance") then
        far = not far
        local z = far and -1.6 or 0
        g.set_position(g.entity_find("Runner"), 2.52, 0, z)
        g.set_position(g.entity_find("RunnerPlatform"), 2.52, -0.092, z)
        g.set_position(g.entity_find("RunnerTrim"), 2.52, -0.088, z)
    end
    if moving then
        clock = clock + dt
        arm.ik_target = vec3(.79 + .10 * math.cos(clock * 1.5), 1.81 + .29 * math.sin(clock * 1.5), .24)
    end
    local t = arm.ik_target
    g.set_position(g.entity_find("Target"), t.x, t.y, t.z)
    g.ui_text("motion_stats", string.format("Skin    GPU %d   CPU %d    |    Dispatches %d    |    Runner  1/%d    Held %d frames",
        r.skin_gpu, r.skin_cpu, r.skin_dispatches, runner.lod_stride, runner.held_frames))
    g.ui_text("motion_guide", "Blue    Walk                  Amber    Reach for red ball                  Green    Fast walk")
    g.ui_text("motion_skin", not arm.gpu_skinning and "CPU only" or (r.skin_gpu > 0 and "GPU skin" or "CPU fallback"))
    g.ui_text("motion_ik", arm.ik_enabled and "IK  ON" or "IK  OFF")
    g.ui_text("motion_lod", runner.animation_lod and "LOD  ON" or "LOD  OFF")
    g.ui_text("motion_target", moving and "Stop target" or "Move target")
    g.ui_text("motion_distance", far and "Bring closer" or "Move farther")
end
