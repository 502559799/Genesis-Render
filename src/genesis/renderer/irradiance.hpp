#pragma once

#include "renderer/render_ubo.hpp"
#include "rt/cpu_bvh.hpp"
#include <array>
#include <memory>
#include <unordered_map>

namespace Genesis { struct MeshData; }

namespace Genesis::Render
{
    struct AtmosphereStats
    {
        bool active = false;
        uint32_t probes = 0, updated = 0, rays = 0, hits = 0, shadow_rays = 0;
        uint32_t instances = 0, builds = 0, skipped = 0;
        double cpu_ms = 0;
    };

    struct AtmosphereUBO
    {
        GpuMat4 inv_vp;
        GpuVec4 eye_clip, grid, params, layer, sun, light_color;
        std::array<GpuVec4, 864> probes;
    };
    static_assert(sizeof(AtmosphereUBO) == 13984, "Match post/atmosphere.frag, below the 16 KiB UBO minimum");

    // A world-space volume. Directional irradiance and visibility are integrated
    // on the CPU; the fullscreen resolve interpolates eight neighbouring probes.
    class IrradianceVolume
    {
    public:
        static constexpr int count = 6*3*6;
        void begin(uint64_t revision, Math::Vec3 center, float spacing);
        void add(std::shared_ptr<const MeshData> mesh, const Math::Mat4 &model,
                 Math::Vec3 albedo, Math::Vec3 emission);
        void update(const GpuLight *lights, uint32_t light_count, uint32_t budget, AtmosphereStats &stats);
        const auto &data() const { return data_; }
        Math::Vec3 origin() const { return origin_; }
        float spacing() const { return spacing_; }

    private:
        struct Object
        {
            std::shared_ptr<const MeshData> mesh;
            Math::Mat4 model;
            Math::Vec3 albedo, emission;
        };
        void trace(int index, AtmosphereStats &stats);
        std::unordered_map<const MeshData *, std::unique_ptr<RT::BLAS>> meshes_;
        RT::TLAS scene_;
        std::vector<Object> objects_, incoming_;
        std::vector<GpuLight> lights_;
        std::array<GpuVec4, count*8> data_{};
        Math::Vec3 origin_{0.f};
        float spacing_ = 0;
        uint64_t revision_ = 0;
        uint32_t cursor_ = 0, remaining_ = 0, valid_ = 0, skipped_ = 0;
    };
}
