-- Fixed camera and lighting make the helmet and outer spheres comparable.
local g, r = genesis, renderer

local function snapshot()
    return {
        scene_width = r.scene_width, scene_height = r.scene_height,
        output_width = r.output_width, output_height = r.output_height,
        scale = r.render_scale, source = r.resolution_source, gpu_ms = r.resolution_ms,
        vrs = r.vrs_path, raster_width = r.vrs_width, raster_height = r.vrs_height
    }
end
__GENESIS_PLAYTEST__ = {snapshot = snapshot}

local function refresh()
    local s = r.settings
    local mode = "Fixed"
    if s.dynamic_resolution then
        mode = string.format("Auto %.2f ms  /  ", s.target_gpu_ms) ..
               (r.resolution_source == "gpu" and string.format("GPU %.2f ms", r.resolution_ms) or
                (r.resolution_source == "no_gpu_timing" and "no timer, scale held" or "waiting for GPU"))
    end
    g.ui_text("p18_stats", string.format("Scene  %d x %d   (%.1f%%)     HUD  %d x %d     %s",
        r.scene_width, r.scene_height, r.render_scale * 100, r.output_width, r.output_height, mode))
    local rate = r.vrs_path
    local hint = "VRS off    |    Compare the helmet and the outer spheres. Text stays sharp."
    if rate == "metal_rate_map" then
        hint = string.format("Metal  %d x %d raster    |    Full detail at center, softer outer spheres", r.vrs_width, r.vrs_height)
    elseif rate == "vk_pipeline_2x2" then
        hint = "Vulkan  2 x 2    |    Coarse shading across opaque surfaces. HUD stays sharp."
    elseif rate ~= "off" then
        hint = "VRS inactive  (" .. rate .. ")    |    Scene scaling works independently."
    end
    g.ui_text("p18_rate", hint)
    g.ui_text("p18_vrs", not s.vrs and "VRS  OFF" or
        (rate == "unsupported" and "VRS  N/A" or "VRS  ON"))
end

function start(id)
    refresh()
end

function tick(dt, id)
    local s = r.settings
    local half, reset, tight = g.ui_clicked("p18_half"), g.ui_clicked("p18_reset"), g.ui_clicked("p18_tight")
    if g.ui_clicked("p18_full") or half or reset then
        s.dynamic_resolution = false
        s.render_scale = half and 0.5 or 1.0
        if reset then
            s.vrs = false
            s.target_gpu_ms = 8.33
            s.min_render_scale = 0.5
        end
    end
    if g.ui_clicked("p18_vrs") then s.vrs = not s.vrs end
    if tight or g.ui_clicked("p18_relax") then
        s.render_scale = 1.0
        s.target_gpu_ms = tight and 0.25 or 16.0
        s.dynamic_resolution = true
    end
    refresh()
end
