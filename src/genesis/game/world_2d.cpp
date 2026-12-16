#include "game/world_2d.hpp"
#include "renderer/render_system.hpp"

namespace Genesis::ECS
{
    bool TileMapComponent::resize(int width, int height)
    {
        if (width < 1 || height < 1 || width > max_side || height > max_side || width * height > max_cells)
            return false;
        std::vector<uint16_t> next(width * height);
        for (int y = 0; y < std::min(rows, height); ++y)
            for (int x = 0; x < std::min(columns, width); ++x)
                next[y * width + x] = tile(x, y);
        cells.swap(next);
        columns = width;
        rows = height;
        return true;
    }

    uint16_t TileMapComponent::tile(int x, int y) const
    {
        if (x < 0 || y < 0 || x >= columns || y >= rows) return 0;
        const size_t i = size_t(y) * columns + x;
        return i < cells.size() ? cells[i] : 0;
    }

    bool TileMapComponent::set(int x, int y, int id)
    {
        if (x < 0 || y < 0 || x >= columns || y >= rows || id < 0 ||
            id > UINT16_MAX || id > atlas_columns * atlas_rows) return false;
        const size_t i = size_t(y) * columns + x;
        if (i >= cells.size()) return false;
        cells[i] = uint16_t(id);
        return true;
    }

    void TileMapComponent::uv(uint16_t id, Math::Vec2 &a, Math::Vec2 &b) const
    {
        const int index = std::max(0, id - 1);
        const float x = float(index % atlas_columns), y = float(index / atlas_columns);
        a = {x / atlas_columns, y / atlas_rows};
        b = {(x + 1) / atlas_columns, (y + 1) / atlas_rows};
    }
}

namespace Genesis::Game
{
    using namespace ECS;
    using Math::Vec2;

    bool hasWorld2D(const World &world)
    {
        auto populated = [](const auto *pool) { return pool && pool->count(); };
        return populated(world.pool<Body2DComponent>()) || populated(world.pool<TileMapComponent>()) ||
               populated(world.pool<Camera2DComponent>());
    }

    const Camera2DComponent *activeCamera2D(const World &world)
    {
        if (const auto *pool = world.pool<Camera2DComponent>())
            for (const auto &camera : pool->components())
                if (camera.active && camera.tree_visible) return &camera;
        return nullptr;
    }

    View2D cameraView(const World &world, Vec2 screen, const Camera2DComponent *camera, bool authored)
    {
        if (!camera || screen.x <= 0 || screen.y <= 0) return {{}, screen, 1.f};
        const float scale = screen.y * camera->zoom / camera->view_height;
        const Vec2 extent = screen / scale;
        Vec2 center = camera->center;
        if (!camera->follow.empty())
            if (auto *body = world.getComponent<Body2DComponent>(world.findEntity(camera->follow)))
                center = (authored ? body->position : body->location()) + body->size * 0.5f;
        Vec2 origin = center + camera->offset - extent * 0.5f;
        if (camera->bounded)
            for (int axis = 0; axis < 2; ++axis)
            {
                const float lo = camera->bounds_min[axis], hi = camera->bounds_max[axis] - extent[axis];
                origin[axis] = hi < lo ? (hi + lo) * 0.5f : std::clamp(origin[axis], lo, hi);
            }
        return {origin, extent, scale};
    }

    bool overlaps(const Body2DComponent &a, const Body2DComponent &b)
    {
        const Vec2 d = b.location() - a.location();
        return d.x < a.size.x && d.x > -b.size.x && d.y < a.size.y && d.y > -b.size.y;
    }

