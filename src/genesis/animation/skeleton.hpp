/*
 * Genesis Render - runtime skeletons, joint palettes and portable CPU skinning.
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
        // Direct parent chain in imported model space. The pole selects
        // the bend plane. Solver output never overwrites the authored pose.
        struct TwoBoneIK
        {
            bool enabled = false;
            int32_t tip = -1;
            Math::Vec3 target{0.f}, pole{0, 0, 1};
            float weight = 1;
            bool operator==(const TwoBoneIK &o) const
            {
                return enabled == o.enabled && tip == o.tip && weight == o.weight &&
                       target.x == o.target.x && target.y == o.target.y && target.z == o.target.z &&
                       pole.x == o.pole.x && pole.y == o.pole.y && pole.z == o.pole.z;
            }
        };

        struct SkinnedMeshData
        {
            int32_t node_index = -1;
            int32_t mesh_index = -1;
            std::vector<Vertex> vertices;
            Math::AABB bounds;
            bool skinned = false;
            std::vector<float> morph_weights, cached_weights;
            bool hasMorph() const { return !morph_weights.empty(); }
            std::vector<Math::Mat4> palette;
            std::vector<Math::AABB> joint_bounds;
            Math::AABB unweighted;
            uint64_t cpu_revision = 0;
            // A cloned rig must have independent output even if pose revisions
            // and the immutable source mesh are identical. Moves keep the key.
            struct StreamId
            {
                uint64_t value;
                StreamId();
                StreamId(const StreamId &) : StreamId() {}
                StreamId &operator=(const StreamId &) { return *this = StreamId(); }
                StreamId(StreamId &&) = default;
                StreamId &operator=(StreamId &&) = default;
            } stream_id;
        };

        struct SkeletonComponent
        {
            static constexpr const char *kComponentName = "Skeleton";

            std::shared_ptr<ModelData> model;
            std::vector<Math::Transform> rest_poses;
            std::vector<Math::Transform> local_poses;
            std::vector<Math::Mat4> global_poses;
            std::vector<Math::Mat4> rest_global_poses;
            std::vector<SkinnedMeshData> skinned_meshes;
            // Cached topology & dirty-tracking scratch buffers (populated lazily
            // by SkeletonSystem to eliminate per-frame allocations/re-skinning).
            std::vector<int32_t> resolved_parents;
            std::vector<int32_t> eval_order;
            std::vector<Math::Transform> cached_local_poses;
            bool gpu_skinning = false;
            bool animation_lod = false;
            float lod_near = 12, lod_far = 30;
            uint32_t lod_stride = 1, lod_phase = 0;
            uint64_t lod_generation = 0, sampled_frames = 0, held_frames = 0;
            TwoBoneIK ik, cached_ik;
            bool ik_solved = false;
            bool cached_gpu = false;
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
        bool skinMesh(const MeshData &mesh, const std::vector<Math::Mat4> &palette,
                      std::vector<Vertex> &out, Math::AABB *bounds = nullptr);

        bool solveTwoBoneIK(ECS::SkeletonComponent &skeleton, const ECS::TwoBoneIK &ik);
        void ensureCpuSkin(ECS::SkeletonComponent &skeleton, ECS::SkinnedMeshData &mesh);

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
