#pragma once

#include "ecs/ecs.hpp"
#include "foundation_layer/math/math.hpp"
#include <algorithm>
#include <cmath>

namespace Genesis::Render { class RenderSystem; }

namespace Genesis::ECS
{
    // World units are pixels, +Y down. Tile and body positions are top left.
    struct TileMapComponent
    {
        static constexpr const char *kComponentName = "TileMap";
        static constexpr int max_side = 2048, max_cells = 1024 * 1024;
        Math::Vec2 position;
        int columns = 20, rows = 12, tile_size = 48, atlas_columns = 1, atlas_rows = 1;
        int z_index = -10;
        int one_way_id = 0; // Optional atlas ID for jump-through platforms.
        std::string texture;
        Math::Color tint = Math::Color::white();
        bool solid = true, visible = true, tree_visible = true;
        std::vector<uint16_t> cells = std::vector<uint16_t>(columns * rows, 0);

        bool resize(int width, int height);
        uint16_t tile(int x, int y) const;
        bool set(int x, int y, int id);
        Math::Vec2 extent() const { return {float(columns * tile_size), float(rows * tile_size)}; }
        Math::Vec2 origin(int x, int y) const { return position + Math::Vec2(float(x), float(y)) * float(tile_size); }
        void uv(uint16_t id, Math::Vec2 &a, Math::Vec2 &b) const;

        // Limit both collision sweeps and drawing to the intersected half-open rectangle.
        template<class F>
        void visit(Math::Vec2 lo, Math::Vec2 hi, F fn) const
        {
            if (tile_size <= 0 || lo.x >= hi.x || lo.y >= hi.y) return;
            lo = (lo - position) / float(tile_size);
            hi = (hi - position) / float(tile_size);
            const int x0 = int(std::clamp(lo.x, 0.f, float(columns)));
            const int y0 = int(std::clamp(lo.y, 0.f, float(rows)));
            const int x1 = int(std::ceil(std::clamp(hi.x, 0.f, float(columns))));
            const int y1 = int(std::ceil(std::clamp(hi.y, 0.f, float(rows))));
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x)
                    if (auto id = tile(x, y)) fn(x, y, id);
        }
    };

    struct Camera2DComponent
    {
        static constexpr const char *kComponentName = "Camera2D";
        Math::Vec2 center{640, 360}, offset;
        float zoom = 1, view_height = 720;
        std::string follow;
        bool active = true, bounded = false, tree_visible = true;
        Math::Vec2 bounds_min, bounds_max{1280, 720};
        Math::Color background{0.07f, 0.12f, 0.22f, 1};
    };

    struct Body2DComponent
    {
        static constexpr const char *kComponentName = "Physics2D";
        Math::Vec2 position{160, 96}, size{36, 44}, velocity;
        float gravity = 1500, restitution = 0;
        int z_index = 0;
        bool dynamic = true, sensor = false, visible = true, tree_visible = true;
        std::string texture;
        Math::Color tint{1.f, 0.65f, 0.18f, 1.f};

        // Simulation never rewrites authored spawn parameters.
        Math::Vec2 current, speed;
        bool started = false, grounded = false, hit_wall = false, hit_ceiling = false;
        Math::Vec2 location() const { return started ? current : position; }
        void reset() { current = position; speed = velocity; started = true; grounded = hit_wall = hit_ceiling = false; }
    };
}

namespace Genesis::Game
{
    struct View2D
    {
        Math::Vec2 origin, extent;
        float scale = 1;
        Math::Vec2 project(Math::Vec2 p) const { return (p - origin) * scale; }
        Math::Vec2 unproject(Math::Vec2 p) const { return origin + p / scale; }
    };
    View2D cameraView(const ECS::World &world, Math::Vec2 screen, const ECS::Camera2DComponent *camera, bool authored = false);
    const ECS::Camera2DComponent *activeCamera2D(const ECS::World &world);
    bool hasWorld2D(const ECS::World &world);
    bool overlaps(const ECS::Body2DComponent &a, const ECS::Body2DComponent &b);

    class World2DSystem final : public ECS::System
    {
    public:
        explicit World2DSystem(Render::RenderSystem *render = nullptr) : render_(render) { update_mode = UpdateMode::Presentation; }
        const char *name() const override { return "World2D"; }
        int32_t order() const override { return 94; }
        void update(ECS::World &world, float dt) override;
    private:
        Render::RenderSystem *render_;
        double remainder_ = 0;
    };
}
