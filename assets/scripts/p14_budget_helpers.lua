-- Helper module required by p14_resource_budget_showcase.lua to exercise
-- transitive Lua require() and literal asset dependency closure tracking.
local M = {}

M.COLD_TEXTURES = {
    "textures/uv_gradient.png",
    "textures/sprite_sheet.png",
    "textures/particle_soft.png",
    "textures/import_atlas.png",
}

M.NOTIFICATION_SFX = "audio/spatial_chime.mp3"

function M.format_bytes(b)
    if b >= 1048576 then
        return string.format("%.2f MiB", b / 1048576.0)
    elseif b >= 1024 then
        return string.format("%.1f KiB", b / 1024.0)
    end
    return string.format("%d B", math.floor(b + 0.5))
end

return M
