/*
 * Genesis Render - runtime skeletons and portable CPU skinning.
 * Components contain data only; SkeletonSystem evaluates model-space poses
 * after TransformSystem and before RenderSystem gathers draw items.
 */
#ifndef __GENESIS_ANIMATION_SKELETON_HPP__
#define __GENESIS_ANIMATION_SKELETON_HPP__

#include "ecs/components.hpp"
#include "resource/resource_types.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Render { class RenderSystem; }

    namespace ECS
    {
        struct SkinnedMeshData
        {
            int32_t node_index = -1;
            int32_t mesh_index = -1;
            std::vector<Vertex> vertices;
            Math::AABB bounds;
            bool skinned = false;
        };

        struct SkeletonComponent
        {
            static constexpr const char *kComponentName = "Skeleton";

            std::shared_ptr<ModelData> model;
            std::vector<Math::Transform> rest_poses;
            std::vector<Math::Transform> local_poses;
            std::vector<Math::Mat4> global_poses;
            std::vector<Math::Mat4> rest_global_poses;
            std::vector<std::vector<float>> rest_morph_weights;
            std::vector<std::vector<float>> morph_weights;
            std::vector<SkinnedMeshData> skinned_meshes;
            // Cached topology & dirty-tracking scratch buffers (populated lazily
            // by SkeletonSystem to eliminate per-frame allocations/re-skinning).
            std::vector<int32_t> resolved_parents;
            std::vector<int32_t> eval_order;
            std::vector<Math::Transform> cached_local_poses;
            std::vector<std::vector<float>> cached_morph_weights;
            std::vector<Math::Mat4> palette_scratch;
            uint64_t pose_revision = 0;
            bool initialized = false;
            bool skin_dirty = true;
            bool show_bones = false;
            bool show_bounds = false;

            const SkinnedMeshData *findMesh(int32_t node, int32_t mesh) const
            {
                for (const SkinnedMeshData &m : skinned_meshes)
                    if (m.node_index == node && m.mesh_index == mesh) return &m;
                return nullptr;
            }
        };
    } // namespace ECS

    namespace Animation
    {
        // Applies joint palettes to positions, normals and tangents.  Invalid
        // indices/weights fall back to the bind pose rather than producing
        // non-finite GPU vertices.  The mesh index/UV streams are untouched.
        bool applyMorphTargets(const MeshData &mesh, const std::vector<float> &weights,
                               std::vector<Vertex> &out, Math::AABB *bounds = nullptr);

        bool skinMesh(const MeshData &mesh, const std::vector<Math::Mat4> &palette,
                      std::vector<Vertex> &out, Math::AABB *bounds = nullptr);

        class SkeletonSystem : public ECS::System
        {
        public:
            const char *name() const override { return "SkeletonSystem"; }
            int32_t order() const override { return 120; }
            void update(ECS::World &world, float delta_time) override;

            static bool initializeSkeleton(ECS::World &world, ECS::Entity entity);
            static void evaluateGlobals(ECS::SkeletonComponent &skeleton);
        };
    } // namespace Animation
} // namespace Genesis

#endif
