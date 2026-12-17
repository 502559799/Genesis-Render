#pragma once

#include "renderer/render_scene.hpp"
#include "game/terrain.hpp"
#include <array>

namespace Genesis::Render
{
    // Streamed geometry is owned separately from the append-only asset library.
    class TerrainRenderer
    {
    public:
        void sync(ECS::World &world, RHI::RHIDevice &device, TextureCache &textures, FrameAllocator &frames);
        void gather(const CameraState &camera, const Math::Frustum *frustum,
                    std::vector<RenderItem> &items, uint32_t &culled);
        void shutdown(FrameAllocator &frames);
        uint32_t tileCount() const { return uint32_t(tiles_.size()); }
        uint32_t uploads = 0, trees = 0, far_trees = 0;

    private:
        struct Resident
        {
            std::shared_ptr<const ECS::TerrainTile> source;
            GpuMesh ground;
            ECS::Entity entity;
            int tree_count = 0;
            bool used = false;
        };
        std::map<std::pair<uint32_t,ECS::TileCoord>, Resident> tiles_;
        std::array<MaterialPtr,6> materials_{};
        GpuMesh trunk_, pine_, distant_;
        RHI::RHIBuffer *grid_indices_ = nullptr;
    };
}
