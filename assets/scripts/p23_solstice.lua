local g,r = genesis,renderer
local right,sky,wind = false,false,0.042
local function snapshot()
    local s = r.settings
    return {ddgi=s.ddgi, fog=s.volume_fog, clouds=s.volume_clouds, probes=r.probe_count,
            updates=r.probe_updates, right=right, sky=sky, wind=s.cloud_speed, active=r.atmosphere_active}
end
__GENESIS_PLAYTEST__ = {snapshot=snapshot}
local function state(enabled) return enabled and " ON" or " OFF" end

function tick(dt,id)
    local s = r.settings
    if g.ui_clicked("sol_gi") then s.ddgi = not s.ddgi end
    if g.ui_clicked("sol_fog") then s.volume_fog = not s.volume_fog end
    if g.ui_clicked("sol_cloud") then s.volume_clouds = not s.volume_clouds end
    if g.ui_clicked("sol_move") then
        right = not right
        g.set_position(g.entity_find("Emitter"),right and 3.43 or -3.43,1.72,1.1)
    end
    if g.ui_clicked("sol_sky") then
        sky = not sky
        g.set_rotation(g.entity_find("MainCamera"),sky and 32 or -2,0,0)
    end
    if g.ui_clicked("sol_wind") then
        if s.cloud_speed == 0 then s.cloud_speed = wind
        else wind = s.cloud_speed; s.cloud_speed = 0 end
    end
    g.ui_text("sol_stats",string.format("SOLSTICE    /    %d of 108 probes    |    %d updated    |    %d primary rays",r.probe_count,r.probe_updates,r.probe_rays))
    g.ui_text("sol_info",sky and "Pause the wind. Toggle clouds to compare the same sky." or
             "Move the amber panel. Watch its reflected light on the stone floor.")
    g.ui_text("sol_sky",sky and "Court view" or "Sky view")
    g.ui_text("sol_gi","DDGI"..state(s.ddgi))
    g.ui_text("sol_fog","Fog"..state(s.volume_fog))
    g.ui_text("sol_cloud","Clouds"..state(s.volume_clouds))
    g.ui_text("sol_move","Move panel")
    g.ui_text("sol_wind",s.cloud_speed == 0 and "Resume wind" or "Pause wind")
end
