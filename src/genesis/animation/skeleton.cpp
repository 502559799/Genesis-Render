#include "animation/skeleton.hpp"
#include "animation/ragdoll.hpp"

#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>

namespace Genesis
{
    ECS::SkinnedMeshData::StreamId::StreamId()
    {
        static std::atomic<uint64_t> next{1};
        value = next.fetch_add(1, std::memory_order_relaxed);
    }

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

        static bool skinVertices(const std::vector<Vertex> &source, bool has_skin,
                                 const std::vector<Math::Mat4> &palette, std::vector<Vertex> &out, Math::AABB *bounds)
        {
            if (!has_skin || palette.empty() || source.empty())
            {
                out = source;
                return false;
            }
            if (out.size() != source.size())
            {
                // Copy static vertex attributes (UVs, colors, joint/weight streams,
                // tangent handedness) once; subsequent frames reuse `out` in place.
                out = source;
            }

            thread_local std::vector<Math::Mat4> normal_palette;
            normal_palette.resize(palette.size());
            const size_t palette_count = palette.size();
            for (size_t j = 0; j < palette_count; ++j)
                normal_palette[j] = palette[j].normalMatrix();

            Math::AABB computed;
            const Vertex *src_verts = source.data();
            Vertex *dst_verts = out.data();
            const size_t vert_count = source.size();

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

        bool skinMesh(const MeshData &mesh, const std::vector<Math::Mat4> &palette,
                      std::vector<Vertex> &out, Math::AABB *bounds)
        {
            return skinVertices(mesh.vertices, mesh.has_skin, palette, out, bounds);
        }

        bool solveTwoBoneIK(ECS::SkeletonComponent &s, const ECS::TwoBoneIK &ik)
        {
            using namespace Math;
            auto &g = s.global_poses;
            if (!ik.enabled || !(ik.weight > 0) || !std::isfinite(ik.weight) ||
                size_t(ik.tip) >= g.size() || g.size() != s.resolved_parents.size()) return false;
            const int mid = s.resolved_parents[ik.tip];
            if (size_t(mid) >= g.size()) return false;
            const int root = s.resolved_parents[mid];
            if (size_t(root) >= g.size()) return false;
            const Vec3 a = g[root].translation(), b = g[mid].translation(), c = g[ik.tip].translation();
            const float l1 = length(b - a), l2 = length(c - b), d = length(ik.target - a);
            if (!(l1 > EPSILON && l2 > EPSILON) || !std::isfinite(l1 + l2 + d + length(ik.pole))) return false;
            const Vec3 axis = d > EPSILON ? (ik.target - a) / d : normalize(b - a);
            const float reach = std::clamp(d, std::max(EPSILON, std::abs(l1 - l2)), l1 + l2);
            const float along = (l1*l1 - l2*l2 + reach*reach) / (2 * reach);
            Vec3 bend = ik.pole - a;
            bend -= axis * dot(axis, bend);
            if (length(bend) < EPSILON) bend = (b - a) - axis * dot(axis, b - a);
            auto perpendicular = [](const Vec3 &v) {
                return cross(v, std::abs(v.y) < .9f ? Vec3(0,1,0) : Vec3(1,0,0));
            };
            if (length(bend) < EPSILON) bend = perpendicular(axis);
            const Vec3 elbow = a + axis * along + normalize(bend) * std::sqrt(std::max(0.f, l1*l1 - along*along));
            auto rotation = [&](Vec3 u, Vec3 v) {
                u = normalize(u);
                v = normalize(v);
                Vec3 n = cross(u, v);
                const float w = 1.f + dot(u, v);
                if (w < 1e-6f) return Quat::fromAxisAngle(perpendicular(u), 3.14159265f);
                return Quat(n.x, n.y, n.z, w).normalized();
            };
            const Quat upper = rotation(b - a, elbow - a);
            const Quat lower = rotation(upper.rotate(c - b), a + axis * reach - elbow);
            const float weight = std::min(ik.weight, 1.f);
            auto around = [&](Vec3 pivot, Quat q) {
                return Mat4::translate(pivot) * Mat4::fromQuat(Quat::slerp(Quat::identity(), q, weight))
                       * Mat4::translate(-pivot);
            };
            const Mat4 first = around(a, upper);
            const Mat4 second = around(first.transformPoint(b), lower);
            // Recompose descendants from the corrected parent in topology order.
            for (int i : s.eval_order)
            {
                const int parent = s.resolved_parents[i];
                if (parent >= 0) g[i] = g[parent] * s.local_poses[i].toMatrix();
                if (i == root) g[i] = first * g[i];
                if (i == mid) g[i] = second * g[i];
            }
            return true;
        }

        void ensureCpuSkin(ECS::SkeletonComponent &s, ECS::SkinnedMeshData &out)
        {
            if (out.cpu_revision == s.pose_revision) return;
            const auto &mesh = s.model->meshes[out.mesh_index];
            if (out.hasMorph())
            {
                // glTF applies all relative deltas in object space before skinning.
                // Each vertex only reads itself, so skin the result in place.
                mesh.morphVertices(out.morph_weights, out.vertices, out.bounds);
                out.cached_weights = out.morph_weights;
                if (out.skinned && mesh.has_skin && !out.palette.empty())
                    skinVertices(out.vertices, true, out.palette, out.vertices, &out.bounds);
            }
            else if (!skinMesh(mesh, out.palette, out.vertices, &out.bounds)) out.bounds = mesh.bounds;
            out.cpu_revision = s.pose_revision;
        }

        // Positive normalized weights are convex combinations. The union of
        // transformed influence boxes encloses the result without GPU readback.
        static void skinBounds(const MeshData &mesh, ECS::SkinnedMeshData &out)
        {
            if (out.joint_bounds.size() != out.palette.size())
            {
                out.joint_bounds.assign(out.palette.size(), {});
                out.unweighted = {};
                for (const auto &v : mesh.vertices)
                {
                    float sum = 0;
                    for (int k = 0; k < 4; ++k)
                    {
                        const float j = std::round(v.joints[k]), w = v.weights[k];
                        if (!(w > 0 && std::isfinite(w) && j >= 0 && j < out.palette.size())) continue;
                        out.joint_bounds[size_t(j)].expand(Math::Vec3(v.position));
                        sum += w;
                    }
                    if (sum <= Math::EPSILON) out.unweighted.expand(Math::Vec3(v.position));
                }
            }
            out.bounds = out.unweighted;
            for (size_t i = 0; i < out.palette.size(); ++i)
                if (out.joint_bounds[i].valid) out.bounds.expand(out.joint_bounds[i].transformed(out.palette[i]));
        }

        bool SkeletonSystem::initializeSkeleton(ECS::World &world, ECS::Entity entity)
        {
            ECS::MeshComponent *mesh = world.getComponent<ECS::MeshComponent>(entity);
            if (!mesh || !mesh->model || mesh->model->nodes.empty()) return false;
            auto *existing = world.getComponent<ECS::SkeletonComponent>(entity);
            ECS::SkeletonComponent &skeleton = existing ? *existing : world.addComponent<ECS::SkeletonComponent>(entity);
            if (skeleton.initialized && skeleton.model == mesh->model) return true;
            skeleton.model = mesh->model;
            const ModelData &model = *mesh->model;
            const size_t count = model.nodes.size();
            skeleton.rest_poses.resize(count);
            skeleton.local_poses.resize(count);
            skeleton.global_poses.resize(count);
            skeleton.eval_order.clear();
            skeleton.resolved_parents.clear();
            skeleton.cached_local_poses.clear();
            for (size_t i = 0; i < count; ++i)
            {
                skeleton.rest_poses[i] = Math::Transform::fromMatrix(model.nodes[i].local_transform);
                skeleton.local_poses[i] = skeleton.rest_poses[i];
            }
            evaluateGlobals(skeleton);

            skeleton.rest_global_poses = skeleton.global_poses;
            skeleton.skinned_meshes.clear();
            for (const ModelData::PlacedMesh &placed : model.flattenedNodes())
            {
                if (size_t(placed.mesh_index) >= model.meshes.size() || size_t(placed.node_index) >= count) continue;
                const bool skinned = size_t(placed.skin_index) < model.skins.size() &&
                                     !model.skins[placed.skin_index].joints.empty();
                const auto &targets = model.meshes[placed.mesh_index].morph_targets;
                if (!skinned && targets.empty()) continue;
                ECS::SkinnedMeshData data;
                data.node_index = placed.node_index;
                data.mesh_index = placed.mesh_index;
                data.bounds = model.meshes[(size_t)placed.mesh_index].bounds;
                data.skinned = skinned;
                if (!targets.empty()) data.morph_weights = model.nodes[placed.node_index].morph_weights;
                skeleton.skinned_meshes.push_back(std::move(data));
            }
            skeleton.initialized = true;
            skeleton.skin_dirty = true;
            skeleton.lod_stride = 1;
            skeleton.lod_phase = 0;
            skeleton.sampled_frames = skeleton.held_frames = 0;
            skeleton.ik_solved = false;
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

                auto ik = skeleton.ik;
                auto *ragdoll = world.getComponent<ECS::RagdollComponent>(entity);
                if (ragdoll && (ragdoll->active || ragdoll->recovery_remaining > 0)) ik.enabled = false;
                if (!skeleton.skin_dirty && skeleton.pose_revision > 0 &&
                    ik == skeleton.cached_ik && skeleton.cached_gpu == skeleton.gpu_skinning &&
                    posesIdentical(skeleton.local_poses, skeleton.cached_local_poses) &&
                    (!skeleton.model->has_morph_targets || std::all_of(skeleton.skinned_meshes.begin(),
                        skeleton.skinned_meshes.end(), [](const auto &m) { return m.morph_weights == m.cached_weights; })))
                {
                    return;
                }

                evaluateGlobals(skeleton);
                skeleton.ik_solved = solveTwoBoneIK(skeleton, ik);
                skeleton.cached_ik = ik;
                skeleton.cached_gpu = skeleton.gpu_skinning;
                ++skeleton.pose_revision;
                for (ECS::SkinnedMeshData &output : skeleton.skinned_meshes)
                {
                    if (output.mesh_index < 0 || (size_t)output.mesh_index >= skeleton.model->meshes.size()) continue;
                    if (!output.skinned)
                    {
                        if (output.vertices.empty() || output.morph_weights != output.cached_weights)
                            ensureCpuSkin(skeleton, output);
                        else output.cpu_revision = skeleton.pose_revision;
                        continue;
                    }
                    const NodeData &node = skeleton.model->nodes[(size_t)output.node_index];
                    if (node.skin_index < 0 || (size_t)node.skin_index >= skeleton.model->skins.size()) continue;
                    const SkinData &skin = skeleton.model->skins[(size_t)node.skin_index];
                    output.palette.resize(skin.joints.size());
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
                        output.palette[j] = skeleton.global_poses[(size_t)node_index] * inverse_bind;
                    }
                    if (!valid) output.palette.clear();
                    const auto &mesh = skeleton.model->meshes[output.mesh_index];
                    if (!output.hasMorph() && skeleton.gpu_skinning && mesh.has_skin && !output.palette.empty()) skinBounds(mesh, output);
                    else ensureCpuSkin(skeleton, output);
                }
                skeleton.cached_local_poses = skeleton.local_poses;
                skeleton.skin_dirty = false;
            });
        }
    } // namespace Animation
} // namespace Genesis
