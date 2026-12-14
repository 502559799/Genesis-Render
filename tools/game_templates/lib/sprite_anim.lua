local SpriteAnim = {}
SpriteAnim.__index = SpriteAnim

function SpriteAnim.new(texture, cols, rows, fps)
    return setmetatable({
        texture = texture,
        cols = cols or 1,
        rows = rows or 1,
        fps = fps or 8,
        time = 0,
        frame = 0,
        flip_x = false,
    }, SpriteAnim)
end

function SpriteAnim:update(dt, playing)
    if playing == false then
        self.frame = 0
        return
    end
    self.time = self.time + dt
    local total = math.max(1, self.cols * self.rows)
    self.frame = math.floor(self.time * self.fps) % total
end

function SpriteAnim:draw(cb, x, y, w, h, tint)
    local col = self.frame % self.cols
    local row = math.floor(self.frame / self.cols)
    local u0 = col / self.cols
    local u1 = (col + 1) / self.cols
    local v0 = row / self.rows
    local v1 = (row + 1) / self.rows
    if self.flip_x then u0, u1 = u1, u0 end
    cb:drawTexture(self.texture, x, y, w, h, tint or color(1, 1, 1, 1), vec2(u0, v0), vec2(u1, v1), 0, "alpha", true)
end

return SpriteAnim