    // Axis-separated swept boxes. Clip travel at the nearest face, including
    // a whole row of crossed tiles for bodies moving faster than one cell.
    static void move(World &world, Body2DComponent &body, int axis, float dt)
    {
        const float delta = body.speed[axis] * dt;
        if (!delta) return;
        if (body.sensor) { body.current[axis] += delta; return; }
        const int other = 1 - axis;
        Vec2 lo = body.current, hi = lo + body.size;
        const Vec2 from = lo, to = hi;
        lo[axis] += std::min(delta, 0.f) - 0.001f;
        hi[axis] += std::max(delta, 0.f) + 0.001f;
        float travel = delta;
        float contact = 0;
        bool hit = false;
        auto clip = [&](Vec2 p, Vec2 size) {
            if (p[other] >= to[other] || p[other] + size[other] <= from[other]) return;
            const float gap = delta > 0 ? p[axis] - to[axis] : p[axis] + size[axis] - from[axis];
            if (delta > 0 ? gap >= -0.001f && gap <= travel : gap <= 0.001f && gap >= travel)
            {
                travel = gap;
                contact = delta > 0 ? p[axis] - body.size[axis] : p[axis] + size[axis];
                hit = true;
            }
        };
        world.each<TileMapComponent>([&](Entity, const TileMapComponent &map) {
            if (map.solid) map.visit(lo, hi, [&](int x, int y, uint16_t id) {
                if (id == map.one_way_id && (axis != 1 || delta <= 0)) return;
                clip(map.origin(x, y), Vec2(float(map.tile_size)));
            });
        });
        world.each<Body2DComponent>([&](Entity, const Body2DComponent &obstacle) {
            if (&obstacle != &body && !obstacle.sensor) clip(obstacle.location(), obstacle.size);
        });
        body.current[axis] = hit ? contact : body.current[axis] + travel;
        if (!hit) return;
        if (axis == 0) body.hit_wall = true;
        else if (delta > 0) body.grounded = true;
        else body.hit_ceiling = true;
        body.speed[axis] *= -body.restitution;
    }

    static void draw(World &world, Render::RenderSystem &render, Render::CommandBuffer &cb)
    {
        const Vec2 screen(float(render.logicalWidth()), float(render.logicalHeight()));
        const auto *camera = activeCamera2D(world);
        const auto view = cameraView(world, screen, camera);
        if (camera && camera->background.a > 0)
            cb.drawRect(0, 0, screen.x, screen.y, camera->background);

        struct Item { int z; EntityId id; const TileMapComponent *map; const Body2DComponent *body; };
        std::vector<Item> items;
        world.each<TileMapComponent>([&](Entity e, const TileMapComponent &map) {
            if (map.visible && map.tree_visible) items.push_back({map.z_index, e.id, &map, nullptr});
        });
        world.each<Body2DComponent>([&](Entity e, const Body2DComponent &body) {
            if (body.visible && body.tree_visible) items.push_back({body.z_index, e.id, nullptr, &body});
        });
        std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
            return a.z == b.z ? a.id < b.id : a.z < b.z;
        });

        for (const auto &item : items)
        {
            if (const auto *map = item.map)
            {
                // One texture lookup per visible layer. Adjacent quads batch on the same atlas.
                const auto atlas = map->texture.empty() ? Render::GpuTexture{} :
                                   render.scene().textures().acquirePath(map->texture, false);
                const float side = map->tile_size * view.scale;
                map->visit(view.origin, view.origin + view.extent, [&](int x, int y, uint16_t id) {
                    const Vec2 p = view.project(map->origin(x, y));
                    if (!atlas.valid()) cb.drawRect(p.x, p.y, side, side, map->tint);
                    else
                    {
                        Vec2 a, b;
                        map->uv(id, a, b);
                        const Vec2 inset(0.5f / atlas.texture->width(), 0.5f / atlas.texture->height());
                        cb.drawSprite(atlas.texture, atlas.sampler, p.x, p.y, side, side, a + inset, b - inset, map->tint);
                    }
                });
            }
            else
            {
                const auto &body = *item.body;
                const Vec2 p = view.project(body.location()), size = body.size * view.scale;
                if (p.x + size.x <= 0 || p.y + size.y <= 0 || p.x >= screen.x || p.y >= screen.y) continue;
                if (body.texture.empty()) cb.drawRect(p.x, p.y, size.x, size.y, body.tint);
                else cb.drawTexture(body.texture, p.x, p.y, size.x, size.y, {}, {1, 1}, body.tint,
                                    Render::Blend2D::Alpha, 0, false);
            }
        }
    }

    void World2DSystem::update(World &world, float dt)
    {
        auto *cb = render_ ? &render_->beginWorld2D() : nullptr;
        if (!hasWorld2D(world)) { remainder_ = 0; return; }
        constexpr double step = 1.0 / 120;
        remainder_ += std::clamp(dt, 0.f, 0.1f);
        bool first = true;
        while (remainder_ >= step)
        {
            world.each<Body2DComponent>([&](Entity, Body2DComponent &body) {
                if (!body.dynamic) return;
                if (!body.started) body.reset();
                if (first) body.hit_wall = body.hit_ceiling = false;
                body.grounded = false;
                body.speed.y += body.gravity * float(step);
                move(world, body, 0, float(step));
                move(world, body, 1, float(step));
            });
            first = false;
            remainder_ -= step;
        }
        if (cb && !render_->suppressPresentOverlays()) draw(world, *render_, *cb);
    }
}
