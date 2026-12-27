-- Replay one curve on all three instances so the timing can be compared.
local subjects = { "01 / Original", "02 / Draco", "03 / Meshopt" }
local clips = { "Bloom", "Linear", "Steps" }

function tick()
    for key, clip in ipairs(clips) do
        if genesis.input_key_pressed(tostring(key)) then
            for _, name in ipairs(subjects) do
                genesis.anim_play(name, clip)
            end
        end
    end
end
