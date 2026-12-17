#include "game/terrain.hpp"
#include <algorithm>
#include <cmath>
#include <set>

namespace Genesis::ECS
{
    namespace
    {
        constexpr int N = TerrainTile::cells;

        // Fixed integer hashing keeps the same landscape across evictions.
        float random01(int x, int z, unsigned seed)
        {
            unsigned v = unsigned(x) * 0x9e3779b9u ^ unsigned(z) * 0x85ebca6bu ^ seed;
            v = (v ^ (v >> 16)) * 0x7feb352du;
            v = (v ^ (v >> 15)) * 0x846ca68bu;
            return float((v ^ (v >> 16)) >> 8) / 16777216.f;
        }

        float noise(float x, float z, unsigned seed)
        {
            const int i = int(std::floor(x)), j = int(std::floor(z));
            auto fade = [](float t) { return t*t*(3.f - 2.f*t); };
            const float u = fade(x-i), v = fade(z-j);
            auto row = [&](int y) { return random01(i,y,seed)*(1-u) + random01(i+1,y,seed)*u; };
            return row(j)*(1-v) + row(j+1)*v - .5f;
        }
    }

    TileCoord Terrain3DComponent::coordinate(Math::Vec3 p) const
    {
        auto cell = [](float x) {
            return std::isfinite(x) ? int(std::floor(std::clamp(x, -1.e6f, 1.e6f) / N)) : 0;
        };
        return {cell(p.x - origin.x), cell(p.z - origin.z)};
    }

    int TerrainTile::treeCount(int density) const
    {
        return int(std::lower_bound(trees.begin(),trees.end(),density,[](const Tree &tree,int n) {
            return tree.rank < n;
        }) - trees.begin());
    }

    float TerrainTile::height(int x, int z, float u, float v) const
    {
        const auto h = [&](int i, int j) { return surface.vertices[j*(N+1)+i].position[1]; };
        const float b = h(x+1,z), c = h(x,z+1);
        return u+v <= 1 ? h(x,z)*(1-u-v) + b*u + c*v
                        : h(x+1,z+1)*(u+v-1) + b*(1-v) + c*(1-u);
    }

    std::shared_ptr<const TerrainTile> Terrain3DComponent::generate(TileCoord key) const
    {
        auto tile = std::make_shared<TerrainTile>();
        auto &mesh = tile->surface;
        const int ox = key.first*N, oz = key.second*N;
        // Sample a one-cell halo for continuous normals on every shared edge.
        float h[N+3][N+3];
        for (int z = -1; z <= N+1; ++z)
            for (int x = -1; x <= N+1; ++x)
            {
                const float a = float(ox+x), b = float(oz+z);
                h[z+1][x+1] = amplitude * (1.7f*noise(a/17,b/17,seed) +
                    .44f*noise(a/8,b/8,seed+19u) + .10f*noise(a/3,b/3,seed+23u));
            }
        mesh.vertices.reserve((N+1)*(N+1));
        mesh.indices.reserve(N*N*6);
        for (int z = 0; z <= N; ++z)
            for (int x = 0; x <= N; ++x)
            {
                const float dx = h[z+1][x+2]-h[z+1][x], dz = h[z+2][x+1]-h[z][x+1];
                auto normal = Math::normalize(Math::Vec3(-dx, 2.f, -dz));
                auto tangent = Math::normalize(Math::Vec3(2.f, dx, 0.f));
                Vertex v;
                const Math::Vec3 pos = origin + Math::Vec3(float(ox+x), h[z+1][x+1], float(oz+z));
                for (int k = 0; k < 3; ++k)
                {
                    v.position[k] = pos[k];
                    v.normal[k] = normal[k];
                    v.tangent[k] = tangent[k];
                }
                v.tangent[3] = -1;
                // Map moisture and steepness into the shared terrain palette.
                const float variation = noise(float(ox+x)/5,float(oz+z)/5,seed+29u);
                v.uv0[0] = Math::saturate(.5f + variation*.85f + h[z+1][x+1]*.12f);
                v.uv0[1] = Math::saturate((1.f-normal.y)*5.f);
                mesh.bounds.expand(pos);
                const uint32_t i = uint32_t(mesh.vertices.size());
                mesh.vertices.push_back(v);
                if (x < N && z < N)
                    mesh.indices.insert(mesh.indices.end(), {i,i+N+1,i+1, i+1,i+N+1,i+N+2});
            }

        // Stratified candidates, one per 2x2 cell. Density changes keep the
        // positions of surviving trees fixed. Reject steep slopes.
        for (int j = 0; j < N; j += 2)
            for (int i = 0; i < N; i += 2)
            {
                auto r = [&](unsigned n) { return random01(ox+i, oz+j, unsigned(seed)+n); };
                float x = i + .25f + r(42)*1.5f, z = j + .25f + r(43)*1.5f;
                int a = int(x), b = int(z);
                if (mesh.vertices[b*(N+1)+a].normal[1] < .88f) continue;
                const float y = tile->height(a,b,x-a,z-b);
                tile->trees.push_back({{origin.x+ox+x, y, origin.z+oz+z}, .7f + r(44)*.9f, int(r(45)*4), int(r(41)*64)});
            }
        // A density edit only changes a prefix of this stable ordering.
        std::sort(tile->trees.begin(),tile->trees.end(),[](const auto &a,const auto &b) { return a.rank < b.rank; });
        return tile;
    }
}

