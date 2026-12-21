-- Independent deterministic streams; never reseed a game's global RNG.
local Pattern = {}
Pattern.__index = Pattern

function Pattern.new(seed, count)
    assert(count >= 2 and count == math.floor(count))
    local value = math.floor(seed) % 2147483647
    return setmetatable({value=math.max(1, value), count=count}, Pattern)
end

function Pattern:next()
    self.value = self.value * 48271 % 2147483647
    local index = 1 + self.value % (self.last and self.count - 1 or self.count)
    if self.last and index >= self.last then index = index + 1 end
    self.last = index
    return index
end

return Pattern
