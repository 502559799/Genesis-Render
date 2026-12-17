#pragma once

#include "ecs/components.hpp"
#include "resource/resource_types.hpp"
#include <map>
#include <memory>

namespace Genesis::ECS
{
    using TileCoord = std::pair<int, int>;
    struct TerrainTile
    {
        static constexpr int cells = 16;
        struct Tree { Math::Vec3 base; float scale; int variant; int rank; };
        MeshData surface;
        std::vector<Tree> trees;
        float height(int x, int z, float u, float v) const;
        int treeCount(int density) const;
    };

    struct Terrain3DComponent
    {
        static constexpr const char *kComponentName = "Terrain3D";
        bool enabled = true, tree_visible = true, vegetation = true, collision = true;
        int seed = 71, radius = 2, budget = 4, density = 12;
        float amplitude = 3.f;

        // Resident tiles are immutable. Camera and physics share the same grid.
        // Simulation-only pins do not create draws outside the streaming window.
        struct Entry { std::shared_ptr<const TerrainTile> tile; bool visible = false; };
        std::map<TileCoord, Entry> resident;
        TileCoord center{};
        Math::Vec3 origin{0.f};
        int cached_seed = -1;
        float cached_amplitude = -1;
        int loaded = 0, evicted = 0, pending = 0, visible_tiles = 0, trees = 0;
        int total_loaded = 0, total_evicted = 0;

        TileCoord coordinate(Math::Vec3 p) const;
        std::shared_ptr<const TerrainTile> generate(TileCoord key) const;
    };
}

namespace Genesis::Game
{
    class TerrainSystem final : public ECS::System
    {
    public:
        const char *name() const override { return "TerrainSystem"; }
        int32_t order() const override { return 94; }
        void update(ECS::World &world, float dt) override;
    };
}
