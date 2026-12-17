local g = genesis
local function land() return world:find("Highland").Terrain3D end
local function drop(x,z)
    for i=1,3 do
        local name = "Ball"..i
        g.set_position(g.entity_find(name), x+(i-2)*3, 4.9+(i-1)*.45, z-10)
        local body = world:find(name).RigidBody
        body.linear_velocity = vec3(0,0,0)
        body.angular_velocity = vec3(0,0,0)
        body.sleeping = false
    end
end

__GENESIS_PLAYTEST__ = {snapshot=function()
    local t = land()
    return {backend=physics.backend, colliders=physics.terrain_colliders,
        x=t.center_x, z=t.center_z, tiles=t.tiles, trees=t.trees,
        pending=t.pending, loaded=t.loaded, evicted=t.evicted}
end}

function tick(dt,id)
    local t = land()
    local camera = g.entity_find("MainCamera")
    local x,y,z = g.get_position(camera)
    local dx = (g.ui_clicked("hill_east") and 16 or 0) - (g.ui_clicked("hill_west") and 16 or 0)
    if dx ~= 0 then
        x = x + dx
        g.set_position(camera,x,y,z)
    end
    if g.ui_clicked("hill_trees") then t.vegetation = not t.vegetation end
    if g.ui_clicked("hill_range") then t.radius = t.radius == 2 and 3 or 2 end
    if g.ui_clicked("hill_drop") then drop(x,z) end
    g.ui_text("hill_stats",string.format("HIGHLAND     |     %s    %d colliders    |    Tile  (%d, %d)    |    %d tiles    %d trees",
        string.upper(physics.backend),physics.terrain_colliders,t.center_x,t.center_z,t.tiles,t.trees))
    g.ui_text("hill_info",string.format("Loaded %d     Evicted %d     Pending %d        |        Move one tile, then drop the balls",
        t.loaded,t.evicted,t.pending))
    g.ui_text("hill_west","<  West")
    g.ui_text("hill_east","East  >")
    g.ui_text("hill_trees", t.vegetation and "Trees  ON" or "Trees  OFF")
    g.ui_text("hill_range","Radius  "..t.radius)
end