namespace Genesis::Game
{
    using namespace ECS;

    static Math::Vec3 worldOrigin(World &world, Entity e)
    {
        Math::Vec3 p(0.f);
        for (; e.valid(); e = world.parentOf(e))
            if (auto *t = world.getComponent<TransformComponent>(e))
                p = t->position + t->rotation.rotate(p * t->scale);
        return p;
    }

    void TerrainSystem::update(World &world, float)
    {
        const auto *pool = static_cast<const World &>(world).pool<Terrain3DComponent>();
        if (!pool || !pool->count()) return;
        Math::Vec3 camera(0.f);
        bool found = false;
        world.each<CameraComponent>([&](Entity e, CameraComponent &cam) {
            if (!found && cam.active && world.hasComponent<TransformComponent>(e))
            {
                camera = worldOrigin(world, e);
                found = true;
            }
        });
        world.each<Terrain3DComponent>([&](Entity e, Terrain3DComponent &t) {
            const auto origin = worldOrigin(world, e);
            t.loaded = t.evicted = t.pending = t.visible_tiles = t.trees = 0;
            if (!t.enabled || t.cached_seed != t.seed || t.cached_amplitude != t.amplitude ||
                Math::lengthSquared(origin-t.origin) > 0)
            {
                t.evicted = int(t.resident.size());
                t.resident.clear();
                t.cached_seed = t.seed;
                t.cached_amplitude = t.amplitude;
                t.origin = origin;
            }
            if (!t.enabled) { t.total_evicted += t.evicted; return; }
            t.center = t.coordinate(camera);
            const auto [cx,cz] = t.center;
            const int radius = std::clamp(t.radius, 1, 4);
            auto distance = [&](TileCoord p) { return std::max(std::abs(p.first-cx), std::abs(p.second-cz)); };
            std::set<TileCoord> pins;
            if (t.collision)
                world.view<RigidBodyComponent, TransformComponent>([&](Entity id, auto &rb, auto &tr) {
                    if (!rb.active || rb.type == BodyType::Static) return;
                    auto *col = world.getComponent<ColliderComponent>(id);
                    if (!col || col->is_trigger) return;
                    const auto pos = tr.position + tr.rotation.rotate(col->center);
                    float span = col->shape == ColliderShape::Box ? Math::length(col->half_extents * tr.scale)
                        : col->radius * std::max({std::abs(tr.scale.x),std::abs(tr.scale.y),std::abs(tr.scale.z)});
                    if (col->shape == ColliderShape::Capsule) span += .5f * col->height * std::abs(tr.scale.y);
                    const auto margin = Math::Vec3(std::clamp(span+.25f, .25f, 16.f));
                    auto lo = t.coordinate(pos-margin), hi = t.coordinate(pos+margin);
                    for (int z=lo.second; z<=hi.second; ++z)
                        for (int x=lo.first; x<=hi.first; ++x) pins.emplace(x,z);
                });
            for (auto it = t.resident.begin(); it != t.resident.end();)
                if (distance(it->first) > radius && !pins.count(it->first))
                {
                    it = t.resident.erase(it);
                    ++t.evicted;
                }
                else ++it;
            auto load = [&](TileCoord p) {
                if (t.resident.count(p)) return;
                t.resident.emplace(p, Terrain3DComponent::Entry{t.generate(p), false});
                ++t.loaded;
            };
            // Never leave an active body without support while streaming.
            for (auto p : pins) load(p);
            int remaining = std::clamp(t.budget, 1, 12);
            for (int ring=0; ring<=radius && remaining; ++ring)
                for (int z=cz-ring; z<=cz+ring && remaining; ++z)
                    for (int x=cx-ring; x<=cx+ring && remaining; ++x)
                        if (distance({x,z}) == ring && !t.resident.count({x,z}))
                        {
                            load({x,z});
                            --remaining;
                        }
            for (auto &entry : t.resident)
            {
                entry.second.visible = distance(entry.first) <= radius;
                if (!entry.second.visible) continue;
                ++t.visible_tiles;
                if (t.vegetation) t.trees += entry.second.tile->treeCount(t.density);
            }
            t.pending = (2*radius+1)*(2*radius+1) - t.visible_tiles;
            t.total_loaded += t.loaded;
            t.total_evicted += t.evicted;
        });
    }
}
