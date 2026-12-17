#include "renderer/irradiance.hpp"
#include "resource/resource_types.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace Genesis::Render
{
    using namespace Math;

    void IrradianceVolume::begin(uint64_t revision, Vec3 center, float spacing)
    {
        spacing = std::clamp(spacing, 0.5f, 12.f);
        const auto start = center - Vec3(2.5f,1.f,2.5f)*spacing;
        if (revision != revision_ || start != origin_ || spacing != spacing_)
        {
            if (revision != revision_)
            {
                scene_.clear();
                objects_.clear();
                meshes_.clear();
            }
            revision_ = revision;
            origin_ = start;
            spacing_ = spacing;
            data_ = {};
            valid_ = cursor_ = 0;
            remaining_ = count;
        }
        incoming_.clear();
        skipped_ = 0;
    }

    void IrradianceVolume::add(std::shared_ptr<const MeshData> mesh, const Mat4 &model,
                               Vec3 albedo, Vec3 emission)
    {
        if (!mesh || mesh->vertices.empty() || mesh->indices.empty() ||
            std::abs(dot(model.xAxis(),cross(model.yAxis(),model.zAxis()))) < 1e-10f)
        {
            ++skipped_;
            return;
        }
        incoming_.push_back({std::move(mesh), model, albedo, emission});
    }

    void IrradianceVolume::update(const GpuLight *lights, uint32_t lightCount, uint32_t budget,
                                  AtmosphereStats &stats)
    {
        const auto start = std::chrono::steady_clock::now();
        bool rebuild = incoming_.size() != objects_.size();
        bool moved = false;
        bool relight = lightCount != lights_.size() ||
            (lightCount && std::memcmp(lights_.data(),lights,lightCount*sizeof(GpuLight)) != 0);
        if (!rebuild)
            for (size_t i=0;i<incoming_.size();++i)
            {
                const auto &a = objects_[i], &b = incoming_[i];
                rebuild |= a.mesh != b.mesh;
                moved |= std::memcmp(a.model.m,b.model.m,sizeof(a.model.m)) != 0;
                relight |= a.albedo != b.albedo || a.emission != b.emission;
            }
        if (rebuild || moved)
        {
            std::unordered_map<const MeshData *,std::unique_ptr<RT::BLAS>> next;
            std::vector<RT::Instance> instances;
            for (size_t i=0;i<incoming_.size();++i)
            {
                const auto &o = incoming_[i];
                const auto *mesh = o.mesh.get();
                auto &blas = next[mesh];
                if (!blas)
                {
                    auto old = meshes_.find(mesh);
                    if (old != meshes_.end()) blas = std::move(old->second);
                    else
                    {
                        blas = std::make_unique<RT::BLAS>();
                        blas->build(mesh->vertices.data(), sizeof(Vertex), mesh->vertices.size(),
                                    mesh->indices.data(),mesh->indices.size());
                        ++stats.builds;
                    }
                }
                if (blas->valid())
                    instances.emplace_back(blas.get(),o.model,o.model.inversed(),~0u,i);
            }
            if (instances.empty()) scene_.clear();
            else if ((rebuild || !scene_.update(instances)) && !scene_.rebuild(instances)) scene_.clear();
            meshes_.swap(next);
        }
        if (rebuild || moved || relight)
        {
            if (lightCount) lights_.assign(lights,lights+lightCount);
            else lights_.clear();
            // Keep the cursor moving even with animated lights. Resetting it
            // every frame would starve all probes beyond the first batch.
            remaining_ = count;
        }
        objects_.swap(incoming_);
        incoming_.clear();
        stats.instances = uint32_t(scene_.instances().size());
        stats.skipped = skipped_+uint32_t(objects_.size())-stats.instances;
        if (stats.instances == 0)
        {
            if (valid_) data_ = {};
            valid_ = remaining_ = 0;
        }
        stats.updated = std::min(remaining_,std::clamp(budget,1u,36u));
        for (uint32_t i=0;i<stats.updated;++i)
        {
            // 37 and 108 are coprime. Spread partial updates across all layers.
            trace((cursor_*37)%count,stats);
            cursor_ = (cursor_+1)%count;
        }
        remaining_ -= stats.updated;
        valid_ = std::min(uint32_t(count),valid_+stats.updated);
        stats.probes = valid_;
        stats.cpu_ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    }

    void IrradianceVolume::trace(int index, AtmosphereStats &stats)
    {
        const Vec3 p = origin_+Vec3(float(index%6),float(index/6%3),float(index/18))*spacing_;
        Vec3 sum[6]{};
        float irradianceWeight[6]{}, depthWeight[6]{}, first[6]{}, second[6]{};
        constexpr int rays = 64;
        const float epsilon = spacing_*0.002f;
        for (int i=0;i<rays;++i)
        {
            const float y = 1.f-(2.f*i+1.f)/rays;
            const float r = std::sqrt(1.f-y*y), angle = i*2.39996323f + index*0.37f;
            const Vec3 dir(r*std::cos(angle),y,r*std::sin(angle));
            RT::Hit hit;
            float distance = 2.f;
            Vec3 light(0.f);
            ++stats.rays;
            if (scene_.rayCast({p,dir,epsilon,spacing_*6.f},hit))
            {
                ++stats.hits;
                distance = std::min(2.f,hit.t/spacing_);
                const auto &obj = objects_[hit.userData];
                const auto normal = dot(hit.normal,dir)>0.f ? -hit.normal : hit.normal;
                light = obj.emission;
                for (const auto &l : lights_)
                {
                    Vec3 L(-l.direction_cone.x,-l.direction_cone.y,-l.direction_cone.z);
                    float far = 1000.f, falloff = 1.f;
                    if (l.type_params.x>0.5f)
                    {
                        const auto &a = l.position_range;
                        Vec3 delta = Vec3(a.x,a.y,a.z)-hit.position;
                        far = length(delta);
                        if (far<=2.f*epsilon || (a.w>0.f && far>=a.w)) continue;
                        const Vec3 toLight = delta/far;
                        const float window = a.w>0.f ? 1.f-std::pow(far/a.w,4.f) : 1.f;
                        falloff = window*window/std::max(0.04f,far*far);
                        if (l.type_params.x>1.5f)
                            falloff *= saturate((dot(toLight,L)-l.type_params.z)/
                                                std::max(0.001f,l.type_params.y-l.type_params.z));
                        L = toLight;
                    }
                    float cosine = dot(normal,L);
                    if (cosine<=0.f || falloff<=0.f || l.color_intensity.w<=0.f) continue;
                    ++stats.shadow_rays;
                    if (scene_.rayAny({hit.position+normal*epsilon,L,epsilon,far-epsilon})) continue;
                    const auto &c = l.color_intensity;
                    light += obj.albedo*Vec3(c.x,c.y,c.z)*(cosine*falloff*c.w*0.31830989f);
                }
                light = min(max(light,Vec3(0.f)),Vec3(24.f));
            }
            for (int axis=0;axis<3;++axis)
            {
                const int k = axis+(dir[axis]<0.f ? 3 : 0);
                const float w = std::abs(dir[axis]);
                sum[k] += light*w;
                irradianceWeight[k] += w;
                const float narrow = w*w*w*w;
                depthWeight[k] += narrow;
                first[k] += narrow*distance;
                second[k] += narrow*distance*distance;
            }
        }
        auto *out = &data_[8*index];
        for (int i=0;i<6;++i)
            out[i] = GpuVec4::from(sum[i]/irradianceWeight[i], first[i]/depthWeight[i]);
        for (int i : {0,3})
            out[6+i/3] = GpuVec4(second[i]/depthWeight[i],second[i+1]/depthWeight[i+1],
                                 second[i+2]/depthWeight[i+2],1.f);
    }
}
