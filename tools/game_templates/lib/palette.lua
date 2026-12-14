local themes = {
    neon = {
        background = color(0.06, 0.08, 0.14),
        panel = color(0.08, 0.10, 0.16, 0.94),
        accent = color(0.28, 0.85, 1.00),
        reward = color(1.00, 0.90, 0.40),
        tint = color(1, 1, 1),
    },
    sunset = {
        background = color(0.22, 0.06, 0.14),
        panel = color(0.28, 0.09, 0.15, 0.94),
        accent = color(1.00, 0.46, 0.38),
        reward = color(1.00, 0.81, 0.51),
        tint = color(1.00, 0.60, 0.46),
    },
    ocean = {
        background = color(0.02, 0.14, 0.25),
        panel = color(0.03, 0.18, 0.30, 0.94),
        accent = color(0.26, 0.98, 0.87),
        reward = color(0.80, 0.90, 1.00),
        tint = color(0.46, 0.85, 1.00),
    },
    forest = {
        background = color(0.03, 0.16, 0.10),
        panel = color(0.05, 0.20, 0.12, 0.94),
        accent = color(0.46, 0.96, 0.48),
        reward = color(1.00, 0.88, 0.61),
        tint = color(0.63, 1.00, 0.48),
    },
}

return function(name)
    return themes[name] or themes.neon
end
