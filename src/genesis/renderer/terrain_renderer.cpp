#include "renderer/terrain_renderer.hpp"
#include "renderer/frame_resources.hpp"
#include "resource/procedural_mesh.hpp"
#include "foundation_layer/genesis_log.hpp"

namespace Genesis::Render
{
    namespace
    {
        using namespace Math;
        GpuTexture groundPalette(TextureCache &textures)
        {
            // Small built-in color ramp, independent of tile lifetime. Keep it
            // with the other default textures across memory-budget trims.
            ImageData ramp;
            ramp.width = ramp.height = 32;
            ramp.wrap_mode = 1;
            ramp.pixels.reserve(32*32*4);
            for (int y=0; y<32; ++y)
                for (int x=0; x<32; ++x)
                {
                    const float u = x/31.f, v = Math::saturate((y-10)/18.f);
                    const Vec3 meadow = Vec3(42,112,72)*(1-u) + Vec3(181,186,74)*u;
                    const Vec3 color = meadow*(1-v) + Vec3(139,120,88)*v;
                    for (int k=0; k<3; ++k) ramp.pixels.push_back(uint8_t(color[k]));
                    ramp.pixels.push_back(255);
                }
            return textures.createFromImage(ramp,"__default_terrain_palette",true,false);
        }

        MeshData pine(bool distant)
        {
            MeshData m;
            auto face = [&](Vec3 a, Vec3 b, Vec3 c) {
                const Vec3 n = normalize(cross(b-a,c-a));
                for (auto point : {a,b,c})
                {
                    Vertex v;
                    for (int k=0; k<3; ++k) { v.position[k] = point[k]; v.normal[k] = n[k]; }
                    m.indices.push_back(uint32_t(m.vertices.size()));
                    m.vertices.push_back(v);
                    m.bounds.expand(point);
                }
            };
            auto cone = [&](float base, float radius, float top, int sides) {
                auto edge = [&](int i) {
                    float angle = 2.f*PI*float(i)/sides;
                    return Vec3(radius*std::cos(angle),base,radius*std::sin(angle));
                };
                for (int i=0; i<sides; ++i)
                {
                    face(edge(i),Vec3(0,top,0),edge(i+1));
                    face(edge(i),edge(i+1),Vec3(0,base,0));
                }
            };
            if (distant) cone(-.08f,.72f,2.85f,5);
            else
            {
                cone(.48f,.76f,1.95f,8);
                cone(1.12f,.62f,2.42f,8);
                cone(1.75f,.44f,2.94f,8);
            }
            return m;
        }

        RHI::RHIBuffer *buffer(RHI::RHIDevice &device, const MeshData &m, bool indices)
        {
            RHI::BufferDesc d;
            d.name = indices ? "terrain.indices" : "terrain.vertices";
            d.usage = uint32_t(indices ? RHI::BufferUsageFlagBits::Index : RHI::BufferUsageFlagBits::Vertex)
                | uint32_t(RHI::BufferUsageFlagBits::TransferDst);
            d.memory_usage = RHI::MemoryUsage::CpuToGpu;
            d.size = d.initial_data_size = indices ? m.indices.size()*sizeof(uint32_t) : m.vertices.size()*sizeof(Vertex);
            d.initial_data = indices ? static_cast<const void *>(m.indices.data()) : m.vertices.data();
            return device.createBuffer(d);
        }

        bool upload(RHI::RHIDevice &device, GpuMesh &gpu, const MeshData &mesh, RHI::RHIBuffer *shared = nullptr)
        {
            gpu.bounds = mesh.bounds;
            gpu.index_type = RHI::IndexType::UInt32;
            gpu.index_count = uint32_t(mesh.indices.size());
            gpu.vertex_count = uint32_t(mesh.vertices.size());
            if (!gpu.vertex_buffer) gpu.vertex_buffer = buffer(device,mesh,false);
            if (!gpu.index_buffer) gpu.index_buffer = shared ? shared : buffer(device,mesh,true);
            return gpu.vertex_buffer && gpu.index_buffer;
        }
    }

