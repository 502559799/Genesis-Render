local Juice = {}
Juice.__index = Juice

function Juice.new()
    return setmetatable({ shake_t = 0, shake_mag = 0, hitstop = 0, texts = {} }, Juice)
end

function Juice:shake(mag, duration)
    self.shake_mag = math.max(self.shake_mag, mag or 6)
    self.shake_t = math.max(self.shake_t, duration or 0.18)
end

function Juice:popup(text, x, y, col)
    self.texts[#self.texts + 1] = { text = text, x = x, y = y, col = col or color(1, 0.92, 0.35, 1), life = 0.75, max_life = 0.75 }
end

function Juice:update(dt)
    if self.shake_t > 0 then self.shake_t = math.max(0, self.shake_t - dt) end
    if self.shake_t <= 0 then self.shake_mag = 0 end
    local i = 1
    while i <= #self.texts do
        local item = self.texts[i]
        item.life = item.life - dt
        item.y = item.y - 36 * dt
        if item.life <= 0 then table.remove(self.texts, i) else i = i + 1 end
    end
end

function Juice:offset()
    if self.shake_t <= 0 then return 0, 0 end
    local s = self.shake_mag * (self.shake_t / 0.18)
    return math.sin(engine.time * 95) * s, math.cos(engine.time * 117) * s
end

function Juice:draw(cb, ox, oy)
    ox = ox or 0; oy = oy or 0
    for i = 1, #self.texts do
        local item = self.texts[i]
        local a = math.max(0, math.min(1, item.life / item.max_life))
        cb:drawText(item.text, item.x + ox, item.y + oy, 18, color(item.col.r, item.col.g, item.col.b, a), "center", 0.16)
    end
end

return Juice
