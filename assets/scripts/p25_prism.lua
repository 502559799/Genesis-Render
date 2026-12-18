local g,r=genesis,renderer
local near,sky=false,false

local function snapshot()
    return {mode=r:hybridMode(1), backend=r.backend, indirect=r.ray_queues,
            overlay=r.ray_tile_overlay, capacity=r.ray_tile_capacity,
            width=r.hybrid_width, height=r.hybrid_height, near=near, sky=sky}
end
__GENESIS_PLAYTEST__={snapshot=snapshot}

local function label(id,text,on)
    g.ui_text("prism_"..id,text..(on and " ON" or " OFF"))
end

function tick(dt,id)
    local mode=r:hybridMode(1)
    if mode<0 then return end
    local old=mode
    if g.ui_clicked("prism_queue") then mode=(mode ~ 4) & ~8 end
    if g.ui_clicked("prism_tiles") then mode=(mode | 4) ~ 8 end
    if g.ui_clicked("prism_split") then mode=mode ~ 2 end
    if g.ui_clicked("prism_gi") then mode=mode ~ 1 end
    if mode~=old then r:setHybridMode(1,mode) end
    local move=g.ui_clicked("prism_near")
    local tilt=g.ui_clicked("prism_sky")
    if move then near,sky=not near,false end
    if tilt then sky=not sky end
    if move or tilt then
        local camera=g.entity_find("MainCamera")
        g.set_position(camera,near and .7 or 0,near and 2.15 or 2.9,near and 5.1 or 9.2)
        g.set_rotation(camera,sky and 52 or -7,0,0)
    end
    -- Renderer counters describe the last submitted frame. Never infer fallback
    -- from a frame that used a different dispatch mode.
    local queued=(mode & 4)>0
    local pending=r.hybrid_width==0 or ((mode ~ old) & 12)~=0
    local route="Full-frame trace"
    if queued then
        route=pending and "Queue requested" or (r.ray_queues>0 and "GPU indirect" or "Full-frame fallback")
    end
    local size=r.hybrid_width>0 and string.format("%d x %d px",r.hybrid_width,r.hybrid_height) or "Starting"
    local tiles=(queued and not pending and r.ray_queues>0) and
        string.format("    /    %d tiles max",r.ray_tile_capacity) or ""
    g.ui_text("prism_stats",string.format("PRISM    /    %s    /    %s    /    %s%s",r.backend,route,size,tiles))
    local hint="Queue changes scheduling only. Tiles shows which 8 x 8 blocks need rays."
    if queued and not pending and r.ray_queues==0 then
        hint="Queue and Tiles unavailable. Rendering full-frame Hybrid."
    elseif sky then
        hint="Empty sky. No rays needed. Select Scene to return."
    elseif (mode & 8)>0 then
        hint="Orange grid = traced blocks. Blue = skipped. Turn Tiles off to inspect lighting."
    elseif (mode & 2)>0 then
        hint="Left = direct light only. Right = Hybrid. GI changes indirect light on the right."
    end
    g.ui_text("prism_info",hint)
    label("queue","Queue",(mode & 4)>0)
    label("tiles","Tiles",(mode & 8)>0)
    label("split","Split",(mode & 2)>0)
    label("gi","GI",(mode & 1)>0)
    g.ui_text("prism_near",near and "Wide view" or "Close up")
    g.ui_text("prism_sky",sky and "Scene" or "Sky only")
end
