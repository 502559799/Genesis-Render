-- P1-5 GPU Driven Showcase: 1,296+ instanced monoliths with GPU compute culling & indirect draws
local g = genesis
local r = renderer

local elapsed = 0.0
local orbit_enabled = false
local orbit_angle = 0.0
local max_dist_modes = {0.0, 38.0, 58.0}
local max_dist_index = 1
local light_nodes = {}

local function find_lights()
    light_nodes = {}
    for i = 1, 16 do
        local le = g.entity_find(string.format("CitadelLight_%02d", i))
        if le then
            local px, py, pz = g.get_position(le)
            if px then
                table.insert(light_nodes, {
                    entity = le,
                    base_x = px,
                    base_y = py,
                    base_z = pz,
                    phase = i * 0.785398,
                })
            end
        end
    end
end

local function dist_label(d)
    if d <= 0.0 then return "MaxDist: Off" end
    return string.format("MaxDist: %dm", math.floor(d + 0.5))
end

local function sync_ui()
    if not r or not r.settings then return end
    local s = r.settings
    g.ui_checked("p15_gpu_driven_toggle", s.gpu_driven)
    g.ui_checked("async_compute_toggle", s.async_compute)
    g.ui_checked("p15_gpu_cull_toggle", s.gpu_cull)
    g.ui_checked("p15_freeze_toggle", s.gpu_cull_freeze_camera)
    g.ui_checked("p15_orbit_toggle", orbit_enabled)
    g.ui_text("p15_dist_btn", dist_label(s.gpu_cull_max_distance))
end

local queue_labels = {
    metal_event = "Metal event",
    vk_compute_family = "Vulkan compute family",
    vk_second_queue = "Vulkan second queue",
    mixed = "Mixed queues"
}

local function update_stats()
    if not r or not r.settings then return end
    local line = string.format(
        "%s   |   %d batches   |   %d visible / %d culled of %d   |   Indirect %d + %d shadow   |   Draws %d",
        r.gpu_driven_path == "gpu_compute_indirect" and "GPU" or
            (r.gpu_driven_path == "cpu_cull_indirect" and "CPU" or "Direct"),
        r.gpu_driven_batches,
        r.gpu_driven_visible,
        r.gpu_driven_culled,
        r.gpu_driven_submitted,
        r.gpu_driven_indirect_draws,
        r.gpu_driven_shadow_draws,
        r.draw_calls
    )
    g.ui_text("p15_stats", line)
    local queue = r.cull_queue
    local label = queue_labels[queue]
    if label then
        label = string.format("%s   |   Async %d/%d dispatches   |   GPU waits %d",
            label, r.async_dispatches, r.cull_dispatches, r.async_submissions)
    elseif queue == "graphics" then
        label = string.format("Graphics queue   |   Async 0/%d   |   %s", r.cull_dispatches,
            r.settings.async_compute and "Serial fallback" or "Disabled")
    elseif queue == "cpu_cull" then
        label = "CPU culling   |   Compute unavailable"
    else
        label = "Idle   |   No eligible GPU Driven batches"
    end
    g.ui_text("cull_queue_stats", label)
end

function start(id)
    elapsed = 0.0
    orbit_angle = 0.0
    max_dist_index = 1
    find_lights()
    sync_ui()
    update_stats()
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        local s = r.settings
        return {
            async_compute = s.async_compute,
            cull_queue = r.cull_queue,
            cull_queue_reason = r.cull_queue_reason,
            cull_dispatches = r.cull_dispatches,
            async_dispatches = r.async_dispatches,
            async_submissions = r.async_submissions,
            gpu_driven = s.gpu_driven,
            gpu_cull = s.gpu_cull,
            freeze_frustum = s.gpu_cull_freeze_camera,
            max_distance = s.gpu_cull_max_distance,
            path = r.gpu_driven_path,
            batches = r.gpu_driven_batches,
            submitted = r.gpu_driven_submitted,
            visible = r.gpu_driven_visible,
            culled = r.gpu_driven_culled,
            indirect_draws = r.gpu_driven_indirect_draws,
            shadow_draws = r.gpu_driven_shadow_draws,
            draw_calls = r.draw_calls,
        }
    end
}

function tick(dt, id)
    if not r or not r.settings then return end
    local s = r.settings
    elapsed = elapsed + (dt or 0.016)

    if g.ui_changed("async_compute_toggle") then
        s.async_compute = g.ui_checked("async_compute_toggle")
    end
    if g.ui_changed("p15_gpu_driven_toggle") then
        s.gpu_driven = g.ui_checked("p15_gpu_driven_toggle")
    end
    if g.ui_changed("p15_gpu_cull_toggle") then
        s.gpu_cull = g.ui_checked("p15_gpu_cull_toggle")
    end
    if g.ui_changed("p15_freeze_toggle") then
        s.gpu_cull_freeze_camera = g.ui_checked("p15_freeze_toggle")
        if not s.gpu_cull_freeze_camera then
            r:resetFrozenCullFrustum()
        end
    end
    orbit_enabled = g.ui_checked("p15_orbit_toggle")
    sync_ui()
    if g.ui_clicked("p15_dist_btn") then
        max_dist_index = (max_dist_index % #max_dist_modes) + 1
        s.gpu_cull_max_distance = max_dist_modes[max_dist_index]
        g.ui_text("p15_dist_btn", dist_label(s.gpu_cull_max_distance))
    end

    -- Subtle animated accent lights sweeping through the monolith avenues
    for _, item in ipairs(light_nodes) do
        local dy = math.sin(elapsed * 1.3 + item.phase) * 0.65
        g.set_position(item.entity, item.base_x, item.base_y + dy, item.base_z)
    end

    -- Smooth camera orbit to inspect real-time GPU culling and frozen frustum wireframe
    if orbit_enabled then
        orbit_angle = orbit_angle + (dt or 0.016) * 0.35
        local cam_e = g.entity_find("MainCamera")
        if cam_e then
            local radius = 42.0
            local x = math.sin(orbit_angle) * radius
            local z = math.cos(orbit_angle) * radius
            local y = 14.5 + math.sin(math.min(orbit_angle, 1.5707963)) * 12.0
            g.set_position(cam_e, x, y, z)
            local yaw_deg = math.deg(math.atan(x, z))
            local pitch_deg = -math.deg(math.atan(y - 3.0, radius))
            g.set_rotation(cam_e, pitch_deg, yaw_deg, 0.0)
        end
    end

    update_stats()
end
