-- Pure gameplay state. A hit or miss consumes the current time window.
local Round = {}
Round.__index = Round

function Round.new(goal, lives, points)
    assert(goal >= 1 and lives >= 1 and points > 0)
    local self = setmetatable({goal=goal, max_lives=lives, points=points}, Round)
    self:reset()
    return self
end

function Round:reset()
    self.hits, self.combo, self.score, self.lives = 0, 0, 0, self.max_lives
    self.remaining, self.duration, self.phase = 0, 0, "play"
end

function Round:arm(seconds)
    assert(seconds > 0)
    if self.phase == "play" then
        self.remaining, self.duration = seconds, seconds
    end
end

function Round:hit()
    if self.phase ~= "play" then return 0 end
    self.remaining = 0
    self.hits, self.combo = self.hits + 1, self.combo + 1
    local award = self.points * math.min(self.combo, 5)
    self.score = self.score + award
    if self.hits >= self.goal then self.phase = "victory" end
    return award
end

function Round:miss()
    if self.phase ~= "play" then return end
    self.remaining, self.combo, self.lives = 0, 0, self.lives - 1
    if self.lives == 0 then self.phase = "defeat" end
end

-- Returns true once on expiry; a disarmed timer never consumes lives.
function Round:tick(dt)
    if self.remaining <= 0 then return false end
    self.remaining = math.max(0, self.remaining - math.max(0, dt))
    if self.remaining > 0 then return false end
    self:miss()
    return true
end

return Round
