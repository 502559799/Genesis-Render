#include "animation/skeleton.hpp"

#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace Genesis
{
    namespace Animation
    {
        namespace
        {
            bool posesIdentical(const std::vector<Math::Transform> &a,
                                const std::vector<Math::Transform> &b)
            {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); ++i)
                {
                    if (a[i].position.x != b[i].position.x ||
                        a[i].position.y != b[i].position.y ||
                        a[i].position.z != b[i].position.z ||
                        a[i].rotation.x != b[i].rotation.x ||
                        a[i].rotation.y != b[i].rotation.y ||
                        a[i].rotation.z != b[i].rotation.z ||
                        a[i].rotation.w != b[i].rotation.w ||
                        a[i].scale.x != b[i].scale.x ||
                        a[i].scale.y != b[i].scale.y ||
                        a[i].scale.z != b[i].scale.z)
                    {
                        return false;
                    }
                }
                return true;
            }

            void ensureSkeletonTopology(ECS::SkeletonComponent &skeleton)
            {
                if (!skeleton.model) return;
                const std::vector<NodeData> &nodes = skeleton.model->nodes;
                const size_t count = nodes.size();
                if (skeleton.eval_order.size() == count && skeleton.resolved_parents.size() == count)
                    return;

                skeleton.resolved_parents.assign(count, -1);
                for (size_t i = 0; i < count; ++i)
                {
                    int32_t parent = nodes[i].parent;
                    if (parent >= 0 && (size_t)parent < count && (size_t)parent != i)
                        skeleton.resolved_parents[i] = parent;
                }
                for (size_t parent = 0; parent < count; ++parent)
                {
                    for (int32_t child : nodes[parent].children)
                    {
                        if (child >= 0 && (size_t)child < count && (size_t)child != parent &&
                            skeleton.resolved_parents[(size_t)child] < 0)
                        {
                            skeleton.resolved_parents[(size_t)child] = (int32_t)parent;
                        }
                    }
                }

                skeleton.eval_order.clear();
                skeleton.eval_order.reserve(count);
                std::vector<uint8_t> state(count, 0);
                std::function<void(int32_t)> visit = [&](int32_t index)
                {
                    if (index < 0 || (size_t)index >= count || state[(size_t)index] == 2) return;
                    if (state[(size_t)index] == 1)
                    {
                        // Break malformed cycle at current node so parent is treated as none.
                        skeleton.resolved_parents[(size_t)index] = -1;
                        state[(size_t)index] = 2;
                        skeleton.eval_order.push_back(index);
                        return;
                    }
                    state[(size_t)index] = 1;
                    const int32_t parent = skeleton.resolved_parents[(size_t)index];
                    if (parent >= 0 && (size_t)parent < count && parent != index)
                    {
                        visit(parent);
                        if (state[(size_t)index] == 2) return;
                    }
                    state[(size_t)index] = 2;
                    skeleton.eval_order.push_back(index);
                };
                for (size_t i = 0; i < count; ++i) visit((int32_t)i);
            }
        } // namespace

        bool applyMorphTargets(const MeshData &mesh, const std::vector<float> &weights,
                               std::vector<Vertex> &out, Math::AABB *bounds)
        {
            if (mesh.morph_targets.empty() || mesh.vertices.empty())
            {
                out = mesh.vertices;
                return false;
            }
            out = mesh.vertices;
            const size_t nverts = out.size();
            const size_t nt = std::min(mesh.morph_targets.size(), weights.size());
            bool any_normal_delta = false;
            for (size_t ti = 0; ti < nt; ++ti)
            {
                const float w = weights[ti];
                if (!std::isfinite(w) || std::fabs(w) <= 1e-8f) continue;
                const MorphTargetData &t = mesh.morph_targets[ti];
                if (t.position_deltas.size() == nverts)
                {
                    for (size_t v = 0; v < nverts; ++v)
                    {
                        out[v].position[0] += t.position_deltas[v].x * w;
                        out[v].position[1] += t.position_deltas[v].y * w;
                        out[v].position[2] += t.position_deltas[v].z * w;
                    }
                }
                if (t.normal_deltas.size() == nverts)
                {
                    any_normal_delta = true;
                    for (size_t v = 0; v < nverts; ++v)
                    {
                        out[v].normal[0] += t.normal_deltas[v].x * w;
                        out[v].normal[1] += t.normal_deltas[v].y * w;
                        out[v].normal[2] += t.normal_deltas[v].z * w;
                    }
                }
            }
            Math::AABB computed;
            for (size_t v = 0; v < nverts; ++v)
            {
                if (any_normal_delta)
                {
                    Math::Vec3 n(out[v].normal[0], out[v].normal[1], out[v].normal[2]);
                    n = Math::normalize(n);
                    if (Math::lengthSquared(n) < 0.5f) n = Math::Vec3(0, 1, 0);
                    out[v].normal[0] = n.x; out[v].normal[1] = n.y; out[v].normal[2] = n.z;
                }
                computed.expand(Math::Vec3(out[v].position));
            }
            if (bounds) *bounds = computed;
            return true;
        }

        bool skinMesh(const MeshData &mesh, const std::vector<Math::Mat4> &palette,
                      std::vector<Vertex> &out, Math::AABB *bounds)
        {
            if (!mesh.has_skin || palette.empty() || mesh.vertices.empty())
            {
                out = mesh.vertices;
                return false;
            }
            if (out.size() != mesh.vertices.size())
            {
                // Copy static vertex attributes (UVs, colors, joint/weight streams,
                // tangent handedness) once; subsequent frames reuse `out` in place.
                out = mesh.vertices;
            }

            thread_local std::vector<Math::Mat4> normal_palette;
            normal_palette.resize(palette.size());
            const size_t palette_count = palette.size();
            for (size_t j = 0; j < palette_count; ++j)
                normal_palette[j] = palette[j].normalMatrix();

            Math::AABB computed;
            const Vertex *src_verts = mesh.vertices.data();
            Vertex *dst_verts = out.data();
            const size_t vert_count = mesh.vertices.size();

            for (size_t vi = 0; vi < vert_count; ++vi)
            {
                const Vertex &src = src_verts[vi];
                Vertex &dst = dst_verts[vi];

                float position_data[16] = {};
                float normal_data[16] = {};
                float weight_sum = 0.0f;
                for (uint32_t influence = 0; influence < kMaxJointInfluences; ++influence)
                {
                    const float index_value = src.joints[influence];
                    const float weight = src.weights[influence];
                    if (!std::isfinite(index_value) || !std::isfinite(weight) || weight <= 0.0f) continue;
                    const int joint = (int)std::lround(index_value);
                    if (joint < 0 || (size_t)joint >= palette_count) continue;
                    const float *pm = palette[(size_t)joint].m;
                    const float *nm = normal_palette[(size_t)joint].m;
                    for (int k = 0; k < 16; ++k)
                    {
                        position_data[k] += pm[k] * weight;
                        normal_data[k] += nm[k] * weight;
                    }
                    weight_sum += weight;
                }
                if (weight_sum <= Math::EPSILON)
                {
                    dst = src;
                    computed.expand(Math::Vec3(src.position));
                    continue;
                }
                const float inv_weight = 1.0f / weight_sum;
                for (int k = 0; k < 16; ++k)
                {
                    position_data[k] *= inv_weight;
                    normal_data[k] *= inv_weight;
                }
                const Math::Mat4 position_matrix(position_data);
                const Math::Mat4 normal_matrix(normal_data);
                const Math::Vec3 p = position_matrix.transformPoint(Math::Vec3(src.position));
                const Math::Vec3 n = Math::normalize(normal_matrix.transformDirection(Math::Vec3(src.normal)));
                const Math::Vec3 t = Math::normalize(normal_matrix.transformDirection(Math::Vec3(src.tangent)));
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                    !std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z))
                {
                    dst = src;
                    continue;
                }
                dst.position[0] = p.x; dst.position[1] = p.y; dst.position[2] = p.z;
                dst.normal[0] = n.x; dst.normal[1] = n.y; dst.normal[2] = n.z;
                dst.tangent[0] = t.x; dst.tangent[1] = t.y; dst.tangent[2] = t.z;
                dst.tangent[3] = src.tangent[3];
                computed.expand(p);
            }
            if (bounds) *bounds = computed;
            return true;
        }

        bool SkeletonSystem::initializeSkeleton(ECS::World &world, ECS::Entity entity)
        {
            ECS::MeshComponent *mesh = world.getComponent<ECS::MeshComponent>(entity);
            if (!mesh || !mesh->model || mesh->model->nodes.empty()) return false;
            ECS::SkeletonComponent &skeleton = world.addComponent<ECS::SkeletonComponent>(entity);
            if (skeleton.initialized && skeleton.model == mesh->model) return true;
            skeleton.model = mesh->model;
            const ModelData &model = *mesh->model;
            const size_t count = model.nodes.size();
            skeleton.rest_poses.resize(count);
            skeleton.local_poses.resize(count);
            skeleton.global_poses.resize(count);
            skeleton.rest_morph_weights.assign(count, {});
            skeleton.morph_weights.assign(count, {});
            skeleton.eval_order.clear();
            skeleton.resolved_parents.clear();
            skeleton.cached_local_poses.clear();
            skeleton.cached_morph_weights.clear();
            for (size_t i = 0; i < count; ++i)
            {
                skeleton.rest_poses[i] = Math::Transform::fromMatrix(model.nodes[i].local_transform);
                skeleton.local_poses[i] = skeleton.rest_poses[i];
                if (!model.nodes[i].default_morph_weights.empty())
                {
                    skeleton.rest_morph_weights[i] = model.nodes[i].default_morph_weights;
                }
                else if (!model.nodes[i].meshes.empty())
                {
                    const int32_t m0 = model.nodes[i].meshes[0];
                    if (m0 >= 0 && (size_t)m0 < model.meshes.size() && model.meshes[(size_t)m0].hasMorphTargets())
                        skeleton.rest_morph_weights[i] = model.meshes[(size_t)m0].default_morph_weights;
                }
                skeleton.morph_weights[i] = skeleton.rest_morph_weights[i];
            }
            evaluateGlobals(skeleton);

            skeleton.rest_global_poses = skeleton.global_poses;
            skeleton.skinned_meshes.clear();
            for (const ModelData::PlacedMesh &placed : model.flattenedNodes())
            {
                if (placed.mesh_index < 0 || (size_t)placed.mesh_index >= model.meshes.size()) continue;
                const MeshData &md = model.meshes[(size_t)placed.mesh_index];
                const bool has_valid_skin = placed.skin_index >= 0 &&
                    (size_t)placed.skin_index < model.skins.size() &&
                    !model.skins[(size_t)placed.skin_index].joints.empty();
                const bool has_morph = md.hasMorphTargets();
                if (!has_valid_skin && !has_morph) continue;
                ECS::SkinnedMeshData data;
                data.node_index = placed.node_index;
                data.mesh_index = placed.mesh_index;
                data.vertices = md.vertices;
                data.bounds = md.bounds;
                data.skinned = true;
                skeleton.skinned_meshes.push_back(std::move(data));
            }
            skeleton.initialized = true;
            skeleton.skin_dirty = true;
            skeleton.pose_revision = 1;
            return true;
        }

        void SkeletonSystem::evaluateGlobals(ECS::SkeletonComponent &skeleton)
        {
            if (!skeleton.model) return;
            const std::vector<NodeData> &nodes = skeleton.model->nodes;
            const size_t count = nodes.size();
            if (skeleton.local_poses.size() != count) return;
            skeleton.global_poses.resize(count);
            ensureSkeletonTopology(skeleton);
            for (int32_t index : skeleton.eval_order)
            {
                const int32_t parent = skeleton.resolved_parents[(size_t)index];
                const Math::Mat4 local = skeleton.local_poses[(size_t)index].toMatrix();
                if (parent >= 0 && (size_t)parent < count && parent != index)
                    skeleton.global_poses[(size_t)index] = skeleton.global_poses[(size_t)parent] * local;
                else
                    skeleton.global_poses[(size_t)index] = local;
            }
        }

        void SkeletonSystem::update(ECS::World &world, float delta_time)
        {
            (void)delta_time;
            world.each<ECS::SkeletonComponent>([&](ECS::Entity entity, ECS::SkeletonComponent &skeleton)
            {
                if (!skeleton.initialized) initializeSkeleton(world, entity);
                if (!skeleton.initialized || !skeleton.model) return;

                if (!skeleton.skin_dirty && skeleton.pose_revision > 0 &&
                    posesIdentical(skeleton.local_poses, skeleton.cached_local_poses) &&
                    skeleton.morph_weights == skeleton.cached_morph_weights)
                {
                    return;
                }

                evaluateGlobals(skeleton);
                for (ECS::SkinnedMeshData &output : skeleton.skinned_meshes)
                {
                    if (output.mesh_index < 0 || (size_t)output.mesh_index >= skeleton.model->meshes.size()) continue;
                    const MeshData &src_mesh = skeleton.model->meshes[(size_t)output.mesh_index];
                    const NodeData &node = skeleton.model->nodes[(size_t)output.node_index];

                    const bool has_morph = src_mesh.hasMorphTargets() &&
                        output.node_index >= 0 && (size_t)output.node_index < skeleton.morph_weights.size() &&
                        !skeleton.morph_weights[(size_t)output.node_index].empty();
                    const bool has_skin = node.skin_index >= 0 &&
                        (size_t)node.skin_index < skeleton.model->skins.size() &&
                        !skeleton.model->skins[(size_t)node.skin_index].joints.empty();

                    if (has_morph && !has_skin)
                    {
                        applyMorphTargets(src_mesh, skeleton.morph_weights[(size_t)output.node_index],
                                          output.vertices, &output.bounds);
                        const Math::Mat4 &nm = skeleton.global_poses[(size_t)output.node_index];
                        const Math::Mat4 nrm_m = nm.normalMatrix();
                        Math::AABB xbounds;
                        for (Vertex &v : output.vertices)
                        {
                            const Math::Vec3 p = nm.transformPoint(Math::Vec3(v.position));
                            const Math::Vec3 n = Math::normalize(nrm_m.transformDirection(Math::Vec3(v.normal)));
                            const Math::Vec3 t = Math::normalize(nrm_m.transformDirection(Math::Vec3(v.tangent)));
                            v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                            v.tangent[0] = t.x; v.tangent[1] = t.y; v.tangent[2] = t.z;
                            xbounds.expand(p);
                        }
                        output.bounds = xbounds;
                        continue;
                    }

                    if (!has_skin) continue;
                    const SkinData &skin = skeleton.model->skins[(size_t)node.skin_index];
                    skeleton.palette_scratch.resize(skin.joints.size());
                    bool valid = true;
                    for (size_t j = 0; j < skin.joints.size(); ++j)
                    {
                        const int32_t node_index = skin.joints[j];
                        if (node_index < 0 || (size_t)node_index >= skeleton.global_poses.size())
                        {
                            valid = false;
                            break;
                        }
                        const Math::Mat4 inverse_bind = j < skin.inverse_bind_matrices.size()
                            ? skin.inverse_bind_matrices[j]
                            : skeleton.rest_global_poses[(size_t)node_index].inversed();
                        skeleton.palette_scratch[j] = skeleton.global_poses[(size_t)node_index] * inverse_bind;
                    }
                    if (valid)
                    {
                        if (has_morph)
                        {
                            MeshData morphed = src_mesh;
                            applyMorphTargets(src_mesh, skeleton.morph_weights[(size_t)output.node_index], morphed.vertices);
                            skinMesh(morphed, skeleton.palette_scratch, output.vertices, &output.bounds);
                        }
                        else
                        {
                            skinMesh(src_mesh, skeleton.palette_scratch, output.vertices, &output.bounds);
                        }
                    }
                }
                skeleton.cached_local_poses = skeleton.local_poses;
                skeleton.cached_morph_weights = skeleton.morph_weights;
                skeleton.skin_dirty = false;
                ++skeleton.pose_revision;
            });
        }
    } // namespace Animation
} // namespace Genesis
