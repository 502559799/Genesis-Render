#include "animation/skeleton.hpp"

#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace Genesis
{
    namespace Animation
    {
        bool skinMesh(const MeshData &mesh, const std::vector<Math::Mat4> &palette,
                      std::vector<Vertex> &out, Math::AABB *bounds)
        {
            out = mesh.vertices;
            if (!mesh.has_skin || palette.empty() || out.empty()) return false;
            std::vector<Math::Mat4> normal_palette(palette.size());
            for (size_t j = 0; j < palette.size(); ++j) normal_palette[j] = palette[j].normalMatrix();

            Math::AABB computed;
            for (Vertex &v : out)
            {
                float position_data[16] = {};
                float normal_data[16] = {};
                float tangent_data[16] = {};
                float weight_sum = 0.0f;
                for (uint32_t influence = 0; influence < kMaxJointInfluences; ++influence)
                {
                    const float index_value = v.joints[influence];
                    const float weight = v.weights[influence];
                    if (!std::isfinite(index_value) || !std::isfinite(weight) || weight <= 0.0f) continue;
                    const int joint = (int)std::lround(index_value);
                    if (joint < 0 || (size_t)joint >= palette.size()) continue;
                    for (int k = 0; k < 16; ++k)
                    {
                        position_data[k] += palette[(size_t)joint].m[k] * weight;
                        normal_data[k] += normal_palette[(size_t)joint].m[k] * weight;
                        tangent_data[k] += normal_palette[(size_t)joint].m[k] * weight;
                    }
                    weight_sum += weight;
                }
                if (weight_sum <= Math::EPSILON)
                {
                    computed.expand(Math::Vec3(v.position));
                    continue;
                }
                const float inv_weight = 1.0f / weight_sum;
                for (int k = 0; k < 16; ++k)
                {
                    position_data[k] *= inv_weight;
                    normal_data[k] *= inv_weight;
                    tangent_data[k] *= inv_weight;
                }
                const Math::Mat4 position_matrix(position_data);
                const Math::Mat4 normal_matrix(normal_data);
                const Math::Mat4 tangent_matrix(tangent_data);
                const Math::Vec3 p = position_matrix.transformPoint(Math::Vec3(v.position));
                const Math::Vec3 n = Math::normalize(normal_matrix.transformDirection(Math::Vec3(v.normal)));
                const Math::Vec3 t = Math::normalize(tangent_matrix.transformDirection(Math::Vec3(v.tangent)));
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                    !std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z)) continue;
                v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                v.tangent[0] = t.x; v.tangent[1] = t.y; v.tangent[2] = t.z;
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
            for (size_t i = 0; i < count; ++i)
            {
                skeleton.rest_poses[i] = Math::Transform::fromMatrix(model.nodes[i].local_transform);
                skeleton.local_poses[i] = skeleton.rest_poses[i];
            }
            evaluateGlobals(skeleton);

            skeleton.rest_global_poses = skeleton.global_poses;
            skeleton.skinned_meshes.clear();
            for (const ModelData::PlacedMesh &placed : model.flattenNodes())
            {
                if (placed.skin_index < 0 || (size_t)placed.skin_index >= model.skins.size() ||
                    placed.mesh_index < 0 || (size_t)placed.mesh_index >= model.meshes.size()) continue;
                const SkinData &skin = model.skins[(size_t)placed.skin_index];
                if (skin.joints.empty()) continue;
                ECS::SkinnedMeshData data;
                data.node_index = placed.node_index;
                data.mesh_index = placed.mesh_index;
                data.vertices = model.meshes[(size_t)placed.mesh_index].vertices;
                data.bounds = model.meshes[(size_t)placed.mesh_index].bounds;
                data.skinned = true;
                skeleton.skinned_meshes.push_back(std::move(data));
            }
            skeleton.initialized = true;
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
            std::vector<uint8_t> state(count, 0);
            std::function<void(int32_t)> visit = [&](int32_t index)
            {
                if (index < 0 || (size_t)index >= count || state[(size_t)index] == 2) return;
                if (state[(size_t)index] == 1)
                {
                    skeleton.global_poses[(size_t)index] = skeleton.local_poses[(size_t)index].toMatrix();
                    state[(size_t)index] = 2;
                    return;
                }
                state[(size_t)index] = 1;
                int32_t parent = nodes[(size_t)index].parent;
                if (parent < 0)
                {
                    for (size_t candidate = 0; candidate < count && parent < 0; ++candidate)
                        if (std::find(nodes[candidate].children.begin(), nodes[candidate].children.end(), index) !=
                            nodes[candidate].children.end()) parent = (int32_t)candidate;
                }
                if (parent >= 0 && (size_t)parent < count && parent != index)
                {
                    visit(parent);
                    skeleton.global_poses[(size_t)index] = skeleton.global_poses[(size_t)parent] *
                                                            skeleton.local_poses[(size_t)index].toMatrix();
                }
                else skeleton.global_poses[(size_t)index] = skeleton.local_poses[(size_t)index].toMatrix();
                state[(size_t)index] = 2;
            };
            for (size_t i = 0; i < count; ++i) visit((int32_t)i);
        }

        void SkeletonSystem::update(ECS::World &world, float delta_time)
        {
            (void)delta_time;
            world.each<ECS::SkeletonComponent>([&](ECS::Entity entity, ECS::SkeletonComponent &skeleton)
            {
                if (!skeleton.initialized) initializeSkeleton(world, entity);
                if (!skeleton.initialized || !skeleton.model) return;
                evaluateGlobals(skeleton);
                for (ECS::SkinnedMeshData &output : skeleton.skinned_meshes)
                {
                    if (output.mesh_index < 0 || (size_t)output.mesh_index >= skeleton.model->meshes.size()) continue;
                    const NodeData &node = skeleton.model->nodes[(size_t)output.node_index];
                    if (node.skin_index < 0 || (size_t)node.skin_index >= skeleton.model->skins.size()) continue;
                    const SkinData &skin = skeleton.model->skins[(size_t)node.skin_index];
                    std::vector<Math::Mat4> palette(skin.joints.size());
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
                        palette[j] = skeleton.global_poses[(size_t)node_index] * inverse_bind;
                    }
                    if (valid)
                        skinMesh(skeleton.model->meshes[(size_t)output.mesh_index], palette, output.vertices, &output.bounds);
                }
                ++skeleton.pose_revision;
            });
        }
    } // namespace Animation
} // namespace Genesis
