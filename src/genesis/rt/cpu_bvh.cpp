#include "rt/cpu_bvh.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace Genesis
{
    namespace RT
    {
        namespace
        {
            static_assert(sizeof(float) == sizeof(uint32_t), "CPU BVH serialization requires 32-bit float");
            static_assert(std::numeric_limits<float>::is_iec559, "CPU BVH serialization requires IEEE-754 float");

            constexpr size_t kPositionBytes = sizeof(float) * 3;
            constexpr uint32_t kMaxLeafSize = 4;
            constexpr uint32_t kMaxDepth = 63;
            constexpr size_t kStackCapacity = 64;
            constexpr uint32_t kBinCount = 16;
            constexpr uint64_t kMaxPrimitiveCount = (uint64_t(InvalidIndex) + 1u) / 2u;
            constexpr uint32_t kBinaryHeaderSize = 64;
            constexpr uint8_t kBinaryMagic[8] = {'G', 'E', 'N', 'B', 'V', 'H', 0, 0};

            void clearError(std::string *error)
            {
                if (error) error->clear();
            }

            bool fail(std::string *error, const std::string &message)
            {
                if (error) *error = message;
                return false;
            }

            bool finite(const Math::Vec3 &v)
            {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }

            bool finite(const Math::Mat4 &m)
            {
                for (int i = 0; i < 16; ++i)
                    if (!std::isfinite(m.m[i])) return false;
                return true;
            }

            Math::Vec3 loadPosition(const uint8_t *positions, size_t stride, size_t index)
            {
                float xyz[3];
                std::memcpy(xyz, positions + index * stride, sizeof(xyz));
                return Math::Vec3(xyz[0], xyz[1], xyz[2]);
            }

            Math::Vec3 centroid(const Math::Vec3 &minimum, const Math::Vec3 &maximum)
            {
                // Halving before addition avoids overflow for large finite bounds.
                return minimum * 0.5f + maximum * 0.5f;
            }

            Math::Vec3 normalized(const Math::Vec3 &v)
            {
                const double x = v.x, y = v.y, z = v.z;
                const double length = std::sqrt(x * x + y * y + z * z);
                if (!(length > 0.0) || !std::isfinite(length)) return Math::Vec3(0.0f);
                return Math::Vec3(float(x / length), float(y / length), float(z / length));
            }

            Math::Vec3 triangleNormal(const Math::Vec3 &a, const Math::Vec3 &b, const Math::Vec3 &c)
            {
                const double abx = double(b.x) - a.x, aby = double(b.y) - a.y, abz = double(b.z) - a.z;
                const double acx = double(c.x) - a.x, acy = double(c.y) - a.y, acz = double(c.z) - a.z;
                const double nx = aby * acz - abz * acy;
                const double ny = abz * acx - abx * acz;
                const double nz = abx * acy - aby * acx;
                const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (!(length > 0.0) || !std::isfinite(length)) return Math::Vec3(0.0f);
                return Math::Vec3(float(nx / length), float(ny / length), float(nz / length));
            }

            bool checkedAdd(uint64_t a, uint64_t b, uint64_t &result)
            {
                if (a > std::numeric_limits<uint64_t>::max() - b) return false;
                result = a + b;
                return true;
            }

            bool checkedMultiply(uint64_t a, uint64_t b, uint64_t &result)
            {
                if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a) return false;
                result = a * b;
                return true;
            }

            bool validRay(const Ray &ray)
            {
                return finite(ray.origin) && finite(ray.direction) &&
                       (ray.direction.x != 0.0f || ray.direction.y != 0.0f || ray.direction.z != 0.0f) &&
                       !std::isnan(ray.tMin) && !std::isnan(ray.tMax) && ray.tMax >= ray.tMin;
            }

            bool intersectAABB(const BVHNode &node, const Ray &ray, float tMin, float tMax)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    const float origin = ray.origin[axis];
                    const float direction = ray.direction[axis];
                    const float minimum = node.boundsMin[axis];
                    const float maximum = node.boundsMax[axis];
                    if (direction == 0.0f)
                    {
                        if (origin < minimum || origin > maximum) return false;
                        continue;
                    }
                    const float inverseDirection = 1.0f / direction;
                    float nearT = (minimum - origin) * inverseDirection;
                    float farT = (maximum - origin) * inverseDirection;
                    if (nearT > farT) std::swap(nearT, farT);
                    tMin = std::max(tMin, nearT);
                    tMax = std::min(tMax, farT);
                    if (tMin > tMax) return false;
                }
                return true;
            }

            bool intersectTriangle(const Ray &ray, const Math::Vec3 &a, const Math::Vec3 &b,
                                   const Math::Vec3 &c, bool cullBackFace, bool flipWinding,
                                   float &t, float &u, float &v, Math::Vec3 &normal, bool &backFace)
            {
                const Math::Vec3 edge1 = b - a;
                const Math::Vec3 edge2 = c - a;
                const Math::Vec3 p = Math::cross(ray.direction, edge2);
                const float determinant = Math::dot(edge1, p);
                if (determinant == 0.0f || !std::isfinite(determinant)) return false;

                backFace = determinant < 0.0f;
                if (flipWinding) backFace = !backFace;
                if (cullBackFace && backFace) return false;

                const float inverseDeterminant = 1.0f / determinant;
                const Math::Vec3 s = ray.origin - a;
                u = Math::dot(s, p) * inverseDeterminant;
                if (!std::isfinite(u) || u < 0.0f || u > 1.0f) return false;
                const Math::Vec3 q = Math::cross(s, edge1);
                v = Math::dot(ray.direction, q) * inverseDeterminant;
                if (!std::isfinite(v) || v < 0.0f || u + v > 1.0f) return false;
                t = Math::dot(edge2, q) * inverseDeterminant;
                if (!std::isfinite(t) || t < ray.tMin || t > ray.tMax) return false;
                normal = triangleNormal(a, b, c);
                return finite(normal) && (normal.x != 0.0f || normal.y != 0.0f || normal.z != 0.0f);
            }

            struct BuildItem
            {
                Math::Vec3 boundsMin;
                Math::Vec3 boundsMax;
                Math::Vec3 centroid;
            };

            double surfaceArea(const Math::Vec3 &minimum, const Math::Vec3 &maximum)
            {
                const double x = double(maximum.x) - minimum.x;
                const double y = double(maximum.y) - minimum.y;
                const double z = double(maximum.z) - minimum.z;
                if (x < 0.0 || y < 0.0 || z < 0.0) return 0.0;
                return 2.0 * (x * y + y * z + z * x);
            }

            struct Bin
            {
                Math::Vec3 boundsMin = Math::Vec3(std::numeric_limits<float>::infinity());
                Math::Vec3 boundsMax = Math::Vec3(-std::numeric_limits<float>::infinity());
                uint32_t count = 0;

                void add(const BuildItem &item)
                {
                    boundsMin = Math::min(boundsMin, item.boundsMin);
                    boundsMax = Math::max(boundsMax, item.boundsMax);
                    ++count;
                }

                void add(const Bin &other)
                {
                    if (other.count == 0) return;
                    boundsMin = Math::min(boundsMin, other.boundsMin);
                    boundsMax = Math::max(boundsMax, other.boundsMax);
                    count += other.count;
                }
            };

            uint32_t binIndex(const BuildItem &item, int axis, float minimum, float extent)
            {
                if (!(extent > 0.0f)) return 0;
                const double scaled = (double(item.centroid[axis]) - minimum) * double(kBinCount) / double(extent);
                if (scaled <= 0.0) return 0;
                if (scaled >= double(kBinCount)) return kBinCount - 1;
                return uint32_t(scaled);
            }

            void splitMedian(std::vector<uint32_t> &order, const std::vector<BuildItem> &items,
                             uint32_t begin, uint32_t end, int axis)
            {
                std::sort(order.begin() + begin, order.begin() + end,
                          [&](uint32_t a, uint32_t b)
                          {
                              const float ca = items[a].centroid[axis];
                              const float cb = items[b].centroid[axis];
                              if (ca < cb) return true;
                              if (cb < ca) return false;
                              return a < b;
                          });
            }

            void buildHierarchyRecursive(std::vector<BVHNode> &nodes, std::vector<uint32_t> &order,
                                         const std::vector<BuildItem> &items, uint32_t nodeIndex,
                                         uint32_t begin, uint32_t end, uint32_t depth)
            {
                BuildItem aggregate = items[order[begin]];
                Math::Vec3 centroidMin = aggregate.centroid;
                Math::Vec3 centroidMax = aggregate.centroid;
                for (uint32_t i = begin + 1; i < end; ++i)
                {
                    const BuildItem &item = items[order[i]];
                    aggregate.boundsMin = Math::min(aggregate.boundsMin, item.boundsMin);
                    aggregate.boundsMax = Math::max(aggregate.boundsMax, item.boundsMax);
                    centroidMin = Math::min(centroidMin, item.centroid);
                    centroidMax = Math::max(centroidMax, item.centroid);
                }
                nodes[nodeIndex].boundsMin = aggregate.boundsMin;
                nodes[nodeIndex].boundsMax = aggregate.boundsMax;

                const uint32_t count = end - begin;
                if (count <= kMaxLeafSize || depth >= kMaxDepth)
                {
                    nodes[nodeIndex].leftFirst = begin;
                    nodes[nodeIndex].count = count;
                    return;
                }

                const Math::Vec3 extent = centroidMax - centroidMin;
                int axis = 0;
                if (extent.y > extent.x) axis = 1;
                if (extent.z > extent[axis]) axis = 2;

                std::array<Bin, kBinCount> bins;
                for (uint32_t i = begin; i < end; ++i)
                {
                    const BuildItem &item = items[order[i]];
                    bins[binIndex(item, axis, centroidMin[axis], extent[axis])].add(item);
                }
                std::array<Bin, kBinCount> prefix;
                std::array<Bin, kBinCount> suffix;
                Bin accumulator;
                for (uint32_t i = 0; i < kBinCount; ++i)
                {
                    accumulator.add(bins[i]);
                    prefix[i] = accumulator;
                }
                accumulator = Bin();
                for (uint32_t i = kBinCount; i-- > 0;)
                {
                    accumulator.add(bins[i]);
                    suffix[i] = accumulator;
                }

                double bestCost = std::numeric_limits<double>::infinity();
                int bestSplit = -1;
                for (uint32_t split = 0; split + 1 < kBinCount; ++split)
                {
                    const Bin &left = prefix[split];
                    const Bin &right = suffix[split + 1];
                    if (left.count == 0 || right.count == 0) continue;
                    const double cost = surfaceArea(left.boundsMin, left.boundsMax) * left.count +
                                        surfaceArea(right.boundsMin, right.boundsMax) * right.count;
                    if (cost < bestCost)
                    {
                        bestCost = cost;
                        bestSplit = int(split);
                    }
                }

                uint32_t leftCount = 0;
                if (bestSplit >= 0)
                {
                    auto middle = std::stable_partition(
                        order.begin() + begin, order.begin() + end,
                        [&](uint32_t primitive)
                        {
                            return int(binIndex(items[primitive], axis, centroidMin[axis], extent[axis])) <= bestSplit;
                        });
                    leftCount = uint32_t(middle - (order.begin() + begin));
                }
                if (leftCount == 0 || leftCount == count)
                {
                    splitMedian(order, items, begin, end, axis);
                    leftCount = count / 2;
                }

                const uint32_t leftNode = uint32_t(nodes.size());
                nodes.resize(nodes.size() + 2);
                nodes[nodeIndex].leftFirst = leftNode;
                nodes[nodeIndex].count = 0;
                buildHierarchyRecursive(nodes, order, items, leftNode, begin, begin + leftCount, depth + 1);
                buildHierarchyRecursive(nodes, order, items, leftNode + 1, begin + leftCount, end, depth + 1);
            }

            void buildHierarchy(std::vector<BVHNode> &nodes, std::vector<uint32_t> &order,
                                const std::vector<BuildItem> &items)
            {
                if (items.empty()) return;
                nodes.reserve(items.size() * 2 - 1);
                nodes.emplace_back();
                buildHierarchyRecursive(nodes, order, items, 0, 0, uint32_t(items.size()), 0);
            }

            class BinaryWriter
            {
            public:
                explicit BinaryWriter(std::vector<uint8_t> &output) : output_(output) {}

                void bytes(const void *data, size_t size)
                {
                    const auto *bytes = static_cast<const uint8_t *>(data);
                    output_.insert(output_.end(), bytes, bytes + size);
                }
                void u32(uint32_t value)
                {
                    for (uint32_t i = 0; i < 4; ++i) output_.push_back(uint8_t(value >> (i * 8)));
                }
                void u64(uint64_t value)
                {
                    for (uint32_t i = 0; i < 8; ++i) output_.push_back(uint8_t(value >> (i * 8)));
                }
                void f32(float value)
                {
                    uint32_t bits;
                    std::memcpy(&bits, &value, sizeof(bits));
                    u32(bits);
                }
                void vec3(const Math::Vec3 &value)
                {
                    f32(value.x);
                    f32(value.y);
                    f32(value.z);
                }

            private:
                std::vector<uint8_t> &output_;
            };

            class BinaryReader
            {
            public:
                BinaryReader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

                bool bytes(void *destination, size_t size)
                {
                    if (size > size_ - offset_) return false;
                    std::memcpy(destination, data_ + offset_, size);
                    offset_ += size;
                    return true;
                }
                bool u32(uint32_t &value)
                {
                    if (sizeof(uint32_t) > size_ - offset_) return false;
                    value = 0;
                    for (uint32_t i = 0; i < 4; ++i) value |= uint32_t(data_[offset_++]) << (i * 8);
                    return true;
                }
                bool u64(uint64_t &value)
                {
                    if (sizeof(uint64_t) > size_ - offset_) return false;
                    value = 0;
                    for (uint32_t i = 0; i < 8; ++i) value |= uint64_t(data_[offset_++]) << (i * 8);
                    return true;
                }
                bool f32(float &value)
                {
                    uint32_t bits;
                    if (!u32(bits)) return false;
                    std::memcpy(&value, &bits, sizeof(value));
                    return true;
                }
                bool vec3(Math::Vec3 &value)
                {
                    return f32(value.x) && f32(value.y) && f32(value.z);
                }
                size_t offset() const { return offset_; }

            private:
                const uint8_t *data_ = nullptr;
                size_t size_ = 0;
                size_t offset_ = 0;
            };

            bool computeInstanceItem(const Instance &instance, size_t index, BuildItem &item, std::string *error)
            {
                if (!instance.blas) return fail(error, "TLAS instance " + std::to_string(index) + " has a null BLAS");
                if (!instance.blas->valid())
                    return fail(error, "TLAS instance " + std::to_string(index) + " references an unbuilt BLAS");
                if (!finite(instance.transform) || !finite(instance.inverseTransform))
                    return fail(error, "TLAS instance " + std::to_string(index) + " has a non-finite transform");
                if (instance.blas->nodes().empty())
                {
                    item.boundsMin = item.boundsMax = item.centroid = Math::Vec3(0.0f);
                    return true;
                }

                const BVHNode &root = instance.blas->nodes().front();
                item.boundsMin = Math::Vec3(std::numeric_limits<float>::infinity());
                item.boundsMax = Math::Vec3(-std::numeric_limits<float>::infinity());
                for (uint32_t corner = 0; corner < 8; ++corner)
                {
                    const Math::Vec3 p((corner & 1) ? root.boundsMax.x : root.boundsMin.x,
                                       (corner & 2) ? root.boundsMax.y : root.boundsMin.y,
                                       (corner & 4) ? root.boundsMax.z : root.boundsMin.z);
                    const Math::Vec3 transformed = instance.transform.transformPoint(p);
                    if (!finite(transformed))
                        return fail(error, "TLAS instance " + std::to_string(index) + " produced non-finite bounds");
                    item.boundsMin = Math::min(item.boundsMin, transformed);
                    item.boundsMax = Math::max(item.boundsMax, transformed);
                }
                item.centroid = centroid(item.boundsMin, item.boundsMax);
                return finite(item.centroid);
            }

            bool computeInstanceItems(const Instance *instances, size_t count,
                                      std::vector<BuildItem> &items, std::string *error)
            {
                if (count != 0 && !instances) return fail(error, "TLAS instance array is null");
                items.resize(count);
                for (size_t i = 0; i < count; ++i)
                    if (!computeInstanceItem(instances[i], i, items[i], error)) return false;
                return true;
            }

            double determinant3x3(const Math::Mat4 &m)
            {
                const double a = m.m[0], b = m.m[4], c = m.m[8];
                const double d = m.m[1], e = m.m[5], f = m.m[9];
                const double g = m.m[2], h = m.m[6], i = m.m[10];
                return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
            }
        } // namespace

        Math::Vec3 BLAS::position(size_t vertexIndex) const
        {
            return loadPosition(positions_, positionStride_, vertexIndex);
        }

        bool BLAS::build(const void *positions, size_t positionStride, size_t vertexCount,
                         const uint32_t *indices, size_t indexCount, std::string *error)
        {
            clearError(error);
            try
            {
                if (vertexCount != 0 && !positions) return fail(error, "BLAS position array is null");
                if (positionStride < kPositionBytes) return fail(error, "BLAS position stride is less than float3");
                if (vertexCount > 1 && vertexCount - 1 >
                    (std::numeric_limits<size_t>::max() - kPositionBytes) / positionStride)
                    return fail(error, "BLAS position layout overflows size_t");
                if (indexCount != 0 && !indices) return fail(error, "BLAS index array is null");
                if (indexCount % 3 != 0) return fail(error, "BLAS index count is not a multiple of three");
                const size_t triangleCount = indexCount / 3;
                if (uint64_t(triangleCount) > kMaxPrimitiveCount) return fail(error, "BLAS has too many triangles");

                BLAS candidate;
                candidate.positions_ = static_cast<const uint8_t *>(positions);
                candidate.positionStride_ = positionStride;
                candidate.vertexCount_ = vertexCount;
                candidate.indices_ = indices;
                candidate.indexCount_ = indexCount;
                for (size_t i = 0; i < vertexCount; ++i)
                    if (!finite(candidate.position(i)))
                        return fail(error, "BLAS position " + std::to_string(i) + " is not finite");

                std::vector<BuildItem> items(triangleCount);
                candidate.triangleIndices_.resize(triangleCount);
                std::iota(candidate.triangleIndices_.begin(), candidate.triangleIndices_.end(), 0);
                for (size_t i = 0; i < triangleCount; ++i)
                {
                    const uint32_t ia = indices[i * 3 + 0];
                    const uint32_t ib = indices[i * 3 + 1];
                    const uint32_t ic = indices[i * 3 + 2];
                    if (size_t(ia) >= vertexCount || size_t(ib) >= vertexCount || size_t(ic) >= vertexCount)
                        return fail(error, "BLAS triangle " + std::to_string(i) + " has an out-of-range index");
                    const Math::Vec3 a = candidate.position(ia);
                    const Math::Vec3 b = candidate.position(ib);
                    const Math::Vec3 c = candidate.position(ic);
                    BuildItem &item = items[i];
                    item.boundsMin = Math::min(a, Math::min(b, c));
                    item.boundsMax = Math::max(a, Math::max(b, c));
                    item.centroid = centroid(item.boundsMin, item.boundsMax);
                }
                buildHierarchy(candidate.nodes_, candidate.triangleIndices_, items);
                candidate.built_ = true;
                *this = std::move(candidate);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "BLAS build ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "BLAS build exceeds container limits");
            }
        }

        bool BLAS::refit(std::string *error)
        {
            clearError(error);
            if (!built_) return fail(error, "BLAS has not been built");
            try
            {
                for (size_t i = 0; i < vertexCount_; ++i)
                    if (!finite(position(i))) return fail(error, "BLAS position " + std::to_string(i) + " is not finite");

                const size_t triangleCount = this->triangleCount();
                std::vector<BuildItem> items(triangleCount);
                for (size_t i = 0; i < triangleCount; ++i)
                {
                    const uint32_t ia = indices_[i * 3 + 0];
                    const uint32_t ib = indices_[i * 3 + 1];
                    const uint32_t ic = indices_[i * 3 + 2];
                    if (size_t(ia) >= vertexCount_ || size_t(ib) >= vertexCount_ || size_t(ic) >= vertexCount_)
                        return fail(error, "BLAS triangle " + std::to_string(i) + " has an out-of-range index");
                    const Math::Vec3 a = position(ia);
                    const Math::Vec3 b = position(ib);
                    const Math::Vec3 c = position(ic);
                    items[i].boundsMin = Math::min(a, Math::min(b, c));
                    items[i].boundsMax = Math::max(a, Math::max(b, c));
                    items[i].centroid = centroid(items[i].boundsMin, items[i].boundsMax);
                }

                std::vector<BVHNode> updatedNodes = nodes_;
                for (size_t reverse = updatedNodes.size(); reverse-- > 0;)
                {
                    const BVHNode oldNode = updatedNodes[reverse];
                    BVHNode &node = updatedNodes[reverse];
                    if (oldNode.isLeaf())
                    {
                        const uint32_t first = oldNode.leftFirst;
                        const uint32_t last = first + oldNode.count;
                        const BuildItem &firstItem = items[triangleIndices_[first]];
                        node.boundsMin = firstItem.boundsMin;
                        node.boundsMax = firstItem.boundsMax;
                        for (uint32_t i = first + 1; i < last; ++i)
                        {
                            const BuildItem &item = items[triangleIndices_[i]];
                            node.boundsMin = Math::min(node.boundsMin, item.boundsMin);
                            node.boundsMax = Math::max(node.boundsMax, item.boundsMax);
                        }
                    }
                    else
                    {
                        const BVHNode &left = updatedNodes[oldNode.leftFirst];
                        const BVHNode &right = updatedNodes[oldNode.leftFirst + 1];
                        node.boundsMin = Math::min(left.boundsMin, right.boundsMin);
                        node.boundsMax = Math::max(left.boundsMax, right.boundsMax);
                    }
                }
                nodes_.swap(updatedNodes);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "BLAS refit ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "BLAS refit exceeds container limits");
            }
        }

        void BLAS::clear()
        {
            *this = BLAS();
        }

        bool BLAS::trace(const Ray &ray, Hit *hit, bool any, bool flipWinding) const
        {
            if (hit) *hit = Hit();
            if (!built_ || nodes_.empty() || !validRay(ray)) return false;

            std::array<uint32_t, kStackCapacity> stack;
            size_t stackSize = 1;
            stack[0] = 0;
            Hit best;
            float closest = ray.tMax;
            while (stackSize != 0)
            {
                const uint32_t nodeIndex = stack[--stackSize];
                const BVHNode &node = nodes_[nodeIndex];
                if (!intersectAABB(node, ray, ray.tMin, closest)) continue;
                if (node.isLeaf())
                {
                    const uint32_t last = node.leftFirst + node.count;
                    for (uint32_t i = node.leftFirst; i < last; ++i)
                    {
                        const uint32_t primitive = triangleIndices_[i];
                        const uint32_t ia = indices_[primitive * 3 + 0];
                        const uint32_t ib = indices_[primitive * 3 + 1];
                        const uint32_t ic = indices_[primitive * 3 + 2];
                        Hit candidate;
                        if (!intersectTriangle(ray, position(ia), position(ib), position(ic),
                                               ray.cullBackFace, flipWinding, candidate.t, candidate.u,
                                               candidate.v, candidate.normal, candidate.backFace))
                            continue;
                        candidate.position = ray.origin + ray.direction * candidate.t;
                        candidate.primitiveIndex = primitive;
                        candidate.blas = this;
                        if (any)
                        {
                            if (hit) *hit = candidate;
                            return true;
                        }
                        if (candidate.t < closest ||
                            (candidate.t == closest && primitive < best.primitiveIndex))
                        {
                            closest = candidate.t;
                            best = candidate;
                        }
                    }
                }
                else
                {
                    stack[stackSize++] = node.leftFirst + 1;
                    stack[stackSize++] = node.leftFirst;
                }
            }
            if (best.valid())
            {
                if (hit) *hit = best;
                return true;
            }
            return false;
        }

        bool BLAS::rayCast(const Ray &ray, Hit &hit) const
        {
            return trace(ray, &hit, false, false);
        }

        bool BLAS::rayAny(const Ray &ray) const
        {
            return trace(ray, nullptr, true, false);
        }

        bool BLAS::rayAny(const Ray &ray, Hit &hit) const
        {
            return trace(ray, &hit, true, false);
        }

        bool BLAS::validate(std::string *error) const
        {
            if (!built_) return fail(error, "BLAS has not been built");
            if (vertexCount_ != 0 && !positions_) return fail(error, "BLAS position array is null");
            if (indexCount_ != 0 && !indices_) return fail(error, "BLAS index array is null");
            if (positionStride_ < kPositionBytes) return fail(error, "BLAS position stride is invalid");
            if (indexCount_ % 3 != 0 || uint64_t(triangleCount()) > kMaxPrimitiveCount)
                return fail(error, "BLAS geometry counts are invalid");
            if (geometryOwned_ && (ownedPositions_.size() != vertexCount_ || ownedIndices_.size() != indexCount_))
                return fail(error, "BLAS owned geometry sizes are inconsistent");

            for (size_t i = 0; i < vertexCount_; ++i)
                if (!finite(position(i))) return fail(error, "BLAS position " + std::to_string(i) + " is not finite");
            const size_t triangleCount = this->triangleCount();
            for (size_t i = 0; i < indexCount_; ++i)
                if (size_t(indices_[i]) >= vertexCount_)
                    return fail(error, "BLAS index " + std::to_string(i) + " is out of range");
            if (triangleIndices_.size() != triangleCount) return fail(error, "BLAS triangle order size is inconsistent");
            if (triangleCount == 0)
            {
                if (!nodes_.empty()) return fail(error, "Empty BLAS must not have nodes");
                return true;
            }
            if (nodes_.empty() || nodes_.size() > std::numeric_limits<uint32_t>::max())
                return fail(error, "BLAS node count is invalid");

            std::vector<uint8_t> primitiveSeen(triangleCount, 0);
            for (uint32_t primitive : triangleIndices_)
            {
                if (primitive >= triangleCount) return fail(error, "BLAS triangle order contains an invalid primitive");
                if (primitiveSeen[primitive]) return fail(error, "BLAS triangle order is not a permutation");
                primitiveSeen[primitive] = 1;
            }
            for (const BVHNode &node : nodes_)
            {
                if (!finite(node.boundsMin) || !finite(node.boundsMax) ||
                    node.boundsMin.x > node.boundsMax.x || node.boundsMin.y > node.boundsMax.y ||
                    node.boundsMin.z > node.boundsMax.z)
                    return fail(error, "BLAS node has invalid bounds");
            }

            struct StackEntry
            {
                uint32_t node;
                uint32_t depth;
            };
            std::vector<StackEntry> stack;
            std::vector<uint8_t> nodeState(nodes_.size(), 0);
            std::vector<uint8_t> orderCovered(triangleCount, 0);
            stack.push_back({0, 0});
            nodeState[0] = 1;
            size_t visited = 0;
            size_t leafCount = 0;
            while (!stack.empty())
            {
                const StackEntry entry = stack.back();
                stack.pop_back();
                if (entry.depth > kMaxDepth) return fail(error, "BLAS hierarchy exceeds traversal stack capacity");
                const BVHNode &node = nodes_[entry.node];
                ++visited;
                if (node.isLeaf())
                {
                    ++leafCount;
                    const size_t first = node.leftFirst;
                    const size_t count = node.count;
                    if (first > triangleCount || count > triangleCount - first)
                        return fail(error, "BLAS leaf range is out of bounds");
                    for (size_t i = first; i < first + count; ++i)
                    {
                        if (orderCovered[i]) return fail(error, "BLAS leaf ranges overlap or do not partition the order");
                        orderCovered[i] = 1;
                        const uint32_t primitive = triangleIndices_[i];
                        const Math::Vec3 a = position(indices_[primitive * 3 + 0]);
                        const Math::Vec3 b = position(indices_[primitive * 3 + 1]);
                        const Math::Vec3 c = position(indices_[primitive * 3 + 2]);
                        const Math::Vec3 minimum = Math::min(a, Math::min(b, c));
                        const Math::Vec3 maximum = Math::max(a, Math::max(b, c));
                        if (node.boundsMin.x > minimum.x || node.boundsMin.y > minimum.y ||
                            node.boundsMin.z > minimum.z || node.boundsMax.x < maximum.x ||
                            node.boundsMax.y < maximum.y || node.boundsMax.z < maximum.z)
                            return fail(error, "BLAS leaf bounds do not contain their triangles");
                    }
                }
                else
                {
                    const uint32_t left = node.leftFirst;
                    if (left >= nodes_.size() || left == InvalidIndex || left + 1 >= nodes_.size())
                        return fail(error, "BLAS internal node has invalid children");
                    const uint32_t right = left + 1;
                    if (nodeState[left] || nodeState[right])
                        return fail(error, "BLAS hierarchy contains a cycle or shared child");
                    const BVHNode &leftNode = nodes_[left];
                    const BVHNode &rightNode = nodes_[right];
                    if (node.boundsMin.x > leftNode.boundsMin.x || node.boundsMin.y > leftNode.boundsMin.y ||
                        node.boundsMin.z > leftNode.boundsMin.z || node.boundsMax.x < leftNode.boundsMax.x ||
                        node.boundsMax.y < leftNode.boundsMax.y || node.boundsMax.z < leftNode.boundsMax.z ||
                        node.boundsMin.x > rightNode.boundsMin.x || node.boundsMin.y > rightNode.boundsMin.y ||
                        node.boundsMin.z > rightNode.boundsMin.z || node.boundsMax.x < rightNode.boundsMax.x ||
                        node.boundsMax.y < rightNode.boundsMax.y || node.boundsMax.z < rightNode.boundsMax.z)
                        return fail(error, "BLAS parent bounds do not contain their children");
                    nodeState[left] = nodeState[right] = 1;
                    stack.push_back({right, entry.depth + 1});
                    stack.push_back({left, entry.depth + 1});
                }
            }
            if (visited != nodes_.size()) return fail(error, "BLAS hierarchy contains unreachable nodes");
            if (nodes_.size() != leafCount * 2 - 1) return fail(error, "BLAS hierarchy is not a full binary tree");
            for (uint8_t covered : orderCovered)
                if (!covered) return fail(error, "BLAS leaves do not cover the complete triangle order");
            return true;
        }

        bool BLAS::exportBinary(std::vector<uint8_t> &output, std::string *error) const
        {
            clearError(error);
            try
            {
                if (!validate(error)) return false;
                uint64_t totalSize = kBinaryHeaderSize;
                uint64_t sectionSize = 0;
                const uint64_t vertexCount = vertexCount_;
                const uint64_t indexCount = indexCount_;
                const uint64_t nodeCount = nodes_.size();
                const uint64_t orderCount = triangleIndices_.size();
                if (!checkedMultiply(vertexCount, 12, sectionSize) || !checkedAdd(totalSize, sectionSize, totalSize) ||
                    !checkedMultiply(indexCount, 4, sectionSize) || !checkedAdd(totalSize, sectionSize, totalSize) ||
                    !checkedMultiply(nodeCount, 32, sectionSize) || !checkedAdd(totalSize, sectionSize, totalSize) ||
                    !checkedMultiply(orderCount, 4, sectionSize) || !checkedAdd(totalSize, sectionSize, totalSize) ||
                    totalSize > std::numeric_limits<size_t>::max())
                    return fail(error, "BLAS binary size overflows the host address space");

                std::vector<uint8_t> candidate;
                candidate.reserve(size_t(totalSize));
                BinaryWriter writer(candidate);
                writer.bytes(kBinaryMagic, sizeof(kBinaryMagic));
                writer.u32(CpuBvhBinaryVersion);
                writer.u32(kBinaryHeaderSize);
                writer.u64(totalSize);
                writer.u64(vertexCount);
                writer.u64(indexCount);
                writer.u64(nodeCount);
                writer.u64(orderCount);
                writer.u32(0); // flags
                writer.u32(0); // reserved
                for (size_t i = 0; i < vertexCount_; ++i) writer.vec3(position(i));
                for (size_t i = 0; i < indexCount_; ++i) writer.u32(indices_[i]);
                for (const BVHNode &node : nodes_)
                {
                    writer.vec3(node.boundsMin);
                    writer.vec3(node.boundsMax);
                    writer.u32(node.leftFirst);
                    writer.u32(node.count);
                }
                for (uint32_t primitive : triangleIndices_) writer.u32(primitive);
                if (candidate.size() != totalSize) return fail(error, "Internal BLAS binary size mismatch");
                output.swap(candidate);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "BLAS export ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "BLAS export exceeds container limits");
            }
        }

        bool BLAS::importBinary(const uint8_t *data, size_t size, std::string *error)
        {
            clearError(error);
            if (!data) return fail(error, "BLAS binary input is null");
            if (size < kBinaryHeaderSize) return fail(error, "BLAS binary header is truncated");
            try
            {
                BinaryReader reader(data, size);
                uint8_t magic[8];
                uint32_t version, headerSize, flags, reserved;
                uint64_t totalSize, vertexCount, indexCount, nodeCount, orderCount;
                if (!reader.bytes(magic, sizeof(magic)) || !reader.u32(version) || !reader.u32(headerSize) ||
                    !reader.u64(totalSize) || !reader.u64(vertexCount) || !reader.u64(indexCount) ||
                    !reader.u64(nodeCount) || !reader.u64(orderCount) || !reader.u32(flags) || !reader.u32(reserved))
                    return fail(error, "BLAS binary header is truncated");
                if (std::memcmp(magic, kBinaryMagic, sizeof(magic)) != 0) return fail(error, "BLAS binary magic is invalid");
                if (version != CpuBvhBinaryVersion) return fail(error, "Unsupported BLAS binary version");
                if (headerSize != kBinaryHeaderSize || flags != 0 || reserved != 0)
                    return fail(error, "BLAS binary header flags or size are invalid");
                if (totalSize != size) return fail(error, "BLAS binary total size does not match the input");
                if (indexCount % 3 != 0 || orderCount != indexCount / 3 || orderCount > kMaxPrimitiveCount ||
                    nodeCount > std::numeric_limits<uint32_t>::max())
                    return fail(error, "BLAS binary geometry counts are invalid");
                if ((orderCount == 0) != (nodeCount == 0))
                    return fail(error, "BLAS binary node and triangle counts are inconsistent");

                uint64_t expectedSize = headerSize;
                uint64_t sectionSize;
                if (!checkedMultiply(vertexCount, 12, sectionSize) || !checkedAdd(expectedSize, sectionSize, expectedSize) ||
                    !checkedMultiply(indexCount, 4, sectionSize) || !checkedAdd(expectedSize, sectionSize, expectedSize) ||
                    !checkedMultiply(nodeCount, 32, sectionSize) || !checkedAdd(expectedSize, sectionSize, expectedSize) ||
                    !checkedMultiply(orderCount, 4, sectionSize) || !checkedAdd(expectedSize, sectionSize, expectedSize) ||
                    expectedSize != totalSize)
                    return fail(error, "BLAS binary section sizes are inconsistent");
                if (vertexCount > std::numeric_limits<size_t>::max() || indexCount > std::numeric_limits<size_t>::max() ||
                    nodeCount > std::numeric_limits<size_t>::max() || orderCount > std::numeric_limits<size_t>::max())
                    return fail(error, "BLAS binary counts exceed the host address space");

                BLAS candidate;
                candidate.ownedPositions_.resize(size_t(vertexCount));
                for (Math::Vec3 &p : candidate.ownedPositions_)
                    if (!reader.vec3(p)) return fail(error, "BLAS binary position section is truncated");
                candidate.ownedIndices_.resize(size_t(indexCount));
                for (uint32_t &index : candidate.ownedIndices_)
                    if (!reader.u32(index)) return fail(error, "BLAS binary index section is truncated");
                candidate.nodes_.resize(size_t(nodeCount));
                for (BVHNode &node : candidate.nodes_)
                {
                    if (!reader.vec3(node.boundsMin) || !reader.vec3(node.boundsMax) ||
                        !reader.u32(node.leftFirst) || !reader.u32(node.count))
                        return fail(error, "BLAS binary node section is truncated");
                }
                candidate.triangleIndices_.resize(size_t(orderCount));
                for (uint32_t &primitive : candidate.triangleIndices_)
                    if (!reader.u32(primitive)) return fail(error, "BLAS binary triangle order is truncated");
                if (reader.offset() != size) return fail(error, "BLAS binary has trailing or missing data");

                candidate.vertexCount_ = size_t(vertexCount);
                candidate.indexCount_ = size_t(indexCount);
                candidate.positionStride_ = sizeof(Math::Vec3);
                candidate.positions_ = reinterpret_cast<const uint8_t *>(candidate.ownedPositions_.data());
                candidate.indices_ = candidate.ownedIndices_.data();
                candidate.geometryOwned_ = true;
                candidate.built_ = true;
                if (!candidate.validate(error)) return false;
                *this = std::move(candidate);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "BLAS import ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "BLAS import exceeds container limits");
            }
        }

        bool TLAS::rebuild(const Instance *instances, size_t instanceCount, std::string *error)
        {
            clearError(error);
            if (uint64_t(instanceCount) > kMaxPrimitiveCount) return fail(error, "TLAS has too many instances");
            if (instanceCount != 0 && !instances) return fail(error, "TLAS instance array is null");
            try
            {
                TLAS candidate;
                if (instanceCount != 0) candidate.instances_.assign(instances, instances + instanceCount);
                std::vector<BuildItem> items;
                if (!computeInstanceItems(instances, instanceCount, items, error)) return false;
                candidate.instanceIndices_.resize(instanceCount);
                std::iota(candidate.instanceIndices_.begin(), candidate.instanceIndices_.end(), 0);
                buildHierarchy(candidate.nodes_, candidate.instanceIndices_, items);
                candidate.built_ = true;
                *this = std::move(candidate);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "TLAS rebuild ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "TLAS rebuild exceeds container limits");
            }
        }

        bool TLAS::rebuild(std::string *error)
        {
            return rebuild(instances_.data(), instances_.size(), error);
        }

        bool TLAS::refit(const Instance *instances, size_t instanceCount, bool replaceInstances, std::string *error)
        {
            try
            {
                std::vector<BuildItem> items;
                if (!computeInstanceItems(instances, instanceCount, items, error)) return false;
                std::vector<BVHNode> updatedNodes = nodes_;
                for (size_t reverse = updatedNodes.size(); reverse-- > 0;)
                {
                    const BVHNode oldNode = updatedNodes[reverse];
                    BVHNode &node = updatedNodes[reverse];
                    if (oldNode.isLeaf())
                    {
                        const uint32_t last = oldNode.leftFirst + oldNode.count;
                        const BuildItem &firstItem = items[instanceIndices_[oldNode.leftFirst]];
                        node.boundsMin = firstItem.boundsMin;
                        node.boundsMax = firstItem.boundsMax;
                        for (uint32_t i = oldNode.leftFirst + 1; i < last; ++i)
                        {
                            const BuildItem &item = items[instanceIndices_[i]];
                            node.boundsMin = Math::min(node.boundsMin, item.boundsMin);
                            node.boundsMax = Math::max(node.boundsMax, item.boundsMax);
                        }
                    }
                    else
                    {
                        const BVHNode &left = updatedNodes[oldNode.leftFirst];
                        const BVHNode &right = updatedNodes[oldNode.leftFirst + 1];
                        node.boundsMin = Math::min(left.boundsMin, right.boundsMin);
                        node.boundsMax = Math::max(left.boundsMax, right.boundsMax);
                    }
                }
                if (replaceInstances)
                {
                    std::vector<Instance> updatedInstances;
                    if (instanceCount != 0) updatedInstances.assign(instances, instances + instanceCount);
                    instances_.swap(updatedInstances);
                }
                nodes_.swap(updatedNodes);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "TLAS update ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "TLAS update exceeds container limits");
            }
        }

        bool TLAS::update(std::string *error)
        {
            clearError(error);
            if (!built_) return fail(error, "TLAS has not been built");
            return refit(instances_.data(), instances_.size(), false, error);
        }

        bool TLAS::update(const Instance *instances, size_t instanceCount, std::string *error)
        {
            clearError(error);
            if (!built_) return fail(error, "TLAS has not been built");
            if (instanceCount != instances_.size()) return fail(error, "TLAS update requires the existing instance count");
            if (instanceCount != 0 && !instances) return fail(error, "TLAS instance array is null");
            return refit(instances, instanceCount, true, error);
        }

        void TLAS::clear()
        {
            *this = TLAS();
        }

        bool TLAS::trace(const Ray &ray, Hit *hit, bool any) const
        {
            if (hit) *hit = Hit();
            if (!built_ || nodes_.empty() || !validRay(ray)) return false;

            std::array<uint32_t, kStackCapacity> stack;
            size_t stackSize = 1;
            stack[0] = 0;
            Hit best;
            float closest = ray.tMax;
            while (stackSize != 0)
            {
                const BVHNode &node = nodes_[stack[--stackSize]];
                if (!intersectAABB(node, ray, ray.tMin, closest)) continue;
                if (!node.isLeaf())
                {
                    stack[stackSize++] = node.leftFirst + 1;
                    stack[stackSize++] = node.leftFirst;
                    continue;
                }

                const uint32_t last = node.leftFirst + node.count;
                for (uint32_t i = node.leftFirst; i < last; ++i)
                {
                    const uint32_t instanceIndex = instanceIndices_[i];
                    const Instance &instance = instances_[instanceIndex];
                    if ((ray.mask & instance.mask) == 0 || instance.blas->empty()) continue;
                    Ray localRay = ray;
                    localRay.origin = instance.inverseTransform.transformPoint(ray.origin);
                    localRay.direction = instance.inverseTransform.transformDirection(ray.direction);
                    localRay.tMax = closest;
                    const bool flipWinding = determinant3x3(instance.transform) < 0.0;
                    Hit candidate;
                    if (!instance.blas->trace(localRay, &candidate, any, flipWinding)) continue;

                    Math::Vec3 worldNormal = instance.inverseTransform.transposed().transformDirection(candidate.normal);
                    if (flipWinding) worldNormal = -worldNormal;
                    candidate.normal = normalized(worldNormal);
                    candidate.position = ray.origin + ray.direction * candidate.t;
                    candidate.instanceIndex = instanceIndex;
                    candidate.userData = instance.userData;
                    if (candidate.normal.x != 0.0f || candidate.normal.y != 0.0f || candidate.normal.z != 0.0f)
                        candidate.backFace = Math::dot(candidate.normal, ray.direction) > 0.0f;
                    if (any)
                    {
                        if (hit) *hit = candidate;
                        return true;
                    }
                    if (candidate.t < closest ||
                        (candidate.t == closest && (instanceIndex < best.instanceIndex ||
                         (instanceIndex == best.instanceIndex && candidate.primitiveIndex < best.primitiveIndex))))
                    {
                        closest = candidate.t;
                        best = candidate;
                    }
                }
            }
            if (best.valid())
            {
                if (hit) *hit = best;
                return true;
            }
            return false;
        }

        bool TLAS::rayCast(const Ray &ray, Hit &hit) const
        {
            return trace(ray, &hit, false);
        }

        bool TLAS::rayAny(const Ray &ray) const
        {
            return trace(ray, nullptr, true);
        }

        bool TLAS::rayAny(const Ray &ray, Hit &hit) const
        {
            return trace(ray, &hit, true);
        }
    } // namespace RT
} // namespace Genesis
