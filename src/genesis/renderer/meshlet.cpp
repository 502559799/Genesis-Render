/*
 * Genesis Render - P1-6 Mesh / Task Shader & Meshlet Rendering Pipeline
 */
#include "renderer/meshlet.hpp"
#include "renderer/render_internal.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#include "renderer/shaders/generated/meshlet_native_shaders.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace Genesis
{
    namespace Render
    {
        namespace
        {
            uint32_t nextPow2(uint32_t v, uint32_t min_v)
            {
                uint32_t cap = std::max(min_v, 1u);
                while (cap < v && cap < (1u << 28)) cap <<= 1u;
                return std::max(cap, v);
            }

            uint64_t edgeKey(uint32_t a, uint32_t b)
            {
                const uint32_t lo = std::min(a, b);
                const uint32_t hi = std::max(a, b);
                return (uint64_t(lo) << 32) | uint64_t(hi);
            }

            float maxAbsScale(const Math::Mat4 &m)
            {
                const float sx = Math::length(Math::Vec3(m.m[0], m.m[1], m.m[2]));
                const float sy = Math::length(Math::Vec3(m.m[4], m.m[5], m.m[6]));
                const float sz = Math::length(Math::Vec3(m.m[8], m.m[9], m.m[10]));
                return std::max({sx, sy, sz, 1e-4f});
            }

            bool hasNegativeDeterminant(const Math::Mat4 &m)
            {
                const Math::Vec3 x(m.m[0], m.m[1], m.m[2]);
                const Math::Vec3 y(m.m[4], m.m[5], m.m[6]);
                const Math::Vec3 z(m.m[8], m.m[9], m.m[10]);
                return Math::dot(Math::cross(x, y), z) < 0.0f;
            }

            // Each prepared item occupies 16 uint32 words (64 bytes) in the emulation indirect buffer:
            //   [0..4] = DrawIndexedIndirectCommand (20 bytes)
            //   [5]    = visible_meshlets
            //   [6]    = frustum_culled
            //   [7]    = cone_culled
            //   [8]    = emitted_triangles
            static constexpr uint32_t kIndirectWordsPerItem = 16;
        } // namespace

        //==================================================================
        // Pure CPU Meshlet Builder (spatially coherent 64v / 124t clusters)
        //==================================================================
        MeshletBuildResult buildMeshlets(const MeshData &mesh)
        {
            MeshletBuildResult out;
            const uint32_t vert_count = (uint32_t)mesh.vertices.size();
            const uint32_t tri_count = (uint32_t)(mesh.indices.size() / 3u);
            if (vert_count == 0 || tri_count == 0) return out;

            std::vector<Math::Vec3> tri_center(tri_count, Math::Vec3(0.0f));
            std::vector<Math::Vec3> tri_normal(tri_count, Math::Vec3(0.0f, 1.0f, 0.0f));
            std::vector<uint8_t> tri_valid_normal(tri_count, 0);

            // Build edge-to-triangle adjacency for fast spatially coherent cluster growth.
            std::unordered_map<uint64_t, uint32_t> edge_first;
            edge_first.reserve((size_t)tri_count * 2);
            std::vector<std::vector<uint32_t>> adj(tri_count);

            for (uint32_t t = 0; t < tri_count; ++t)
            {
                const uint32_t i0 = mesh.indices[t * 3u + 0u];
                const uint32_t i1 = mesh.indices[t * 3u + 1u];
                const uint32_t i2 = mesh.indices[t * 3u + 2u];
                if (i0 >= vert_count || i1 >= vert_count || i2 >= vert_count) continue;
                const Math::Vec3 p0(mesh.vertices[i0].position[0], mesh.vertices[i0].position[1], mesh.vertices[i0].position[2]);
                const Math::Vec3 p1(mesh.vertices[i1].position[0], mesh.vertices[i1].position[1], mesh.vertices[i1].position[2]);
                const Math::Vec3 p2(mesh.vertices[i2].position[0], mesh.vertices[i2].position[1], mesh.vertices[i2].position[2]);
                tri_center[t] = (p0 + p1 + p2) * (1.0f / 3.0f);
                const Math::Vec3 cr = Math::cross(p1 - p0, p2 - p0);
                const float cr_len = Math::length(cr);
                if (cr_len > 1e-8f)
                {
                    tri_normal[t] = cr / cr_len;
                    tri_valid_normal[t] = 1;
                }
                const uint64_t edges[3] = {edgeKey(i0, i1), edgeKey(i1, i2), edgeKey(i2, i0)};
                for (uint64_t ek : edges)
                {
                    auto it = edge_first.find(ek);
                    if (it == edge_first.end())
                    {
                        edge_first.emplace(ek, t);
                    }
                    else if (it->second != t)
                    {
                        adj[t].push_back(it->second);
                        adj[it->second].push_back(t);
                    }
                }
            }

            std::vector<uint8_t> used(tri_count, 0);
            std::vector<int32_t> vert_to_local(vert_count, -1);
            std::vector<uint32_t> local_verts;
            local_verts.reserve(kMaxMeshletVertices);
            std::vector<uint32_t> local_tris;
            local_tris.reserve(kMaxMeshletTriangles);
            std::vector<uint32_t> frontier;
            frontier.reserve(256);
            std::vector<uint8_t> in_frontier(tri_count, 0);
            std::vector<uint32_t> touched_frontier;
            touched_frontier.reserve(256);

            uint32_t scan_seed = 0;
            uint32_t remaining = tri_count;
            out.meshlets.reserve((tri_count + kMaxMeshletTriangles - 1u) / kMaxMeshletTriangles + 16u);
            out.meshlet_triangles_packed.reserve(tri_count);
            out.meshlet_vertices.reserve(vert_count + vert_count / 3u);
            out.expanded_vertices.reserve(vert_count + vert_count / 3u);

            while (remaining > 0)
            {
                while (scan_seed < tri_count && used[scan_seed]) ++scan_seed;
                if (scan_seed >= tri_count) break;

                local_verts.clear();
                local_tris.clear();
                for (uint32_t f : touched_frontier) in_frontier[f] = 0;
                touched_frontier.clear();
                frontier.clear();

                Math::Vec3 cluster_center = tri_center[scan_seed];
                auto addTri = [&](uint32_t t) -> bool {
                    const uint32_t i0 = mesh.indices[t * 3u + 0u];
                    const uint32_t i1 = mesh.indices[t * 3u + 1u];
                    const uint32_t i2 = mesh.indices[t * 3u + 2u];
                    if (i0 >= vert_count || i1 >= vert_count || i2 >= vert_count)
                    {
                        used[t] = 1;
                        --remaining;
                        return true;
                    }
                    uint32_t new_v = 0;
                    if (vert_to_local[i0] < 0) ++new_v;
                    if (vert_to_local[i1] < 0 && i1 != i0) ++new_v;
                    if (vert_to_local[i2] < 0 && i2 != i0 && i2 != i1) ++new_v;
                    if (local_verts.size() + new_v > kMaxMeshletVertices || local_tris.size() >= kMaxMeshletTriangles)
                        return false;

                    auto mapV = [&](uint32_t v) -> uint32_t {
                        if (vert_to_local[v] < 0)
                        {
                            vert_to_local[v] = (int32_t)local_verts.size();
                            local_verts.push_back(v);
                        }
                        return (uint32_t)vert_to_local[v];
                    };
                    const uint32_t l0 = mapV(i0);
                    const uint32_t l1 = mapV(i1);
                    const uint32_t l2 = mapV(i2);
                    const uint32_t packed = (l0 & 0xFFu) | ((l1 & 0xFFu) << 8u) | ((l2 & 0xFFu) << 16u);
                    out.meshlet_triangles_packed.push_back(packed);
                    local_tris.push_back(t);
                    used[t] = 1;
                    --remaining;
                    cluster_center = cluster_center + (tri_center[t] - cluster_center) * (1.0f / (float)local_tris.size());

                    for (uint32_t nb : adj[t])
                    {
                        if (!used[nb] && !in_frontier[nb])
                        {
                            in_frontier[nb] = 1;
                            frontier.push_back(nb);
                            touched_frontier.push_back(nb);
                        }
                    }
                    return true;
                };

                const uint32_t tri_offset = (uint32_t)out.meshlet_triangles_packed.size();
                addTri(scan_seed);

                while (local_tris.size() < kMaxMeshletTriangles && local_verts.size() <= kMaxMeshletVertices && !frontier.empty())
                {
                    // Pick frontier triangle that reuses the most existing cluster vertices,
                    // breaking ties by proximity to cluster centroid.
                    int best_pos = -1;
                    int best_new = 4;
                    float best_dist2 = 1e30f;
                    const size_t limit = std::min<size_t>(frontier.size(), 64u);
                    for (size_t k = 0; k < limit; ++k)
                    {
                        const uint32_t t = frontier[k];
                        if (used[t]) continue;
                        const uint32_t i0 = mesh.indices[t * 3u + 0u];
                        const uint32_t i1 = mesh.indices[t * 3u + 1u];
                        const uint32_t i2 = mesh.indices[t * 3u + 2u];
                        int nv = 0;
                        if (i0 < vert_count && vert_to_local[i0] < 0) ++nv;
                        if (i1 < vert_count && vert_to_local[i1] < 0 && i1 != i0) ++nv;
                        if (i2 < vert_count && vert_to_local[i2] < 0 && i2 != i0 && i2 != i1) ++nv;
                        if (local_verts.size() + (size_t)nv > kMaxMeshletVertices) continue;
                        const float d2 = Math::lengthSquared(tri_center[t] - cluster_center);
                        if (nv < best_new || (nv == best_new && d2 < best_dist2))
                        {
                            best_new = nv;
                            best_dist2 = d2;
                            best_pos = (int)k;
                        }
                    }
                    if (best_pos < 0) break;
                    const uint32_t chosen = frontier[(size_t)best_pos];
                    frontier[(size_t)best_pos] = frontier.back();
                    frontier.pop_back();
                    if (!addTri(chosen)) break;
                }

                if (local_tris.empty())
                {
                    for (uint32_t v : local_verts) vert_to_local[v] = -1;
                    continue;
                }

                // Compute local bounding sphere
                Math::Vec3 min_p(1e30f), max_p(-1e30f);
                for (uint32_t v : local_verts)
                {
                    const auto &p = mesh.vertices[v].position;
                    min_p.x = std::min(min_p.x, p[0]); max_p.x = std::max(max_p.x, p[0]);
                    min_p.y = std::min(min_p.y, p[1]); max_p.y = std::max(max_p.y, p[1]);
                    min_p.z = std::min(min_p.z, p[2]); max_p.z = std::max(max_p.z, p[2]);
                }
                const Math::Vec3 b_center = (min_p + max_p) * 0.5f;
                float max_r2 = 0.0f;
                for (uint32_t v : local_verts)
                {
                    const Math::Vec3 pv(mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2]);
                    max_r2 = std::max(max_r2, Math::lengthSquared(pv - b_center));
                }
                const float b_radius = std::max(std::sqrt(max_r2), 1e-4f);

                // Compute conservative normal cone for backface culling
                Math::Vec3 axis_sum(0.0f);
                uint32_t valid_n = 0;
                for (uint32_t t : local_tris)
                {
                    if (tri_valid_normal[t])
                    {
                        axis_sum += tri_normal[t];
                        ++valid_n;
                    }
                }
                Math::Vec3 cone_axis(0.0f, 1.0f, 0.0f);
                float cone_cutoff = 1.0f;
                if (valid_n > 0 && Math::lengthSquared(axis_sum) > 1e-8f)
                {
                    cone_axis = Math::normalize(axis_sum);
                    float min_dot = 1.0f;
                    for (uint32_t t : local_tris)
                    {
                        if (tri_valid_normal[t])
                            min_dot = std::min(min_dot, Math::dot(tri_normal[t], cone_axis));
                    }
                    // Conservative sin(half_angle): valid only when all normals stay well inside one hemisphere.
                    if (min_dot > 0.1f)
                        cone_cutoff = std::sqrt(std::max(0.0f, 1.0f - min_dot * min_dot));
                }

                const uint32_t mid = (uint32_t)out.meshlets.size();
                const uint32_t vert_offset = (uint32_t)out.meshlet_vertices.size();
                for (uint32_t v : local_verts)
                {
                    out.meshlet_vertices.push_back(v);
                    const Vertex &src = mesh.vertices[v];
                    MeshletEmuVertex ev{};
                    std::memcpy(ev.position, src.position, sizeof(ev.position));
                    std::memcpy(ev.normal, src.normal, sizeof(ev.normal));
                    std::memcpy(ev.tangent, src.tangent, sizeof(ev.tangent));
                    std::memcpy(ev.uv0, src.uv0, sizeof(ev.uv0));
                    std::memcpy(ev.uv1, src.uv1, sizeof(ev.uv1));
                    ev.meshlet_bounds[0] = b_center.x;
                    ev.meshlet_bounds[1] = b_center.y;
                    ev.meshlet_bounds[2] = b_center.z;
                    ev.meshlet_bounds[3] = b_radius;
                    ev.meshlet_cone[0] = cone_axis.x;
                    ev.meshlet_cone[1] = cone_axis.y;
                    ev.meshlet_cone[2] = cone_axis.z;
                    ev.meshlet_cone[3] = cone_cutoff;
                    ev.meshlet_meta[0] = (float)mid;
                    ev.meshlet_meta[1] = 0.0f;
                    ev.meshlet_meta[2] = 0.0f;
                    ev.meshlet_meta[3] = 0.0f;
                    out.expanded_vertices.push_back(ev);
                    vert_to_local[v] = -1;
                }

                GpuMeshlet gm{};
                gm.vertex_offset = vert_offset;
                gm.triangle_offset = tri_offset;
                gm.vertex_count = (uint32_t)local_verts.size();
                gm.triangle_count = (uint32_t)local_tris.size();
                gm.bounds_center[0] = b_center.x;
                gm.bounds_center[1] = b_center.y;
                gm.bounds_center[2] = b_center.z;
                gm.bounds_radius = b_radius;
                gm.cone_apex[0] = b_center.x;
                gm.cone_apex[1] = b_center.y;
                gm.cone_apex[2] = b_center.z;
                gm.cone_cutoff = cone_cutoff;
                gm.cone_axis[0] = cone_axis.x;
                gm.cone_axis[1] = cone_axis.y;
                gm.cone_axis[2] = cone_axis.z;
                gm.meshlet_id = (float)mid;
                out.meshlets.push_back(gm);
                out.total_triangles += gm.triangle_count;
            }
            return out;
        }

        MeshletCullOutcome evaluateMeshletCull(const GpuMeshlet &m, const Math::Mat4 &model,
                                               const Math::Mat4 &normal_matrix, float max_scale,
                                               const Math::Frustum &frustum, const Math::Vec3 &cull_camera,
                                               bool frustum_cull, bool cone_cull)
        {
            const Math::Vec3 world_center = model.transformPoint(
                Math::Vec3(m.bounds_center[0], m.bounds_center[1], m.bounds_center[2]));
            const float world_radius = m.bounds_radius * std::max(max_scale, 1e-4f);

            if (frustum_cull && world_radius > 0.0f)
            {
                if (!frustum.intersectsSphere(world_center, world_radius))
                    return MeshletCullOutcome::FrustumCulled;
            }
            if (cone_cull && m.cone_cutoff < 0.999f)
            {
                Math::Vec3 axis(
                    normal_matrix.m[0] * m.cone_axis[0] + normal_matrix.m[4] * m.cone_axis[1] + normal_matrix.m[8] * m.cone_axis[2],
                    normal_matrix.m[1] * m.cone_axis[0] + normal_matrix.m[5] * m.cone_axis[1] + normal_matrix.m[9] * m.cone_axis[2],
                    normal_matrix.m[2] * m.cone_axis[0] + normal_matrix.m[6] * m.cone_axis[1] + normal_matrix.m[10] * m.cone_axis[2]);
                if (Math::lengthSquared(axis) > 1e-8f)
                {
                    axis = Math::normalize(axis);
                    const Math::Vec3 v = world_center - cull_camera;
                    const float dist = Math::length(v);
                    if (Math::dot(v, axis) >= m.cone_cutoff * dist + world_radius)
                        return MeshletCullOutcome::ConeCulled;
                }
            }
            return MeshletCullOutcome::Visible;
        }

        //==================================================================
        // MeshletRenderer
        //==================================================================
        MeshletRenderer::~MeshletRenderer()
        {
            shutdown();
        }

        bool MeshletRenderer::isEligible(const RenderItem &item)
        {
            if (!item.mesh || !item.material || !item.cpu_mesh) return false;
            if (!item.mesh->vertex_buffer || !item.mesh->index_buffer || item.mesh->index_count < 3) return false;
            if (item.material->virtualBaseColor() || item.material->isTransparent() || item.material->usesPhysicalLayout()) return false;
            if (item.cpu_vertices && item.cpu_vertex_count > 0) return false;
            if (item.vertex_buffer_override != nullptr) return false;
            if (item.mesh->use_animated_vertex_buffer && item.mesh->animated_vertex_buffer) return false;
            return !item.cpu_mesh->vertices.empty() && item.cpu_mesh->indices.size() >= 3;
        }

        bool MeshletRenderer::initialize(RHI::RHIDevice *device, FrameAllocator *frames, PipelineCache *pipelines,
                                         RHI::RHIResourceLayout *mesh_layout)
        {
            shutdown();
            if (!device || !frames || !pipelines || !mesh_layout) return false;
            device_ = device;
            frames_ = frames;
            pipelines_ = pipelines;
            mesh_layout_ = mesh_layout;

            const RHI::DeviceInfo &info = device_->info();
            native_mesh_path_ = info.supports_mesh_shader && info.supports_task_shader &&
                                (info.backend == RHI::BackendType::Metal || info.backend == RHI::BackendType::Vulkan);
            compute_path_ = info.supports_compute && info.supports_indirect_draw;

            if (!native_mesh_path_ && !info.supports_indirect_draw)
            {
                GEN_LOG_WARN("[Meshlet] neither mesh shaders nor indirect draw available");
                return false;
            }

            const uint32_t slot_count = std::max(1u, frames_->slotCount());
            slots_.resize(slot_count);

            if (native_mesh_path_)
            {
                // Build native Task/Object + Mesh + Fragment layout compatible with set 0 & set 1
                RHI::ResourceLayoutDesc nl;
                nl.name = "meshlet.native";
                for (const RHI::ResourceBinding &b : mesh_layout->desc().bindings)
                {
                    if (b.set == 0 || b.set == 1)
                    {
                        RHI::ResourceBinding nb = b;
                        nb.stages |= (uint32_t)RHI::ShaderStageFlagBits::Task | (uint32_t)RHI::ShaderStageFlagBits::Mesh;
                        nl.bindings.push_back(nb);
                    }
                }
                const uint32_t tm_stages = (uint32_t)RHI::ShaderStageFlagBits::Task | (uint32_t)RHI::ShaderStageFlagBits::Mesh;
                auto mk = [&](uint32_t binding, RHI::ResourceType type, const char *name, bool ro) {
                    RHI::ResourceBinding b;
                    b.set = 2;
                    b.binding = binding;
                    b.type = type;
                    b.stages = tm_stages;
                    b.name = name;
                    b.read_only = ro;
                    return b;
                };
                nl.bindings.push_back(mk(0, RHI::ResourceType::UniformBufferDynamic, "GpuMeshletDrawUBO", false));
                nl.bindings.push_back(mk(1, RHI::ResourceType::StorageBuffer, "GpuMeshlets", true));
                nl.bindings.push_back(mk(2, RHI::ResourceType::StorageBuffer, "GpuMeshletVertices", true));
                nl.bindings.push_back(mk(3, RHI::ResourceType::StorageBuffer, "GpuMeshletTriangles", true));
                nl.bindings.push_back(mk(4, RHI::ResourceType::StorageBuffer, "GpuMeshletStats", false));
                nl.bindings.push_back(mk(5, RHI::ResourceType::StorageBuffer, "GpuRawVertices", true));
                native_layout_ = device_->createResourceLayout(nl);
                if (!native_layout_)
                {
                    GEN_LOG_ERROR("[Meshlet] failed to create native meshlet layout");
                    shutdown();
                    return false;
                }
                for (FlightSlot &s : slots_)
                {
                    RHI::BufferDesc sd;
                    sd.size = 16; // 4 x uint32 atomic counters
                    sd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                               (uint32_t)RHI::BufferUsageFlagBits::TransferDst |
                               (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
                    sd.memory_usage = RHI::MemoryUsage::CpuToGpu;
                    sd.name = "meshlet.gpu_stats";
                    s.stats_buf = device_->createBuffer(sd);
                    if (!s.stats_buf)
                    {
                        shutdown();
                        return false;
                    }
                }
            }
            else
            {
                // Emulation graphics layout: set 0 + set 1 shared with mesh_layout_,
                // set 2 binding 0 = GpuMeshletDrawUBO (unified with native Metal/Vulkan path).
                RHI::ResourceLayoutDesc el;
                el.name = "meshlet.emu";
                for (const RHI::ResourceBinding &b : mesh_layout->desc().bindings)
                {
                    if (b.set == 0 || b.set == 1) el.bindings.push_back(b);
                }
                {
                    RHI::ResourceBinding b;
                    b.set = 2;
                    b.binding = 0;
                    b.type = RHI::ResourceType::UniformBufferDynamic;
                    b.stages = (uint32_t)RHI::ShaderStageFlagBits::Vertex;
                    b.name = "GpuMeshletDrawUBO";
                    el.bindings.push_back(b);
                }
                emu_layout_ = device_->createResourceLayout(el);
                emu_draw_set_ = emu_layout_ ? device_->createDescriptorSet(emu_layout_, 2) : nullptr;
                if (!emu_layout_ || !emu_draw_set_)
                {
                    GEN_LOG_ERROR("[Meshlet] failed to create emulation meshlet layout/set");
                    shutdown();
                    return false;
                }
                {
                    RHI::DescriptorBufferInfo info{frames_->uniformBuffer(), 0, sizeof(GpuMeshletDrawUBO)};
                    RHI::WriteDescriptorSet w{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &info, nullptr};
                    emu_draw_set_->write(&w, 1);
                }

                if (compute_path_)
                {
                    // Compute emulation cull layout & pipeline
                    RHI::ResourceLayoutDesc cl;
                    cl.name = "meshlet.cull";
                    auto mk = [](uint32_t binding, RHI::ResourceType type, const char *name) {
                        RHI::ResourceBinding b;
                        b.set = 0;
                        b.binding = binding;
                        b.type = type;
                        b.stages = (uint32_t)RHI::ShaderStageFlagBits::Compute;
                        b.name = name;
                        return b;
                    };
                    cl.bindings = {
                        mk(0, RHI::ResourceType::UniformBufferDynamic, "GpuMeshletDrawUBO"),
                        mk(1, RHI::ResourceType::StorageBuffer, "GpuMeshlets"),
                        mk(2, RHI::ResourceType::StorageBuffer, "GpuMeshletTriangles"),
                        mk(3, RHI::ResourceType::StorageBuffer, "GpuMeshletIndirect"),
                        mk(4, RHI::ResourceType::StorageBuffer, "GpuMeshletOutIndices"),
                    };
                    cull_layout_ = device_->createResourceLayout(cl);
                    if (!cull_layout_)
                    {
                        shutdown();
                        return false;
                    }
                    RHI::ShaderStageDesc cs;
                    if (!detail::fillShaderStage("scene/meshlet_cull.comp", device_->backend(),
                                                 RHI::ShaderStageFlagBits::Compute, cs))
                    {
                        GEN_LOG_ERROR("[Meshlet] missing compute shader scene/meshlet_cull.comp");
                        shutdown();
                        return false;
                    }
                    RHI::PipelineDesc pd;
                    pd.name = "meshlet.cull";
                    pd.is_compute = true;
                    pd.compute_workgroup_x = 64;
                    pd.compute_workgroup_y = 1;
                    pd.compute_workgroup_z = 1;
                    pd.shaders = {cs};
                    pd.resource_layout = cull_layout_->desc();
                    cull_pipeline_ = device_->createPipeline(pd);
                    if (!cull_pipeline_)
                    {
                        GEN_LOG_ERROR("[Meshlet] failed to create meshlet compute cull pipeline");
                        shutdown();
                        return false;
                    }
                }
            }

            initialized_ = true;
            GEN_LOG_INFO("[Meshlet] initialized (%s, slots=%u)", pathName(), slot_count);
            return true;
        }

        void MeshletRenderer::destroyEntry(CachedMeshletGpu &e, bool defer)
        {
            auto dropBuf = [&](RHI::RHIBuffer *&b) {
                if (!b) return;
                if (defer && frames_) frames_->release(b);
                else if (device_) device_->destroyBuffer(b);
                b = nullptr;
            };
            auto dropSet = [&](RHI::RHIDescriptorSet *&ds) {
                if (!ds) return;
                if (defer && frames_) frames_->release(ds);
                else if (device_) device_->destroyDescriptorSet(ds);
                ds = nullptr;
            };
            for (auto *&ds : e.native_draw_sets) dropSet(ds);
            for (auto *&ds : e.compute_cull_sets) dropSet(ds);
            e.native_draw_sets.clear();
            e.compute_cull_sets.clear();
            dropBuf(e.meshlet_buf);
            dropBuf(e.meshlet_vert_buf);
            dropBuf(e.meshlet_tri_buf);
            dropBuf(e.expanded_vb);
        }

        void MeshletRenderer::clearMeshCache()
        {
            for (auto &kv : cache_)
                if (kv.second) destroyEntry(*kv.second, true);
            cache_.clear();
        }

        void MeshletRenderer::shutdown()
        {
            if (device_)
            {
                for (auto &kv : cache_)
                    if (kv.second) destroyEntry(*kv.second, false);
                for (FlightSlot &s : slots_)
                {
                    if (s.stats_buf) device_->destroyBuffer(s.stats_buf);
                    if (s.indirect_buf) device_->destroyBuffer(s.indirect_buf);
                    if (s.out_indices_buf) device_->destroyBuffer(s.out_indices_buf);
                }
                for (auto &kv : native_pipelines_)
                    if (kv.second) device_->destroyPipeline(kv.second);
                if (cull_pipeline_) device_->destroyPipeline(cull_pipeline_);
                if (cull_layout_) device_->destroyResourceLayout(cull_layout_);
                if (emu_draw_set_) device_->destroyDescriptorSet(emu_draw_set_);
                if (emu_layout_) device_->destroyResourceLayout(emu_layout_);
                if (native_layout_) device_->destroyResourceLayout(native_layout_);
            }
            cache_.clear();
            slots_.clear();
            native_pipelines_.clear();
            cull_pipeline_ = nullptr;
            cull_layout_ = nullptr;
            emu_draw_set_ = nullptr;
            emu_layout_ = nullptr;
            native_layout_ = nullptr;
            device_ = nullptr;
            frames_ = nullptr;
            pipelines_ = nullptr;
            mesh_layout_ = nullptr;
            initialized_ = false;
            native_mesh_path_ = false;
            compute_path_ = false;
            active_slot_ = 0;
        }

        void MeshletRenderer::beginFrame(uint32_t slot)
        {
            if (slots_.empty()) return;
            active_slot_ = slot % (uint32_t)slots_.size();
            FlightSlot &s = slots_[active_slot_];
            s.indirect_cursor = 0;
            s.out_index_cursor = 0;
            if (native_mesh_path_ && s.stats_buf)
            {
                const uint32_t zeros[4] = {0, 0, 0, 0};
                device_->writeBuffer(s.stats_buf, zeros, sizeof(zeros), 0);
            }
        }

        MeshletRenderer::CachedMeshletGpu *MeshletRenderer::getOrBuild(GpuMesh *gpu_mesh, const MeshData *cpu_mesh)
        {
            if (!initialized_ || !gpu_mesh || !cpu_mesh) return nullptr;
            auto it = cache_.find(gpu_mesh);
            if (it != cache_.end()) return it->second.get();

            MeshletBuildResult built = buildMeshlets(*cpu_mesh);
            if (!built.valid()) return nullptr;

            auto entry = std::make_unique<CachedMeshletGpu>();
            entry->cpu_meshlets = built.meshlets;
            entry->cpu_triangles = built.meshlet_triangles_packed;
            entry->total_triangles = built.total_triangles;

            if (native_mesh_path_)
            {
                RHI::BufferDesc md;
                md.size = built.meshlets.size() * sizeof(GpuMeshlet);
                md.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                md.memory_usage = RHI::MemoryUsage::GpuOnly;
                md.initial_data = built.meshlets.data();
                md.initial_data_size = md.size;
                md.name = "meshlet.clusters";
                entry->meshlet_buf = device_->createBuffer(md);

                RHI::BufferDesc vd;
                vd.size = built.meshlet_vertices.size() * sizeof(uint32_t);
                vd.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                vd.memory_usage = RHI::MemoryUsage::GpuOnly;
                vd.initial_data = built.meshlet_vertices.data();
                vd.initial_data_size = vd.size;
                vd.name = "meshlet.vertices";
                entry->meshlet_vert_buf = device_->createBuffer(vd);

                RHI::BufferDesc td;
                td.size = built.meshlet_triangles_packed.size() * sizeof(uint32_t);
                td.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                td.memory_usage = RHI::MemoryUsage::GpuOnly;
                td.initial_data = built.meshlet_triangles_packed.data();
                td.initial_data_size = td.size;
                td.name = "meshlet.triangles";
                entry->meshlet_tri_buf = device_->createBuffer(td);

                if (!entry->meshlet_buf || !entry->meshlet_vert_buf || !entry->meshlet_tri_buf)
                {
                    destroyEntry(*entry, true);
                    return nullptr;
                }
                entry->native_draw_sets.resize(slots_.size(), nullptr);
                for (size_t s = 0; s < slots_.size(); ++s)
                {
                    RHI::RHIDescriptorSet *ds = device_->createDescriptorSet(native_layout_, 2);
                    if (!ds) { destroyEntry(*entry, true); return nullptr; }
                    RHI::DescriptorBufferInfo b0{frames_->uniformBuffer(), 0, sizeof(GpuMeshletDrawUBO)};
                    RHI::DescriptorBufferInfo b1{entry->meshlet_buf, 0, entry->meshlet_buf->size()};
                    RHI::DescriptorBufferInfo b2{entry->meshlet_vert_buf, 0, entry->meshlet_vert_buf->size()};
                    RHI::DescriptorBufferInfo b3{entry->meshlet_tri_buf, 0, entry->meshlet_tri_buf->size()};
                    RHI::DescriptorBufferInfo b4{slots_[s].stats_buf, 0, slots_[s].stats_buf->size()};
                    RHI::DescriptorBufferInfo b5{gpu_mesh->vertex_buffer, 0, gpu_mesh->vertex_buffer->size()};
                    RHI::WriteDescriptorSet w[6]{};
                    w[0].binding = 0; w[0].type = RHI::ResourceType::UniformBufferDynamic; w[0].buffer_info = &b0;
                    w[1].binding = 1; w[1].type = RHI::ResourceType::StorageBuffer; w[1].buffer_info = &b1;
                    w[2].binding = 2; w[2].type = RHI::ResourceType::StorageBuffer; w[2].buffer_info = &b2;
                    w[3].binding = 3; w[3].type = RHI::ResourceType::StorageBuffer; w[3].buffer_info = &b3;
                    w[4].binding = 4; w[4].type = RHI::ResourceType::StorageBuffer; w[4].buffer_info = &b4;
                    w[5].binding = 5; w[5].type = RHI::ResourceType::StorageBuffer; w[5].buffer_info = &b5;
                    ds->write(w, 6);
                    entry->native_draw_sets[s] = ds;
                }
            }
            else
            {
                // Emulation path (Vulkan MoltenVK, WebGPU, OpenGL 4.1)
                RHI::BufferDesc evd;
                evd.size = built.expanded_vertices.size() * sizeof(MeshletEmuVertex);
                evd.usage = (uint32_t)RHI::BufferUsageFlagBits::Vertex | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                evd.memory_usage = RHI::MemoryUsage::GpuOnly;
                evd.initial_data = built.expanded_vertices.data();
                evd.initial_data_size = evd.size;
                evd.name = "meshlet.expanded_vb";
                entry->expanded_vb = device_->createBuffer(evd);
                if (!entry->expanded_vb) { destroyEntry(*entry, true); return nullptr; }

                if (compute_path_)
                {
                    RHI::BufferDesc md;
                    md.size = built.meshlets.size() * sizeof(GpuMeshlet);
                    md.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                    md.memory_usage = RHI::MemoryUsage::GpuOnly;
                    md.initial_data = built.meshlets.data();
                    md.initial_data_size = md.size;
                    md.name = "meshlet.clusters";
                    entry->meshlet_buf = device_->createBuffer(md);

                    RHI::BufferDesc td;
                    td.size = built.meshlet_triangles_packed.size() * sizeof(uint32_t);
                    td.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage | (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                    td.memory_usage = RHI::MemoryUsage::GpuOnly;
                    td.initial_data = built.meshlet_triangles_packed.data();
                    td.initial_data_size = td.size;
                    td.name = "meshlet.triangles";
                    entry->meshlet_tri_buf = device_->createBuffer(td);

                    if (!entry->meshlet_buf || !entry->meshlet_tri_buf)
                    {
                        destroyEntry(*entry, true);
                        return nullptr;
                    }
                    entry->compute_cull_sets.resize(slots_.size(), nullptr);
                }
            }

            CachedMeshletGpu *raw = entry.get();
            cache_.emplace(gpu_mesh, std::move(entry));
            return raw;
        }

        bool MeshletRenderer::ensureEmulationCapacity(FlightSlot &s, uint32_t items_needed, uint32_t indices_needed)
        {
            if (items_needed > s.indirect_item_cap || !s.indirect_buf)
            {
                const uint32_t new_cap = nextPow2(items_needed, std::max(32u, s.indirect_item_cap));
                if (s.indirect_buf) frames_->release(s.indirect_buf);
                RHI::BufferDesc d;
                d.size = (uint64_t)new_cap * kIndirectWordsPerItem * sizeof(uint32_t);
                d.usage = (uint32_t)RHI::BufferUsageFlagBits::Indirect |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferDst |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
                if (compute_path_) d.usage |= (uint32_t)RHI::BufferUsageFlagBits::Storage;
                d.memory_usage = RHI::MemoryUsage::CpuToGpu;
                d.name = "meshlet.emu_indirect";
                s.indirect_buf = device_->createBuffer(d);
                if (!s.indirect_buf) { s.indirect_item_cap = 0; return false; }
                s.indirect_item_cap = new_cap;
                ++s.indirect_gen;
            }
            if (indices_needed > s.out_index_cap || !s.out_indices_buf)
            {
                const uint32_t new_cap = nextPow2(indices_needed, std::max(65536u, s.out_index_cap));
                if (s.out_indices_buf) frames_->release(s.out_indices_buf);
                RHI::BufferDesc d;
                d.size = (uint64_t)new_cap * sizeof(uint32_t);
                d.usage = (uint32_t)RHI::BufferUsageFlagBits::Index |
                          (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
                if (compute_path_) d.usage |= (uint32_t)RHI::BufferUsageFlagBits::Storage;
                d.memory_usage = compute_path_ ? RHI::MemoryUsage::GpuOnly : RHI::MemoryUsage::CpuToGpu;
                d.name = "meshlet.emu_indices";
                s.out_indices_buf = device_->createBuffer(d);
                if (!s.out_indices_buf) { s.out_index_cap = 0; return false; }
                s.out_index_cap = new_cap;
                ++s.out_gen;
            }
            return true;
        }

        RHI::RHIPipeline *MeshletRenderer::getNativeMeshPipeline(const Material &m, RHI::PixelFormat color_fmt,
                                                                 RHI::PixelFormat depth_fmt, bool wireframe)
        {
            uint64_t key = 1469598103934665603ull;
            auto mix = [&](uint64_t v) { key ^= v; key *= 1099511628211ull; };
            mix((uint64_t)m.rhiCull());
            mix(wireframe ? 1u : 0u);
            mix(m.depth_test ? 1u : 0u);
            mix(m.depth_write ? 1u : 0u);
            mix((uint64_t)color_fmt);
            mix((uint64_t)depth_fmt);
            auto it = native_pipelines_.find(key);
            if (it != native_pipelines_.end()) return it->second;

            RHI::PipelineDesc d;
            d.name = "meshlet.native";
            d.is_mesh_pipeline = true;
            d.task_workgroup_x = 32;
            d.task_workgroup_y = 1;
            d.task_workgroup_z = 1;
            d.mesh_workgroup_x = 64;
            d.mesh_workgroup_y = 1;
            d.mesh_workgroup_z = 1;
            d.mesh_payload_size = 32u * sizeof(uint32_t);
            d.resource_layout = native_layout_->desc();
            d.topology = RHI::PrimitiveTopology::TriangleList;
            d.rasterizer.cull_mode = m.rhiCull();
            d.rasterizer.front_face = RHI::FrontFace::CounterClockwise;
            d.rasterizer.polygon_mode = wireframe ? RHI::PolygonMode::Line : RHI::PolygonMode::Fill;
            d.depth_stencil.depth_test = m.depth_test && depth_fmt != RHI::PixelFormat::Undefined;
            d.depth_stencil.depth_write = m.depth_write && d.depth_stencil.depth_test;
            d.depth_stencil.depth_compare = RHI::CompareOp::LessOrEqual;
            d.blend.attachment_count = 1;
            d.blend.attachments[0].blend_enable = false;
            d.color_formats[0] = color_fmt;
            d.color_format_count = 1;
            d.depth_format = depth_fmt;

            RHI::ShaderStageDesc ts, ms, fs;
            if (!detail::fillShaderStage("scene/pbr_meshlet.frag", device_->backend(),
                                         RHI::ShaderStageFlagBits::Fragment, fs))
            {
                native_pipelines_[key] = nullptr;
                return nullptr;
            }
            if (device_->backend() == RHI::BackendType::Metal)
            {
                ts.stage = RHI::ShaderStageFlagBits::Task;
                ts.code_type = RHI::ShaderCodeType::MslSource;
                ts.code = Shaders::k_scene_meshlet_metal3_msl;
                ts.code_size = Shaders::k_scene_meshlet_metal3_msl_size;
                ts.entry = "object_main";
                ts.name = "scene/meshlet_metal.object";
                ts.requires_mesh_shader = true;

                ms.stage = RHI::ShaderStageFlagBits::Mesh;
                ms.code_type = RHI::ShaderCodeType::MslSource;
                ms.code = Shaders::k_scene_meshlet_metal3_msl;
                ms.code_size = Shaders::k_scene_meshlet_metal3_msl_size;
                ms.entry = "mesh_main";
                ms.name = "scene/meshlet_metal.mesh";
                ms.requires_mesh_shader = true;
            }
            else
            {
                ts.stage = RHI::ShaderStageFlagBits::Task;
                ts.code_type = RHI::ShaderCodeType::Spirv;
                ts.code = Shaders::k_scene_meshlet_vk_task_spirv;
                ts.code_size = Shaders::k_scene_meshlet_vk_task_spirv_words * sizeof(uint32_t);
                ts.entry = "main";
                ts.name = "scene/meshlet.task";
                ts.requires_mesh_shader = true;

                ms.stage = RHI::ShaderStageFlagBits::Mesh;
                ms.code_type = RHI::ShaderCodeType::Spirv;
                ms.code = Shaders::k_scene_meshlet_vk_mesh_spirv;
                ms.code_size = Shaders::k_scene_meshlet_vk_mesh_spirv_words * sizeof(uint32_t);
                ms.entry = "main";
                ms.name = "scene/meshlet.mesh";
                ms.requires_mesh_shader = true;
            }
            d.shaders = {ts, ms, fs};
            RHI::RHIPipeline *pipe = device_->createPipeline(d);
            native_pipelines_[key] = pipe;
            return pipe;
        }

        std::vector<MeshletRenderer::PreparedItem> MeshletRenderer::prepareItems(
            RHI::RHICommandBuffer *cmd,
            const std::vector<const RenderItem *> &items,
            const Math::Frustum &cull_frustum,
            const Math::Vec3 &cull_camera,
            bool frustum_cull, bool cone_cull,
            uint32_t debug_mode,
            MeshletFrameStats &stats_out)
        {
            stats_out = MeshletFrameStats{};
            std::vector<PreparedItem> out;
            if (!initialized_ || !cmd || items.empty() || slots_.empty()) return out;
            FlightSlot &slot = slots_[active_slot_];

            out.reserve(items.size());
            uint32_t total_indices_needed = 0;
            std::vector<CachedMeshletGpu *> entries;
            entries.reserve(items.size());

            for (const RenderItem *it : items)
            {
                if (!it || !isEligible(*it)) continue;
                CachedMeshletGpu *e = getOrBuild(it->mesh, it->cpu_mesh);
                if (!e) continue;
                PreparedItem p;
                p.item = it;
                p.meshlet_count = (uint32_t)e->cpu_meshlets.size();
                p.total_triangles = e->total_triangles;
                total_indices_needed += e->total_triangles * 3u;
                out.push_back(p);
                entries.push_back(e);
            }
            if (out.empty()) return out;

            // ---- Path 1: Native Hardware Metal 3 / Vulkan VK_EXT_mesh_shader ----
            if (native_mesh_path_)
            {
                for (size_t i = 0; i < out.size(); ++i)
                {
                    PreparedItem &p = out[i];
                    const RenderItem &it = *p.item;
                    const CachedMeshletGpu &e = *entries[i];
                    const float mscale = maxAbsScale(it.model);
                    const bool allow_cone = cone_cull && !it.material->double_sided && !hasNegativeDeterminant(it.model);
                    for (const GpuMeshlet &gm : e.cpu_meshlets)
                    {
                        const MeshletCullOutcome c = evaluateMeshletCull(
                            gm, it.model, it.normal_matrix, mscale, cull_frustum, cull_camera, frustum_cull, allow_cone);
                        if (c == MeshletCullOutcome::Visible)
                        {
                            ++p.visible_meshlets;
                            p.visible_triangles += gm.triangle_count;
                        }
                        else if (c == MeshletCullOutcome::FrustumCulled) ++p.frustum_culled;
                        else ++p.cone_culled;
                    }
                    stats_out.total_meshlets += p.meshlet_count;
                    stats_out.visible_meshlets += p.visible_meshlets;
                    stats_out.frustum_culled += p.frustum_culled;
                    stats_out.cone_culled += p.cone_culled;
                }
                return out;
            }

            // ---- Emulation paths need indirect & compacted index slices ----
            if (!ensureEmulationCapacity(slot, slot.indirect_cursor + (uint32_t)out.size(),
                                         slot.out_index_cursor + total_indices_needed))
            {
                out.clear();
                return out;
            }

            // ---- Path 2: Compute Meshlet Cull + Indirect Index Compaction (Vulkan MoltenVK / WebGPU) ----
            if (compute_path_)
            {
                const uint32_t base_item_cursor = slot.indirect_cursor;
                std::vector<uint32_t> init_words(out.size() * kIndirectWordsPerItem, 0u);

                for (size_t i = 0; i < out.size(); ++i)
                {
                    PreparedItem &p = out[i];
                    const uint32_t item_slot = slot.indirect_cursor++;
                    p.indirect_byte_offset = (uint64_t)item_slot * kIndirectWordsPerItem * sizeof(uint32_t);
                    p.out_index_base = slot.out_index_cursor;
                    slot.out_index_cursor += p.total_triangles * 3u;

                    // DrawIndexedIndirectCommand template: index_count=0 (atomicAdd), instance_count=1, first_index=out_index_base
                    uint32_t *w = &init_words[i * kIndirectWordsPerItem];
                    w[0] = 0u;
                    w[1] = 1u;
                    w[2] = p.out_index_base;
                    w[3] = 0u;
                    w[4] = 0u;
                }
                device_->writeBuffer(slot.indirect_buf, init_words.data(),
                                     init_words.size() * sizeof(uint32_t),
                                     (uint64_t)base_item_cursor * kIndirectWordsPerItem * sizeof(uint32_t));

                cmd->bindPipeline(cull_pipeline_);
                for (size_t i = 0; i < out.size(); ++i)
                {
                    PreparedItem &p = out[i];
                    const RenderItem &it = *p.item;
                    CachedMeshletGpu &e = *entries[i];
                    if (!e.compute_cull_sets[active_slot_] ||
                        e.compute_bound_indirect_gen != slot.indirect_gen ||
                        e.compute_bound_out_gen != slot.out_gen)
                    {
                        if (!e.compute_cull_sets[active_slot_])
                            e.compute_cull_sets[active_slot_] = device_->createDescriptorSet(cull_layout_, 0);
                        if (e.compute_cull_sets[active_slot_])
                        {
                            RHI::DescriptorBufferInfo b0{frames_->uniformBuffer(), 0, sizeof(GpuMeshletDrawUBO)};
                            RHI::DescriptorBufferInfo b1{e.meshlet_buf, 0, e.meshlet_buf->size()};
                            RHI::DescriptorBufferInfo b2{e.meshlet_tri_buf, 0, e.meshlet_tri_buf->size()};
                            RHI::DescriptorBufferInfo b3{slot.indirect_buf, 0, slot.indirect_buf->size()};
                            RHI::DescriptorBufferInfo b4{slot.out_indices_buf, 0, slot.out_indices_buf->size()};
                            RHI::WriteDescriptorSet wd[5]{};
                            wd[0].binding = 0; wd[0].type = RHI::ResourceType::UniformBufferDynamic; wd[0].buffer_info = &b0;
                            wd[1].binding = 1; wd[1].type = RHI::ResourceType::StorageBuffer; wd[1].buffer_info = &b1;
                            wd[2].binding = 2; wd[2].type = RHI::ResourceType::StorageBuffer; wd[2].buffer_info = &b2;
                            wd[3].binding = 3; wd[3].type = RHI::ResourceType::StorageBuffer; wd[3].buffer_info = &b3;
                            wd[4].binding = 4; wd[4].type = RHI::ResourceType::StorageBuffer; wd[4].buffer_info = &b4;
                            e.compute_cull_sets[active_slot_]->write(wd, 5);
                            e.compute_bound_indirect_gen = slot.indirect_gen;
                            e.compute_bound_out_gen = slot.out_gen;
                        }
                    }
                    const float mscale = maxAbsScale(it.model);
                    const bool allow_cone = cone_cull && !it.material->double_sided && !hasNegativeDeterminant(it.model);
                    GpuMeshletDrawUBO u{};
                    u.model = GpuMat4::from(it.model);
                    u.normal_matrix = GpuMat4::from(it.normal_matrix);
                    for (int k = 0; k < 6; ++k)
                        u.cull_planes[k] = GpuVec4(cull_frustum.planes[k].x, cull_frustum.planes[k].y,
                                                   cull_frustum.planes[k].z, cull_frustum.planes[k].w);
                    u.cull_camera = GpuVec4(cull_camera.x, cull_camera.y, cull_camera.z, mscale);
                    u.counts[0] = p.meshlet_count;
                    u.counts[1] = (frustum_cull ? 1u : 0u) | (allow_cone ? 2u : 0u);
                    u.counts[2] = (uint32_t)(p.indirect_byte_offset / sizeof(uint32_t));
                    u.counts[3] = p.out_index_base;
                    const uint32_t ubo_off = frames_->pushUniform(u);

                    if (RHI::RHIDescriptorSet *ds = e.compute_cull_sets[active_slot_])
                    {
                        cmd->bindDescriptorSets(cull_pipeline_, &ds, 1, &ubo_off, 1);
                        cmd->dispatch((p.meshlet_count + 63u) / 64u, 1, 1);
                    }

                    for (const GpuMeshlet &gm : e.cpu_meshlets)
                    {
                        const MeshletCullOutcome c = evaluateMeshletCull(
                            gm, it.model, it.normal_matrix, mscale, cull_frustum, cull_camera, frustum_cull, allow_cone);
                        if (c == MeshletCullOutcome::Visible)
                        {
                            ++p.visible_meshlets;
                            p.visible_triangles += gm.triangle_count;
                        }
                        else if (c == MeshletCullOutcome::FrustumCulled) ++p.frustum_culled;
                        else ++p.cone_culled;
                    }
                    stats_out.total_meshlets += p.meshlet_count;
                    stats_out.visible_meshlets += p.visible_meshlets;
                    stats_out.frustum_culled += p.frustum_culled;
                    stats_out.cone_culled += p.cone_culled;
                }
                cmd->bufferBarrier(slot.indirect_buf, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::IndirectCommandRead);
                cmd->bufferBarrier(slot.out_indices_buf, RHI::BufferAccess::ShaderWrite, RHI::BufferAccess::IndexRead);
                (void)debug_mode;
                return out;
            }

            // ---- Path 3: Honest OpenGL 4.1 CPU Meshlet Cull + glDrawElementsIndirect ----
            const uint32_t base_item_cursor = slot.indirect_cursor;
            const uint32_t base_idx_cursor = slot.out_index_cursor;
            std::vector<uint32_t> ind_words(out.size() * kIndirectWordsPerItem, 0u);
            std::vector<uint32_t> compacted_indices;
            compacted_indices.reserve(total_indices_needed);

            for (size_t i = 0; i < out.size(); ++i)
            {
                PreparedItem &p = out[i];
                const RenderItem &it = *p.item;
                const CachedMeshletGpu &e = *entries[i];
                const uint32_t item_slot = slot.indirect_cursor++;
                p.indirect_byte_offset = (uint64_t)item_slot * kIndirectWordsPerItem * sizeof(uint32_t);
                p.out_index_base = base_idx_cursor + (uint32_t)compacted_indices.size();

                const float mscale = maxAbsScale(it.model);
                const bool allow_cone = cone_cull && !it.material->double_sided && !hasNegativeDeterminant(it.model);
                uint32_t emitted_indices = 0;

                for (const GpuMeshlet &gm : e.cpu_meshlets)
                {
                    const MeshletCullOutcome c = evaluateMeshletCull(
                        gm, it.model, it.normal_matrix, mscale, cull_frustum, cull_camera, frustum_cull, allow_cone);
                    if (c == MeshletCullOutcome::FrustumCulled) { ++p.frustum_culled; continue; }
                    if (c == MeshletCullOutcome::ConeCulled) { ++p.cone_culled; continue; }
                    ++p.visible_meshlets;
                    p.visible_triangles += gm.triangle_count;
                    for (uint32_t t = 0; t < gm.triangle_count; ++t)
                    {
                        const uint32_t packed = e.cpu_triangles[gm.triangle_offset + t];
                        compacted_indices.push_back(gm.vertex_offset + (packed & 0xFFu));
                        compacted_indices.push_back(gm.vertex_offset + ((packed >> 8u) & 0xFFu));
                        compacted_indices.push_back(gm.vertex_offset + ((packed >> 16u) & 0xFFu));
                    }
                    emitted_indices += gm.triangle_count * 3u;
                }

                uint32_t *w = &ind_words[i * kIndirectWordsPerItem];
                w[0] = emitted_indices;
                w[1] = emitted_indices > 0 ? 1u : 0u;
                w[2] = p.out_index_base;
                w[3] = 0u;
                w[4] = 0u;
                w[5] = p.visible_meshlets;
                w[6] = p.frustum_culled;
                w[7] = p.cone_culled;
                w[8] = p.visible_triangles;

                stats_out.total_meshlets += p.meshlet_count;
                stats_out.visible_meshlets += p.visible_meshlets;
                stats_out.frustum_culled += p.frustum_culled;
                stats_out.cone_culled += p.cone_culled;
            }
            slot.out_index_cursor = base_idx_cursor + (uint32_t)compacted_indices.size();
            if (!compacted_indices.empty())
            {
                device_->writeBuffer(slot.out_indices_buf, compacted_indices.data(),
                                     compacted_indices.size() * sizeof(uint32_t),
                                     (uint64_t)base_idx_cursor * sizeof(uint32_t));
            }
            device_->writeBuffer(slot.indirect_buf, ind_words.data(),
                                 ind_words.size() * sizeof(uint32_t),
                                 (uint64_t)base_item_cursor * kIndirectWordsPerItem * sizeof(uint32_t));
            return out;
        }

        uint32_t MeshletRenderer::drawItems(RHI::RHICommandBuffer *cmd,
                                            const std::vector<PreparedItem> &prepared,
                                            RenderScene &scene,
                                            RHI::RHIDescriptorSet *scene_set,
                                            uint32_t view_offset, uint32_t lights_offset, uint32_t env_offset,
                                            const std::function<uint32_t(Material &)> &material_offset_fn,
                                            const Math::Frustum &cull_frustum,
                                            const Math::Vec3 &cull_camera,
                                            bool frustum_cull, bool cone_cull, uint32_t debug_mode,
                                            RHI::PixelFormat color_format, RHI::PixelFormat depth_format,
                                            bool wireframe, uint32_t &triangles_out)
        {
            triangles_out = 0;
            if (!initialized_ || !cmd || prepared.empty() || slots_.empty()) return 0;
            FlightSlot &slot = slots_[active_slot_];
            uint32_t draws = 0;

            auto buildDrawUBO = [&](const RenderItem &it, uint32_t meshlet_count) {
                const float mscale = maxAbsScale(it.model);
                const bool cone_eligible = !it.material->double_sided && !hasNegativeDeterminant(it.model);
                const bool allow_cone = cone_cull && cone_eligible;
                GpuMeshletDrawUBO u{};
                u.model = GpuMat4::from(it.model);
                u.normal_matrix = GpuMat4::from(it.normal_matrix);
                for (int k = 0; k < 6; ++k)
                    u.cull_planes[k] = GpuVec4(cull_frustum.planes[k].x, cull_frustum.planes[k].y,
                                               cull_frustum.planes[k].z, cull_frustum.planes[k].w);
                u.cull_camera = GpuVec4(cull_camera.x, cull_camera.y, cull_camera.z, mscale);
                u.counts[0] = meshlet_count;
                u.counts[1] = (frustum_cull ? 1u : 0u) | (allow_cone ? 2u : 0u) |
                              (wireframe ? 4u : 0u) | (cone_eligible ? 8u : 0u);
                u.counts[2] = debug_mode;
                u.counts[3] = 0u;
                return u;
            };

            if (native_mesh_path_)
            {
                RHI::RHIPipeline *bound_pipe = nullptr;
                for (const PreparedItem &p : prepared)
                {
                    const RenderItem &it = *p.item;
                    auto cit = cache_.find(it.mesh);
                    if (cit == cache_.end() || !cit->second) continue;
                    CachedMeshletGpu &e = *cit->second;
                    if (!scene.prepareMaterial(*it.material)) continue;
                    RHI::RHIPipeline *pipe = getNativeMeshPipeline(*it.material, color_format, depth_format, wireframe);
                    if (!pipe || !e.native_draw_sets[active_slot_]) continue;
                    if (bound_pipe != pipe) { cmd->bindPipeline(pipe); bound_pipe = pipe; }

                    const uint32_t draw_off = frames_->pushUniform(buildDrawUBO(it, p.meshlet_count));
                    const uint32_t mat_off = material_offset_fn(*it.material);

                    RHI::RHIDescriptorSet *sets[3] = {scene_set, it.material->descriptor_set, e.native_draw_sets[active_slot_]};
                    const uint32_t offsets[5] = {view_offset, lights_offset, env_offset, mat_off, draw_off};
                    cmd->bindDescriptorSets(pipe, sets, 3, offsets, 5);
                    cmd->drawMeshTasks((p.meshlet_count + 31u) / 32u, 1, 1);
                    ++draws;
                    triangles_out += p.visible_triangles;
                }
                return draws;
            }

            // Emulation path (Compute or CPU culled indices via drawIndexedIndirect)
            if (!slot.indirect_buf || !slot.out_indices_buf || !emu_layout_ || !emu_draw_set_) return 0;
            RHI::RHIPipeline *bound_pipe = nullptr;
            RHI::RHIBuffer *bound_vb = nullptr;
            cmd->bindIndexBuffer(slot.out_indices_buf, RHI::IndexType::UInt32, 0);

            for (const PreparedItem &p : prepared)
            {
                const RenderItem &it = *p.item;
                auto cit = cache_.find(it.mesh);
                if (cit == cache_.end() || !cit->second || !cit->second->expanded_vb) continue;
                if (!scene.prepareMaterial(*it.material)) continue;

                PipelineKey key;
                key.vertex_shader = "scene/pbr_meshlet.vert";
                key.fragment_shader = "scene/pbr_meshlet.frag";
                key.layout = &emu_layout_->desc();
                key.vertex_layout = VertexLayoutKind::MeshletEmu;
                key.cull = it.material->rhiCull();
                key.polygon = wireframe ? RHI::PolygonMode::Line : RHI::PolygonMode::Fill;
                key.depth_test = it.material->depth_test;
                key.depth_write = it.material->depth_write;
                key.blend = BlendPreset::Opaque;
                key.color_format = color_format;
                key.depth_format = depth_format;
                RHI::RHIPipeline *pipe = pipelines_->get(key, "pbr-meshlet-emu");
                if (!pipe) continue;

                const uint32_t draw_off = frames_->pushUniform(buildDrawUBO(it, p.meshlet_count));
                const uint32_t mat_off = material_offset_fn(*it.material);

                if (bound_pipe != pipe) { cmd->bindPipeline(pipe); bound_pipe = pipe; }
                if (bound_vb != cit->second->expanded_vb)
                {
                    cmd->bindVertexBuffer(cit->second->expanded_vb, 0);
                    bound_vb = cit->second->expanded_vb;
                }
                RHI::RHIDescriptorSet *sets[3] = {scene_set, it.material->descriptor_set, emu_draw_set_};
                const uint32_t offsets[5] = {view_offset, lights_offset, env_offset, mat_off, draw_off};
                cmd->bindDescriptorSets(pipe, sets, 3, offsets, 5);
                cmd->drawIndexedIndirect(slot.indirect_buf, p.indirect_byte_offset, 1, sizeof(RHI::DrawIndexedIndirectCommand));
                ++draws;
                triangles_out += p.visible_triangles;
            }
            return draws;
        }

        RHI::RHIBuffer *MeshletRenderer::currentStatsBuffer() const
        {
            if (slots_.empty() || active_slot_ >= slots_.size()) return nullptr;
            return native_mesh_path_ ? slots_[active_slot_].stats_buf : slots_[active_slot_].indirect_buf;
        }

        uint64_t MeshletRenderer::gpuMemoryBytes() const
        {
            uint64_t total = 0;
            for (const FlightSlot &s : slots_)
            {
                if (s.stats_buf) total += s.stats_buf->size();
                if (s.indirect_buf) total += s.indirect_buf->size();
                if (s.out_indices_buf) total += s.out_indices_buf->size();
            }
            for (const auto &kv : cache_)
            {
                if (!kv.second) continue;
                if (kv.second->meshlet_buf) total += kv.second->meshlet_buf->size();
                if (kv.second->meshlet_vert_buf) total += kv.second->meshlet_vert_buf->size();
                if (kv.second->meshlet_tri_buf) total += kv.second->meshlet_tri_buf->size();
                if (kv.second->expanded_vb) total += kv.second->expanded_vb->size();
            }
            return total;
        }

    } // namespace Render
} // namespace Genesis
