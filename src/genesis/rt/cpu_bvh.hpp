/*
 * Genesis Render - Standalone CPU triangle BVH
 *
 * This is a software geometry library.  It has no RHI or hardware ray tracing
 * dependencies.  Rays use the parameterization origin + direction * t; direction
 * need not be normalized and tMin/tMax are inclusive.
 */
#ifndef __GENESIS_RT_CPU_BVH_HPP__
#define __GENESIS_RT_CPU_BVH_HPP__

#include "foundation_layer/math/math.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace Genesis
{
    namespace RT
    {
        constexpr uint32_t InvalidIndex = 0xFFFFFFFFu;
        constexpr uint32_t CpuBvhBinaryVersion = 1;

        struct Ray
        {
            Math::Vec3 origin = Math::Vec3(0.0f);
            Math::Vec3 direction = Math::Vec3(0.0f, 0.0f, -1.0f);
            float tMin = 0.0f;
            float tMax = std::numeric_limits<float>::infinity();
            uint32_t mask = 0xFFFFFFFFu;
            bool cullBackFace = false;

            Ray() = default;
            Ray(const Math::Vec3 &origin_, const Math::Vec3 &direction_,
                float tMin_ = 0.0f, float tMax_ = std::numeric_limits<float>::infinity())
                : origin(origin_), direction(direction_), tMin(tMin_), tMax(tMax_) {}
        };

        class BLAS;

        struct Hit
        {
            float t = std::numeric_limits<float>::infinity();
            Math::Vec3 position = Math::Vec3(0.0f);
            // Unit geometric normal in the query coordinate system.  It is not
            // flipped to face the ray; use backFace when a face-forward normal
            // is needed.  TLAS normals account for non-uniform instance scale.
            Math::Vec3 normal = Math::Vec3(0.0f);
            float u = 0.0f;
            float v = 0.0f;
            uint32_t primitiveIndex = InvalidIndex;
            uint32_t instanceIndex = InvalidIndex;
            uint64_t userData = 0;
            const BLAS *blas = nullptr;
            bool backFace = false;

            bool valid() const { return primitiveIndex != InvalidIndex; }
        };

        // For a leaf, leftFirst indexes triangleIndices/instanceIndices and count
        // is non-zero.  For an internal node, leftFirst is the left child node,
        // the right child is leftFirst + 1, and count is zero.
        struct BVHNode
        {
            Math::Vec3 boundsMin = Math::Vec3(0.0f);
            Math::Vec3 boundsMax = Math::Vec3(0.0f);
            uint32_t leftFirst = 0;
            uint32_t count = 0;

            bool isLeaf() const { return count != 0; }
        };

        class BLAS
        {
        public:
            BLAS() = default;
            ~BLAS() = default;
            BLAS(const BLAS &) = delete;
            BLAS &operator=(const BLAS &) = delete;
            BLAS(BLAS &&) noexcept = default;
            BLAS &operator=(BLAS &&) noexcept = default;

            // The external build does not copy geometry.  positions points to the
            // first float3, positionStride is in bytes, and indices is a span-style
            // pointer/count containing three uint32_t indices per primitive.
            // The caller must keep both buffers and their triangle count alive and
            // unchanged in size until clear(), a successful build(), or destruction.
            bool build(const void *positions, size_t positionStride, size_t vertexCount,
                       const uint32_t *indices, size_t indexCount, std::string *error = nullptr);
            bool build(const Math::Vec3 *positions, size_t vertexCount,
                       const uint32_t *indices, size_t indexCount, std::string *error = nullptr)
            {
                return build(positions, sizeof(Math::Vec3), vertexCount, indices, indexCount, error);
            }

            // Recomputes bounds after vertex/index contents change, preserving the
            // node topology and deterministic triangle order.
            bool refit(std::string *error = nullptr);
            void clear();

            bool valid() const { return built_; }
            bool empty() const { return triangleIndices_.empty(); }
            bool ownsGeometry() const { return geometryOwned_; }
            size_t vertexCount() const { return vertexCount_; }
            size_t indexCount() const { return indexCount_; }
            size_t triangleCount() const { return indexCount_ / 3; }
            size_t positionStride() const { return positionStride_; }
            const std::vector<BVHNode> &nodes() const { return nodes_; }
            const std::vector<uint32_t> &triangleIndices() const { return triangleIndices_; }

            bool rayCast(const Ray &ray, Hit &hit) const;
            bool rayAny(const Ray &ray) const;
            bool rayAny(const Ray &ray, Hit &hit) const;

            // Portable, deterministic, little-endian BLAS version 1.  Geometry is
            // packed into the image, so a successfully imported BLAS owns its vertex
            // and index storage while exposing the same refit/query/build interface.
            // Failure leaves the destination and output vector unchanged.
            bool exportBinary(std::vector<uint8_t> &output, std::string *error = nullptr) const;
            std::vector<uint8_t> exportBinary(std::string *error = nullptr) const
            {
                std::vector<uint8_t> result;
                exportBinary(result, error);
                return result;
            }
            bool importBinary(const uint8_t *data, size_t size, std::string *error = nullptr);
            bool importBinary(const std::vector<uint8_t> &data, std::string *error = nullptr)
            {
                return importBinary(data.data(), data.size(), error);
            }

        private:
            Math::Vec3 position(size_t vertexIndex) const;
            bool validate(std::string *error) const;
            bool trace(const Ray &ray, Hit *hit, bool any, bool flipWinding) const;

            const uint8_t *positions_ = nullptr;
            size_t positionStride_ = sizeof(Math::Vec3);
            size_t vertexCount_ = 0;
            const uint32_t *indices_ = nullptr;
            size_t indexCount_ = 0;
            std::vector<BVHNode> nodes_;
            std::vector<uint32_t> triangleIndices_;
            std::vector<Math::Vec3> ownedPositions_;
            std::vector<uint32_t> ownedIndices_;
            bool geometryOwned_ = false;
            bool built_ = false;

            friend class TLAS;
        };

        struct Instance
        {
            const BLAS *blas = nullptr;
            Math::Mat4 transform = Math::Mat4::identity();
            Math::Mat4 inverseTransform = Math::Mat4::identity();
            uint32_t mask = 0xFFFFFFFFu;
            uint64_t userData = 0;

            Instance() = default;
            Instance(const BLAS *blas_, const Math::Mat4 &transform_, const Math::Mat4 &inverseTransform_,
                     uint32_t mask_ = 0xFFFFFFFFu, uint64_t userData_ = 0)
                : blas(blas_), transform(transform_), inverseTransform(inverseTransform_), mask(mask_), userData(userData_) {}
        };

        class TLAS
        {
        public:
            TLAS() = default;
            ~TLAS() = default;
            TLAS(const TLAS &) = delete;
            TLAS &operator=(const TLAS &) = delete;
            TLAS(TLAS &&) noexcept = default;
            TLAS &operator=(TLAS &&) noexcept = default;

            // Instances and their BLAS objects are not owned.  Each BLAS must remain
            // alive and at a stable address while referenced by the TLAS.
            bool rebuild(const Instance *instances, size_t instanceCount, std::string *error = nullptr);
            bool rebuild(const std::vector<Instance> &instances, std::string *error = nullptr)
            {
                return rebuild(instances.data(), instances.size(), error);
            }
            bool rebuild(std::string *error = nullptr);

            // Refits the existing hierarchy after BLAS refits.  The array overload
            // also replaces instance transforms/metadata, but requires the same count.
            bool update(std::string *error = nullptr);
            bool update(const Instance *instances, size_t instanceCount, std::string *error = nullptr);
            bool update(const std::vector<Instance> &instances, std::string *error = nullptr)
            {
                return update(instances.data(), instances.size(), error);
            }
            void clear();

            bool valid() const { return built_; }
            bool empty() const { return instances_.empty(); }
            const std::vector<BVHNode> &nodes() const { return nodes_; }
            const std::vector<Instance> &instances() const { return instances_; }
            const std::vector<uint32_t> &instanceIndices() const { return instanceIndices_; }

            // Instance visibility is (ray.mask & instance.mask) != 0.
            bool rayCast(const Ray &ray, Hit &hit) const;
            bool rayAny(const Ray &ray) const;
            bool rayAny(const Ray &ray, Hit &hit) const;

        private:
            bool refit(const Instance *instances, size_t instanceCount, bool replaceInstances,
                       std::string *error);
            bool trace(const Ray &ray, Hit *hit, bool any) const;

            std::vector<Instance> instances_;
            std::vector<BVHNode> nodes_;
            std::vector<uint32_t> instanceIndices_;
            bool built_ = false;
        };
    } // namespace RT
} // namespace Genesis

#endif // __GENESIS_RT_CPU_BVH_HPP__
