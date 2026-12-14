local Tilemap = {}
Tilemap.__index = Tilemap

function Tilemap.new(spec)
    return setmetatable({
        width = spec.width,
        height = spec.height,
        tile_size = spec.tile_size or 32,
        texture = spec.texture,
        cols = spec.cols or 7,
        rows = spec.rows or 7,
        tiles = spec.tiles,
    }, Tilemap)
end

function Tilemap:isSolid(tx, ty)
    if tx < 0 or ty < 0 or tx >= self.width or ty >= self.height then return true end
    return (self.tiles[ty * self.width + tx + 1] or 0) > 0
end

function Tilemap:collideRect(x, y, w, h)
    local ts = self.tile_size
    local x0 = math.floor(x / ts)
    local y0 = math.floor(y / ts)
    local x1 = math.floor((x + w - 0.01) / ts)
    local y1 = math.floor((y + h - 0.01) / ts)
    for ty = y0, y1 do
        for tx = x0, x1 do
            if self:isSolid(tx, ty) then return true end
        end
    end
    return false
end

function Tilemap:draw(cb, ox, oy)
    ox = ox or 0; oy = oy or 0
    local ts = self.tile_size
    for ty = 0, self.height - 1 do
        for tx = 0, self.width - 1 do
            local tid = self.tiles[ty * self.width + tx + 1] or 0
            if tid > 0 then
                local idx = tid - 1
                local c = idx % self.cols
                local r = math.floor(idx / self.cols)
                cb:drawTexture(
                    self.texture,
                    tx * ts + ox, ty * ts + oy, ts, ts,
                    color(1, 1, 1, 1),
                    vec2(c / self.cols, r / self.rows),
                    vec2((c + 1) / self.cols, (r + 1) / self.rows),
                    0, "alpha", true
                )
            end
        end
    end
end

return Tilemap