    void TerrainRenderer::sync(ECS::World &world, RHI::RHIDevice &device, TextureCache &textures, FrameAllocator &frames)
    {
        uploads = trees = far_trees = 0;
        for (auto &kv : tiles_) kv.second.used = false;
        world.each<ECS::Terrain3DComponent>([&](ECS::Entity e, auto &t) {
            if (!t.tree_visible || !t.enabled || t.resident.empty()) return;
            if (!materials_[0])
            {
                const Math::Color palette[] = {
                    {1,1,1,1}, {.22f,.086f,.036f,1}, {.022f,.18f,.105f,1},
                    {.045f,.29f,.155f,1}, {.55f,.21f,.032f,1}, {.095f,.36f,.14f,1}
                };
                for (size_t i=0; i<materials_.size(); ++i)
                {
                    materials_[i] = std::make_shared<Material>("Terrain"+std::to_string(i));
                    materials_[i]->base_color = palette[i];
                    materials_[i]->roughness = .91f;
                    materials_[i]->metallic = 0;
                }
                materials_[0]->slots[size_t(TextureSlot::BaseColor)].texture = groundPalette(textures);
            }
            if (!grid_indices_) grid_indices_ = buffer(device,t.resident.begin()->second.tile->surface,true);
            if (!grid_indices_) return;
            const bool vegetation = t.vegetation && t.density > 0;
            if (vegetation && (!pine_.index_buffer || !trunk_.index_buffer || !distant_.index_buffer ||
                               !pine_.vertex_buffer || !trunk_.vertex_buffer || !distant_.vertex_buffer))
            {
                upload(device,trunk_,Procedural::makeCylinder(.106f,1.1f,6));
                upload(device,pine_,pine(false));
                upload(device,distant_,pine(true));
            }
            for (const auto &entry : t.resident)
            {
                if (!entry.second.visible) continue;
                auto &item = tiles_[{e.id,entry.first}];
                if (item.source != entry.second.tile)
                {
                    frames.release(item.ground.vertex_buffer);
                    item.ground = {};
                    item.source = entry.second.tile;
                    if (!upload(device,item.ground,item.source->surface,grid_indices_))
                    {
                        GEN_LOG_ERROR("[Terrain] Vertex upload failed");
                        continue;
                    }
                    ++uploads;
                }
                item.entity = e;
                item.tree_count = vegetation ? item.source->treeCount(t.density) : 0;
                item.used = true;
            }
        });
        for (auto it=tiles_.begin(); it!=tiles_.end();)
            if (it->second.used) ++it;
            else { frames.release(it->second.ground.vertex_buffer); it=tiles_.erase(it); }
    }

    void TerrainRenderer::gather(const CameraState &cam, const Math::Frustum *frustum,
                                 std::vector<RenderItem> &items, uint32_t &culled)
    {
        using namespace Math;
        trees = far_trees = 0;
        for (auto &kv : tiles_)
        {
            auto &tile = kv.second;
            auto add = [&](GpuMesh &mesh, int mat, const Mat4 &model) {
                if (!mesh.vertex_buffer || !mesh.index_buffer) return;
                RenderItem item;
                item.mesh = &mesh;
                item.material = materials_[mat].get();
                item.model = model;
                item.normal_matrix = model.normalMatrix();
                item.world_bounds = mesh.bounds.transformed(model);
                item.entity = tile.entity;
                item.pick_id = tile.entity.id+1;
                item.depth = length(cam.position-item.world_bounds.center());
                items.push_back(item);
            };
            auto volume = tile.ground.bounds;
            volume.maxPoint.y += 5.f;
            volume.minPoint.y -= .5f;
            volume.minPoint.x -= 1.3f; volume.maxPoint.x += 1.3f;
            volume.minPoint.z -= 1.3f; volume.maxPoint.z += 1.3f;
            if (frustum && !frustum->intersectsAABB(volume)) { ++culled; continue; }
            add(tile.ground,0,Mat4::identity());
            for (int i=0; i<tile.tree_count; ++i)
            {
                const auto &tree = tile.source->trees[i];
                const auto model = Mat4::translate(tree.base)*Mat4::scale(Vec3(tree.scale));
                ++trees;
                // Share two mesh LODs. Identical mesh/material pairs are
                // instanced by the existing GPU Driven path on capable devices.
                if (lengthSquared(tree.base-cam.position) > 26.f*26.f)
                {
                    add(distant_,tree.variant+2,model);
                    ++far_trees;
                }
                else
                {
                    add(trunk_,1,model*Mat4::translate(Vec3(0,.36f,0)));
                    add(pine_,tree.variant+2,model);
                }
            }
        }
    }

    void TerrainRenderer::shutdown(FrameAllocator &frames)
    {
        for (auto &it : tiles_) frames.release(it.second.ground.vertex_buffer);
        tiles_.clear();
        for (auto *m : {&pine_, &trunk_, &distant_})
        {
            frames.release(m->vertex_buffer);
            frames.release(m->index_buffer);
            *m = {};
        }
        frames.release(grid_indices_);
        grid_indices_ = nullptr;
        for (auto &mat : materials_)
            if (mat) { frames.release(mat->descriptor_set); mat.reset(); }
    }
}
