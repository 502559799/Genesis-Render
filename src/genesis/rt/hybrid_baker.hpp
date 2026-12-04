/*
 * Genesis Render - deterministic offline packages for software BVH scenes
 *
 * Package version 1 is explicitly little endian and contains only fixed-size
 * tables followed by existing RT::BLAS version 1 images:
 *
 *   offset  size  field
 *       0     8   magic: "GSHYB\0\0\0"
 *       8     4   format version (1)
 *      12     4   header size (64)
 *      16     8   total package size
 *      24     4   mesh / BLAS count
 *      28     4   instance count
 *      32     8   offset of the first BLAS image
 *      40     8   FNV-1a 64 hash (the hash field itself is excluded)
 *      48     4   flags (zero)
 *      52     4   reserved (zero)
 *      56     8   reserved (zero)
 *      64    16 * mesh_count: { uint64 absolute_offset, uint64 size }
 *     ...    64 * instance_count:
 *                  { uint32 mesh_index, uint32 mask, uint64 user_data,
 *                    float32 row_major_transform[12] }
 *     ...         contiguous RT::BLAS images, in mesh order
 *
 * No padding, timestamps, paths, or platform-native structs are serialized.
 * Counts, arithmetic, table ranges, image sizes, and the hash are validated
 * before geometry is allocated.  These packages describe CPU software BVHs;
 * they do not describe or require a hardware ray tracing implementation.
 */
#ifndef __GENESIS_RT_HYBRID_BAKER_HPP__
#define __GENESIS_RT_HYBRID_BAKER_HPP__

#include "resource/resource_types.hpp"
#include "rt/cpu_bvh.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace RT
    {
        constexpr uint32_t HybridBakeBinaryVersion = 1;
        constexpr uint32_t HybridBakeMaxMeshCount = 1000000;
        constexpr uint32_t HybridBakeMaxInstanceCount = 1000000;
        constexpr uint64_t HybridBakeMaxBlasBytes = uint64_t(1) << 30;
        constexpr uint64_t HybridBakeMaxPackageBytes = uint64_t(2) << 30;

        struct HybridInstanceDesc
        {
            uint32_t meshIndex = 0;
            // Vulkan-style affine transform: three rows of (linear.xyz, translation).
            float transform[12] = {1.0f, 0.0f, 0.0f, 0.0f,
                                   0.0f, 1.0f, 0.0f, 0.0f,
                                   0.0f, 0.0f, 1.0f, 0.0f};
            uint32_t mask = 0xFFFFFFFFu;
            uint64_t userData = 0;
        };

        struct HybridBakeReport
        {
            uint32_t meshCount = 0;
            uint32_t instanceCount = 0;
            uint64_t vertexCount = 0;
            uint64_t triangleCount = 0;
            uint64_t blasNodeCount = 0;
            uint64_t tlasNodeCount = 0;
            uint64_t nodeCount = 0;
            uint64_t byteCount = 0;
            double elapsedMilliseconds = 0.0;
            uint64_t hash = 0;

            std::string hashString() const;
        };

        class HybridBaker
        {
        public:
            // Builds one BLAS per mesh and a TLAS for the supplied instances.
            // On failure, output and report are unchanged.
            static bool bake(const std::vector<MeshData> &meshes,
                             const std::vector<HybridInstanceDesc> &instances,
                             std::vector<uint8_t> &output,
                             HybridBakeReport *report = nullptr,
                             std::string *error = nullptr);

            // Bakes in memory, then publishes with temp + rename in the target
            // directory.  An existing target is not removed before rename.
            // On failure, the target file and report are unchanged.
            static bool bakeToFile(const std::string &path,
                                   const std::vector<MeshData> &meshes,
                                   const std::vector<HybridInstanceDesc> &instances,
                                   HybridBakeReport *report = nullptr,
                                   std::string *error = nullptr);

            // Atomically publishes an already baked in-memory image.
            static bool writeBinaryAtomically(const std::string &path,
                                              const std::vector<uint8_t> &data,
                                              std::string *error = nullptr);
        };

        class BakedScene
        {
        public:
            BakedScene() = default;
            ~BakedScene() = default;
            BakedScene(const BakedScene &) = delete;
            BakedScene &operator=(const BakedScene &) = delete;
            BakedScene(BakedScene &&other) noexcept;
            BakedScene &operator=(BakedScene &&other) noexcept;

            // Successful imports own all BLAS geometry.  The unique_ptr pointees
            // have stable addresses for the lifetime of this scene (and across
            // BakedScene moves), so both the instance array and TLAS can reference
            // them safely.  Failure leaves this scene completely unchanged.
            bool importBinary(const uint8_t *data, size_t size, std::string *error = nullptr);
            bool importBinary(const std::vector<uint8_t> &data, std::string *error = nullptr)
            {
                return importBinary(data.data(), data.size(), error);
            }
            bool loadFromFile(const std::string &path, std::string *error = nullptr);

            // Re-export uses RT::BLAS::exportBinary and the original row-major
            // instance records.  A scene imported from a valid image reproduces
            // that image byte for byte.  Output and report are strong-guarantee.
            bool exportBinary(std::vector<uint8_t> &output,
                              HybridBakeReport *report = nullptr,
                              std::string *error = nullptr) const;
            bool saveToFile(const std::string &path,
                            HybridBakeReport *report = nullptr,
                            std::string *error = nullptr) const;

            // Validates owned structures and compares deterministic TLAS probes
            // against an independent all-instances traversal.  No geometry is
            // modified.  probeCount is only changed after a successful check.
            bool verify(std::string *error = nullptr, size_t *probeCount = nullptr) const;

            void clear();
            bool valid() const { return loaded_; }
            size_t meshCount() const { return blases_.size(); }
            size_t instanceCount() const { return instances_.size(); }

            // Const pointees prevent callers from invalidating TLAS bounds,
            // package hashes, or report statistics behind the scene's back.
            const BLAS *blas(size_t index) const
            {
                return index < blases_.size() ? blases_[index].get() : nullptr;
            }
            const std::vector<HybridInstanceDesc> &instanceDescs() const { return instanceDescs_; }
            const std::vector<Instance> &instances() const { return instances_; }
            const TLAS &tlas() const { return tlas_; }
            const HybridBakeReport &report() const { return report_; }

        private:
            std::vector<std::unique_ptr<BLAS>> blases_;
            std::vector<HybridInstanceDesc> instanceDescs_;
            std::vector<Instance> instances_;
            TLAS tlas_;
            HybridBakeReport report_;
            bool loaded_ = false;
        };
    } // namespace RT
} // namespace Genesis

#endif // __GENESIS_RT_HYBRID_BAKER_HPP__
