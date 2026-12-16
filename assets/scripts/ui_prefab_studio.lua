-- Command Deck: interactive UI Layout, Widgets, Scroll Clipping and Prefab showcase.
local g = genesis

local squad_name = "VANGUARD"
local mission_rows = {}
local spawned_count = 0
local mission_titles = {
    "Calibrate ridge sensor array",
    "Route cooling loop to sector 4",
    "Verify perimeter shield harmonics",
    "Sync orbital cargo beacon",
    "Audit backup capacitor bank",
    "Deploy atmospheric weather probe",
}

local function bind_row(root_id)
    if not root_id then return end
    local btn = g.prefab_child(root_id, "Action")
    local bar = g.prefab_child(root_id, "Progress")
    if btn and bar then
        table.insert(mission_rows, {root = root_id, btn = btn, bar = bar})
    end
end

local function refresh_summary()
    local power = math.floor(g.ui_value("power_slider") + 0.5)
    local shield_on = g.ui_checked("shield_toggle")
    local boost_on = g.ui_checked("alert_toggle")
    local eff_power = math.min(100, power + (boost_on and 15 or 0))
    local shield_val = shield_on and 0.92 or 0.48
    local completed = 0
    for _, row in ipairs(mission_rows) do
        if g.ui_value(row.bar) >= 0.999 then completed = completed + 1 end
    end
    local uplink_ratio = #mission_rows > 0 and (completed / #mission_rows) or 0

    g.ui_text("header_badge", string.format("SQUAD: %s   |   MISSIONS: %d/%d DONE", squad_name, completed, #mission_rows))
    g.ui_text("CardReactor/Metric", string.format("%d%% OUTPUT", eff_power))
    g.ui_value("CardReactor/Bar", eff_power / 100.0)
    g.ui_text("CardShield/Metric", shield_on and "OVERDRIVE 92%" or "STANDBY 48%")
    g.ui_value("CardShield/Bar", shield_val)
    g.ui_text("CardUplink/Metric", string.format("%d ACTIVE", #mission_rows))
    g.ui_value("CardUplink/Bar", math.max(0.15, uplink_ratio))

    local sy, ch = g.ui_scroll("MissionScroll")
    g.ui_text("scroll_status", string.format("Scroll %.0f / %.0f px", sy, ch))
end

local function spawn_mission()
    spawned_count = spawned_count + 1
    local idx = #mission_rows + 1
    local title = mission_titles[((idx - 1) % #mission_titles) + 1]
    local scroll_id = g.entity_find("MissionScroll")
    local name = string.format("MissionDynamic_%d", spawned_count)
    local root_id = g.spawn_prefab("prefabs/mission_row.prefab.json", scroll_id, name, {
        Code = {ui_widget = {text = string.format("OPS-%02d", idx)}},
        Summary = {ui_widget = {text = title}},
        Progress = {ui_widget = {value = 0.25}},
    })
    if root_id then bind_row(root_id) end
end

function start(id)
    mission_rows = {}
    spawned_count = 0
    for i = 1, 9 do
        bind_row(g.entity_find("Mission" .. tostring(i)))
    end
    squad_name = g.ui_text("squad_input")
    if squad_name == "" then squad_name = "VANGUARD" end
    refresh_summary()
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        local sy, ch = g.ui_scroll("MissionScroll")
        local completed = 0
        for _, row in ipairs(mission_rows) do
            if g.ui_value(row.bar) >= 0.999 then completed = completed + 1 end
        end
        return {
            squad = squad_name,
            power = math.floor(g.ui_value("power_slider") + 0.5),
            shield = g.ui_checked("shield_toggle"),
            boost = g.ui_checked("alert_toggle"),
            missions = #mission_rows,
            completed = completed,
            scroll_y = sy,
            content_height = ch,
        }
    end
}

function tick(dt, id)
    if g.ui_submitted("squad_input") or g.ui_changed("squad_input") then
        local txt = g.ui_text("squad_input")
        squad_name = txt ~= "" and txt or "VANGUARD"
    end
    if g.ui_clicked("spawn_mission") then
        spawn_mission()
    end
    if g.ui_clicked("boost_cards") then
        local next_v = (g.ui_value("power_slider") + 10) % 101
        g.ui_value("power_slider", next_v)
    end
    if g.ui_clicked("reset_deck") then
        g.ui_value("power_slider", 68)
        g.ui_checked("shield_toggle", true)
        g.ui_checked("alert_toggle", false)
        g.ui_text("squad_input", "VANGUARD")
        squad_name = "VANGUARD"
        g.ui_scroll("MissionScroll", 0)
        for i, row in ipairs(mission_rows) do
            local base = (i <= 9) and (0.15 + (i % 5) * 0.15) or 0.25
            g.ui_value(row.bar, math.min(0.9, base))
            g.ui_text(row.btn, "+25%")
        end
    end
    for _, row in ipairs(mission_rows) do
        if g.ui_clicked(row.btn) then
            local v = math.min(1.0, g.ui_value(row.bar) + 0.25)
            g.ui_value(row.bar, v)
            g.ui_text(row.btn, v >= 0.999 and "DONE" or "+25%")
        end
    end
    refresh_summary()
end
