local g,r = genesis,renderer
local stops = {{540,1584,"Pine Hill"},{1620,2112,"Exchange"},{3240,1584,"East End"},
               {1080,2640,"Old Port"},{2430,2112,"Market"},{3240,2640,"Palms"}}
local stop,rate = 0,2
local function focus(i)
    stop = i
    local camera = g.entity_find("MainCamera")
    if i == 0 then g.set_position(camera,0,0,6.48)
    else
        local p = stops[i]
        g.set_position(camera,(p[1]-2016)/336,(2016-p[2])/336,1.12)
    end
end
local function snapshot()
    return {stop=stop, mip=r.vt_mip, resident=r.vt_resident, pending=r.vt_pending, bytes=r.vt_upload_bytes,
            evicted=r.vt_evicted, failed=r.vt_failed, budget=r.settings.vt_budget, grid=r.settings.vt_borders}
end
__GENESIS_PLAYTEST__ = {snapshot=snapshot}

function tick(dt,id)
    local s = r.settings
    if g.ui_clicked("atlas_home") then focus(0) end
    if g.ui_clicked("atlas_prev") then focus(stop <= 1 and #stops or stop-1) end
    if g.ui_clicked("atlas_next") then focus(stop % #stops+1) end
    if g.ui_clicked("atlas_grid") then s.vt_borders = not s.vt_borders end
    if s.vt_budget > 0 then rate=s.vt_budget end
    if g.ui_clicked("atlas_rate") then
        rate = rate >= 8 and 1 or math.min(8,rate*2)
        if s.vt_budget > 0 then s.vt_budget=rate end
    end
    if g.ui_clicked("atlas_pause") then s.vt_budget=s.vt_budget==0 and rate or 0 end
    g.ui_text("atlas_stats",string.format("ESTUARY    /    %s      |      4032 px      |      target mip %d      |      cache %d / %d      |      evicted %d",
              stop==0 and "Overview" or stops[stop][3],r.vt_mip,r.vt_resident,r.vt_capacity,r.vt_evicted))
    g.ui_text("atlas_info",string.format("%s     /     %d requested     /     %d pending     /     %d KiB uploaded this frame     /     %d failed",
              s.vt_budget==0 and "Paused" or r.vt_pending>0 and "Streaming" or "Ready",
              r.vt_wanted,r.vt_pending,math.floor(r.vt_upload_bytes/1024),r.vt_failed))
    g.ui_text("atlas_grid",s.vt_borders and "Grid ON" or "Grid OFF")
    g.ui_text("atlas_rate",rate.." pages / f")
    g.ui_text("atlas_pause",s.vt_budget==0 and "Resume" or "Pause")
end
