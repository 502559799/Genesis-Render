#include "rt/hybrid_baker.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <new>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Genesis
{
    namespace RT
    {
        namespace
        {
            static_assert(sizeof(float) == sizeof(uint32_t), "Hybrid baking requires 32-bit float");
            static_assert(std::numeric_limits<float>::is_iec559, "Hybrid baking requires IEEE-754 float");
            static_assert(CpuBvhBinaryVersion == 1, "Hybrid package version 1 requires BLAS binary version 1");

            using Clock = std::chrono::steady_clock;
            constexpr uint64_t kHeaderSize = 64;
            constexpr uint64_t kMeshRecordSize = 16;
            constexpr uint64_t kInstanceRecordSize = 64;
            constexpr uint64_t kBlasHeaderSize = 64;
            constexpr size_t kHashOffset = 40;
            constexpr size_t kHashSize = 8;
            constexpr uint8_t kMagic[8] = {'G', 'S', 'H', 'Y', 'B', 0, 0, 0};
            constexpr uint64_t kFnvOffset = 14695981039346656037ull;
            constexpr uint64_t kFnvPrime = 1099511628211ull;
            constexpr size_t kIOChunkSize = 16 * 1024 * 1024;

            void clearError(std::string *error)
            {
                if (error) error->clear();
            }

            bool fail(std::string *error, const std::string &message)
            {
                if (error) *error = message;
                return false;
            }

            double elapsedMilliseconds(Clock::time_point start)
            {
                return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            }

            int openExclusive(const std::filesystem::path &path)
            {
#if defined(_WIN32)
                return ::_wopen(path.c_str(), _O_WRONLY | _O_BINARY | _O_CREAT | _O_EXCL | _O_NOINHERIT,
                                _S_IREAD | _S_IWRITE);
#else
                int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
                flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
                flags |= O_NOFOLLOW;
#endif
                return ::open(path.c_str(), flags, 0666);
#endif
            }

            int closeDescriptor(int descriptor)
            {
#if defined(_WIN32)
                return ::_close(descriptor);
#else
                return ::close(descriptor);
#endif
            }

            std::string systemError(int value)
            {
                return std::error_code(value, std::generic_category()).message();
            }

            bool writeDescriptor(int descriptor, const uint8_t *data, size_t size, std::string &message)
            {
                size_t offset = 0;
                while (offset < size)
                {
                    const size_t count = std::min(kIOChunkSize, size - offset);
#if defined(_WIN32)
                    const int written = ::_write(descriptor, data + offset, static_cast<unsigned int>(count));
#else
                    const ssize_t written = ::write(descriptor, data + offset, count);
#endif
                    if (written < 0)
                    {
                        if (errno == EINTR) continue;
                        message = systemError(errno);
                        return false;
                    }
                    if (written == 0)
                    {
                        message = "zero-length write";
                        return false;
                    }
                    offset += static_cast<size_t>(written);
                }
                return true;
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

            bool tableLayout(uint64_t meshCount, uint64_t instanceCount,
                             uint64_t &meshBytes, uint64_t &instanceBytes, uint64_t &payloadOffset)
            {
                return checkedMultiply(meshCount, kMeshRecordSize, meshBytes) &&
                       checkedMultiply(instanceCount, kInstanceRecordSize, instanceBytes) &&
                       checkedAdd(kHeaderSize, meshBytes, payloadOffset) &&
                       checkedAdd(payloadOffset, instanceBytes, payloadOffset);
            }

            void hashBytes(uint64_t &hash, const uint8_t *data, size_t size)
            {
                for (size_t i = 0; i < size; ++i)
                {
                    hash ^= data[i];
                    hash *= kFnvPrime;
                }
            }

            uint64_t packageHash(const uint8_t *data, size_t size)
            {
                uint64_t hash = kFnvOffset;
                hashBytes(hash, data, kHashOffset);
                hashBytes(hash, data + kHashOffset + kHashSize, size - kHashOffset - kHashSize);
                return hash;
            }

            void storeU64(uint8_t *destination, uint64_t value)
            {
                for (uint32_t i = 0; i < 8; ++i) destination[i] = uint8_t(value >> (i * 8));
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

            private:
                std::vector<uint8_t> &output_;
            };

            class BinaryReader
            {
            public:
                BinaryReader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

                bool bytes(void *destination, size_t size)
                {
                    if (!canRead(size)) return false;
                    std::memcpy(destination, data_ + offset_, size);
                    offset_ += size;
                    return true;
                }
                bool u32(uint32_t &value)
                {
                    if (!canRead(4)) return false;
                    value = 0;
                    for (uint32_t i = 0; i < 4; ++i) value |= uint32_t(data_[offset_++]) << (i * 8);
                    return true;
                }
                bool u64(uint64_t &value)
                {
                    if (!canRead(8)) return false;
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

            private:
                bool canRead(size_t size) const
                {
                    return offset_ <= size_ && size <= size_ - offset_;
                }

                const uint8_t *data_ = nullptr;
                size_t size_ = 0;
                size_t offset_ = 0;
            };

            bool instanceMatrices(const HybridInstanceDesc &desc, Math::Mat4 &transform,
                                  Math::Mat4 &inverse)
            {
                for (float value : desc.transform)
                    if (!std::isfinite(value)) return false;

                transform = Math::Mat4::identity();
                for (uint32_t row = 0; row < 3; ++row)
                    for (uint32_t column = 0; column < 4; ++column)
                        transform.m[column * 4 + row] = desc.transform[row * 4 + column];

                const double a00 = transform.at(0, 0), a01 = transform.at(0, 1);
                const double a02 = transform.at(0, 2), a03 = transform.at(0, 3);
                const double a10 = transform.at(1, 0), a11 = transform.at(1, 1);
                const double a12 = transform.at(1, 2), a13 = transform.at(1, 3);
                const double a20 = transform.at(2, 0), a21 = transform.at(2, 1);
                const double a22 = transform.at(2, 2), a23 = transform.at(2, 3);
                const double determinant = a00 * (a11 * a22 - a12 * a21) -
                                           a01 * (a10 * a22 - a12 * a20) +
                                           a02 * (a10 * a21 - a11 * a20);
                if (!std::isfinite(determinant) || determinant == 0.0) return false;

                const double inverseValues[3][4] = {
                    {(a11 * a22 - a12 * a21) / determinant,
                     (a02 * a21 - a01 * a22) / determinant,
                     (a01 * a12 - a02 * a11) / determinant, 0.0},
                    {(a12 * a20 - a10 * a22) / determinant,
                     (a00 * a22 - a02 * a20) / determinant,
                     (a02 * a10 - a00 * a12) / determinant, 0.0},
                    {(a10 * a21 - a11 * a20) / determinant,
                     (a01 * a20 - a00 * a21) / determinant,
                     (a00 * a11 - a01 * a10) / determinant, 0.0}};
                const double translation[3] = {a03, a13, a23};

                inverse = Math::Mat4::identity();
                for (uint32_t row = 0; row < 3; ++row)
                {
                    for (uint32_t column = 0; column < 4; ++column)
                    {
                        double value = inverseValues[row][column];
                        if (column == 3)
                        {
                            value = 0.0;
                            for (uint32_t k = 0; k < 3; ++k)
                                value -= inverseValues[row][k] * translation[k];
                        }
                        if (!std::isfinite(value) || std::fabs(value) > std::numeric_limits<float>::max())
                            return false;
                        const float stored = float(value);
                        inverse.m[column * 4 + row] = stored;
                    }
                }
                return true;
            }

            bool matricesEqual(const Math::Mat4 &a, const Math::Mat4 &b)
            {
                for (uint32_t i = 0; i < 16; ++i)
                    if (a.m[i] != b.m[i]) return false;
                return true;
            }

            bool makeRuntimeInstances(const std::vector<std::unique_ptr<BLAS>> &blases,
                                      const std::vector<HybridInstanceDesc> &descs,
                                      std::vector<Instance> &instances, std::string *error)
            {
                try
                {
                    std::vector<Instance> candidate(descs.size());
                    for (size_t i = 0; i < descs.size(); ++i)
                    {
                        const HybridInstanceDesc &desc = descs[i];
                        if (desc.meshIndex >= blases.size())
                            return fail(error, "Instance " + std::to_string(i) + " has an out-of-range mesh index");
                        const std::unique_ptr<BLAS> &blas = blases[desc.meshIndex];
                        if (!blas || !blas->valid())
                            return fail(error, "Instance " + std::to_string(i) + " references an invalid BLAS");
                        Math::Mat4 transform, inverse;
                        if (!instanceMatrices(desc, transform, inverse))
                            return fail(error, "Instance " + std::to_string(i) +
                                               " transform is not finite or is singular");
                        candidate[i] = Instance(blas.get(), transform, inverse, desc.mask, desc.userData);
                    }
                    instances.swap(candidate);
                    return true;
                }
                catch (const std::bad_alloc &)
                {
                    return fail(error, "Hybrid instance creation ran out of memory");
                }
                catch (const std::length_error &)
                {
                    return fail(error, "Hybrid instance creation exceeds container limits");
                }
            }

            bool expectedBlasBytes(const BLAS &blas, uint64_t &size)
            {
                uint64_t section;
                size = kBlasHeaderSize;
                return checkedMultiply(blas.vertexCount(), 12, section) && checkedAdd(size, section, size) &&
                       checkedMultiply(blas.indexCount(), 4, section) && checkedAdd(size, section, size) &&
                       checkedMultiply(blas.nodes().size(), 32, section) && checkedAdd(size, section, size) &&
                       checkedMultiply(blas.triangleIndices().size(), 4, section) && checkedAdd(size, section, size);
            }

            bool exportPackage(const std::vector<std::unique_ptr<BLAS>> &blases,
                               const std::vector<HybridInstanceDesc> &descs,
                               std::vector<uint8_t> &output, HybridBakeReport *report,
                               std::string *error, Clock::time_point start)
            {
                clearError(error);
                try
                {
                    if (blases.size() > HybridBakeMaxMeshCount)
                        return fail(error, "Hybrid scene exceeds the mesh count limit");
                    if (descs.size() > HybridBakeMaxInstanceCount)
                        return fail(error, "Hybrid scene exceeds the instance count limit");

                    uint64_t meshBytes, instanceBytes, payloadOffset;
                    if (!tableLayout(blases.size(), descs.size(), meshBytes, instanceBytes, payloadOffset) ||
                        payloadOffset > HybridBakeMaxPackageBytes)
                        return fail(error, "Hybrid scene table size exceeds the package limit");

                    std::vector<Instance> runtimeInstances;
                    if (!makeRuntimeInstances(blases, descs, runtimeInstances, error)) return false;
                    TLAS tlas;
                    std::string tlasError;
                    if (!tlas.rebuild(runtimeInstances, &tlasError))
                        return fail(error, "Hybrid TLAS build failed: " + tlasError);

                    std::vector<std::vector<uint8_t>> images(blases.size());
                    HybridBakeReport candidateReport;
                    candidateReport.meshCount = uint32_t(blases.size());
                    candidateReport.instanceCount = uint32_t(descs.size());
                    candidateReport.tlasNodeCount = tlas.nodes().size();
                    uint64_t totalSize = payloadOffset;
                    for (size_t i = 0; i < blases.size(); ++i)
                    {
                        if (!blases[i]) return fail(error, "Mesh " + std::to_string(i) + " has a null BLAS");
                        const BLAS &blas = *blases[i];
                        uint64_t expectedSize;
                        if (!expectedBlasBytes(blas, expectedSize) || expectedSize > HybridBakeMaxBlasBytes)
                            return fail(error, "Mesh " + std::to_string(i) + " exceeds the BLAS size limit");
                        std::string blasError;
                        if (!blas.exportBinary(images[i], &blasError))
                            return fail(error, "Mesh " + std::to_string(i) + " BLAS export failed: " + blasError);
                        if (images[i].size() != expectedSize)
                            return fail(error, "Mesh " + std::to_string(i) + " has an unexpected BLAS binary layout");
                        if (!checkedAdd(totalSize, images[i].size(), totalSize) ||
                            totalSize > HybridBakeMaxPackageBytes ||
                            totalSize > std::numeric_limits<size_t>::max())
                            return fail(error, "Hybrid scene exceeds the package size limit");
                        if (!checkedAdd(candidateReport.vertexCount, blas.vertexCount(), candidateReport.vertexCount) ||
                            !checkedAdd(candidateReport.triangleCount, blas.triangleCount(), candidateReport.triangleCount) ||
                            !checkedAdd(candidateReport.blasNodeCount, blas.nodes().size(), candidateReport.blasNodeCount))
                            return fail(error, "Hybrid scene report counters overflow");
                    }
                    if (!checkedAdd(candidateReport.blasNodeCount, candidateReport.tlasNodeCount,
                                    candidateReport.nodeCount))
                        return fail(error, "Hybrid scene node count overflows");

                    std::vector<uint8_t> candidate;
                    candidate.reserve(size_t(totalSize));
                    BinaryWriter writer(candidate);
                    writer.bytes(kMagic, sizeof(kMagic));
                    writer.u32(HybridBakeBinaryVersion);
                    writer.u32(uint32_t(kHeaderSize));
                    writer.u64(totalSize);
                    writer.u32(uint32_t(blases.size()));
                    writer.u32(uint32_t(descs.size()));
                    writer.u64(payloadOffset);
                    writer.u64(0); // Hash is excluded from its own calculation.
                    writer.u32(0); // flags
                    writer.u32(0); // reserved
                    writer.u64(0); // reserved

                    uint64_t imageOffset = payloadOffset;
                    for (const std::vector<uint8_t> &image : images)
                    {
                        writer.u64(imageOffset);
                        writer.u64(image.size());
                        imageOffset += image.size();
                    }
                    for (const HybridInstanceDesc &desc : descs)
                    {
                        writer.u32(desc.meshIndex);
                        writer.u32(desc.mask);
                        writer.u64(desc.userData);
                        for (float value : desc.transform) writer.f32(value);
                    }
                    for (const std::vector<uint8_t> &image : images)
                        if (!image.empty()) writer.bytes(image.data(), image.size());
                    if (candidate.size() != totalSize)
                        return fail(error, "Internal hybrid package size mismatch");

                    candidateReport.byteCount = candidate.size();
                    candidateReport.hash = packageHash(candidate.data(), candidate.size());
                    storeU64(candidate.data() + kHashOffset, candidateReport.hash);
                    candidateReport.elapsedMilliseconds = elapsedMilliseconds(start);
                    output.swap(candidate);
                    if (report) *report = candidateReport;
                    return true;
                }
                catch (const std::bad_alloc &)
                {
                    return fail(error, "Hybrid export ran out of memory");
                }
                catch (const std::length_error &)
                {
                    return fail(error, "Hybrid export exceeds container limits");
                }
            }

            bool hitsEqual(const Hit &a, const Hit &b)
            {
                if (a.valid() != b.valid()) return false;
                if (!a.valid()) return true;
                return a.primitiveIndex == b.primitiveIndex && a.instanceIndex == b.instanceIndex &&
                       a.userData == b.userData && a.blas == b.blas && a.t == b.t;
            }

            bool bruteRayCast(const BakedScene &scene, const Ray &ray, Hit &best)
            {
                best = Hit();
                float closest = ray.tMax;
                const std::vector<Instance> &instances = scene.instances();
                for (size_t i = 0; i < instances.size(); ++i)
                {
                    const Instance &instance = instances[i];
                    if (!instance.blas || (ray.mask & instance.mask) == 0 || instance.blas->empty()) continue;
                    Ray localRay = ray;
                    localRay.origin = instance.inverseTransform.transformPoint(ray.origin);
                    localRay.direction = instance.inverseTransform.transformDirection(ray.direction);
                    Hit candidate;
                    if (!instance.blas->rayCast(localRay, candidate)) continue;
                    candidate.instanceIndex = uint32_t(i);
                    candidate.userData = instance.userData;
                    if (candidate.t < closest ||
                        (candidate.t == closest && (i < best.instanceIndex ||
                         (i == best.instanceIndex && candidate.primitiveIndex < best.primitiveIndex))))
                    {
                        closest = candidate.t;
                        best = candidate;
                    }
                }
                return best.valid();
            }

            void addProbe(std::vector<Ray> &probes, const Math::Vec3 &origin,
                          const Math::Vec3 &direction, uint32_t mask)
            {
                if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
                    !std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z) ||
                    (direction.x == 0.0f && direction.y == 0.0f && direction.z == 0.0f))
                    return;
                Ray ray(origin, direction);
                ray.mask = mask;
                ray.cullBackFace = false;
                probes.push_back(ray);
            }
        } // namespace

        BakedScene::BakedScene(BakedScene &&other) noexcept
            : blases_(std::move(other.blases_)), instanceDescs_(std::move(other.instanceDescs_)),
              instances_(std::move(other.instances_)), tlas_(std::move(other.tlas_)),
              report_(other.report_), loaded_(other.loaded_)
        {
            other.report_ = HybridBakeReport();
            other.loaded_ = false;
        }

        BakedScene &BakedScene::operator=(BakedScene &&other) noexcept
        {
            if (this == &other) return *this;
            blases_ = std::move(other.blases_);
            instanceDescs_ = std::move(other.instanceDescs_);
            instances_ = std::move(other.instances_);
            tlas_ = std::move(other.tlas_);
            report_ = other.report_;
            loaded_ = other.loaded_;
            other.report_ = HybridBakeReport();
            other.loaded_ = false;
            return *this;
        }

        std::string HybridBakeReport::hashString() const
        {
            std::ostringstream stream;
            stream << "fnv1a64:" << std::hex << std::setfill('0') << std::setw(16) << hash;
            return stream.str();
        }

        bool HybridBaker::bake(const std::vector<MeshData> &meshes,
                               const std::vector<HybridInstanceDesc> &instances,
                               std::vector<uint8_t> &output, HybridBakeReport *report,
                               std::string *error)
        {
            clearError(error);
            const Clock::time_point start = Clock::now();
            try
            {
                if (meshes.size() > HybridBakeMaxMeshCount)
                    return fail(error, "Hybrid scene exceeds the mesh count limit");
                std::vector<std::unique_ptr<BLAS>> blases;
                blases.reserve(meshes.size());
                for (size_t i = 0; i < meshes.size(); ++i)
                {
                    const MeshData &mesh = meshes[i];
                    auto blas = std::make_unique<BLAS>();
                    std::string blasError;
                    if (!blas->build(mesh.vertices.data(), sizeof(Vertex), mesh.vertices.size(),
                                     mesh.indices.data(), mesh.indices.size(), &blasError))
                        return fail(error, "Mesh " + std::to_string(i) + " BLAS build failed: " + blasError);
                    blases.push_back(std::move(blas));
                }
                return exportPackage(blases, instances, output, report, error, start);
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "Hybrid bake ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "Hybrid bake exceeds container limits");
            }
        }

        bool HybridBaker::writeBinaryAtomically(const std::string &path,
                                                const std::vector<uint8_t> &data,
                                                std::string *error)
        {
            clearError(error);
            namespace fs = std::filesystem;
            fs::path temporary;
            bool temporaryCreated = false;
            int descriptor = -1;
            try
            {
                if (path.empty()) return fail(error, "Hybrid output path is empty");
                if (data.empty()) return fail(error, "Hybrid output image is empty");
                if (data.size() > HybridBakeMaxPackageBytes)
                    return fail(error, "Hybrid output image exceeds the package size limit");

                const fs::path target(path);
                if (target.filename().empty()) return fail(error, "Hybrid output path has no filename");
                fs::path directory = target.parent_path();
                if (directory.empty()) directory = ".";
                std::error_code ec;
                if (!fs::is_directory(directory, ec) || ec)
                    return fail(error, "Hybrid output directory does not exist: " + directory.string());

                static std::atomic<uint64_t> sequence{0};
                const uint64_t stamp = uint64_t(Clock::now().time_since_epoch().count());
                const uint64_t thread = uint64_t(std::hash<std::thread::id>()(std::this_thread::get_id()));
                const std::string base = target.filename().string() + ".tmp." + std::to_string(stamp) +
                                         "." + std::to_string(thread) + ".";
                for (uint32_t attempt = 0; attempt < 32; ++attempt)
                {
                    temporary = directory / (base + std::to_string(sequence.fetch_add(1)));
                    do
                    {
                        descriptor = openExclusive(temporary);
                    } while (descriptor < 0 && errno == EINTR);
                    if (descriptor >= 0)
                    {
                        temporaryCreated = true;
                        break;
                    }
                    const int openError = errno;
                    if (openError == EEXIST)
                    {
                        temporary.clear();
                        continue;
                    }
                    return fail(error, "Cannot exclusively create hybrid temporary file: " +
                                       temporary.string() + ": " + systemError(openError));
                }
                if (descriptor < 0) return fail(error, "Cannot allocate a unique hybrid temporary path");

                std::string writeError;
                if (!writeDescriptor(descriptor, data.data(), data.size(), writeError))
                {
                    closeDescriptor(descriptor);
                    descriptor = -1;
                    fs::remove(temporary, ec);
                    return fail(error, "Failed writing hybrid temporary file: " + temporary.string() +
                                       ": " + writeError);
                }
                if (closeDescriptor(descriptor) != 0)
                {
                    const int closeError = errno;
                    descriptor = -1;
                    fs::remove(temporary, ec);
                    return fail(error, "Failed closing hybrid temporary file: " + temporary.string() +
                                       ": " + systemError(closeError));
                }
                descriptor = -1;

                fs::rename(temporary, target, ec);
                if (ec)
                {
                    const std::string message = ec.message();
                    fs::remove(temporary, ec);
                    return fail(error, "Cannot atomically replace hybrid output: " + message);
                }
                temporaryCreated = false;
                return true;
            }
            catch (const std::bad_alloc &)
            {
                if (descriptor >= 0) closeDescriptor(descriptor);
                if (temporaryCreated)
                {
                    std::error_code ec;
                    fs::remove(temporary, ec);
                }
                return fail(error, "Hybrid file write ran out of memory");
            }
            catch (const std::exception &exception)
            {
                if (descriptor >= 0) closeDescriptor(descriptor);
                if (temporaryCreated)
                {
                    std::error_code ec;
                    fs::remove(temporary, ec);
                }
                return fail(error, std::string("Hybrid file write failed: ") + exception.what());
            }
        }

        bool HybridBaker::bakeToFile(const std::string &path,
                                     const std::vector<MeshData> &meshes,
                                     const std::vector<HybridInstanceDesc> &instances,
                                     HybridBakeReport *report, std::string *error)
        {
            clearError(error);
            const Clock::time_point start = Clock::now();
            std::vector<uint8_t> data;
            HybridBakeReport candidate;
            if (!bake(meshes, instances, data, &candidate, error)) return false;
            if (!writeBinaryAtomically(path, data, error)) return false;
            candidate.elapsedMilliseconds = elapsedMilliseconds(start);
            if (report) *report = candidate;
            return true;
        }

        bool BakedScene::importBinary(const uint8_t *data, size_t size, std::string *error)
        {
            clearError(error);
            const Clock::time_point start = Clock::now();
            try
            {
                if (!data) return fail(error, "Hybrid package input is null");
                if (size < kHeaderSize) return fail(error, "Hybrid package header is truncated");
                if (size > HybridBakeMaxPackageBytes)
                    return fail(error, "Hybrid package exceeds the package size limit");

                BinaryReader reader(data, size);
                uint8_t magic[8];
                uint32_t version, headerSize, meshCount, instanceCount, flags, reserved;
                uint64_t totalSize, payloadOffset, storedHash, reserved64;
                if (!reader.bytes(magic, sizeof(magic)) || !reader.u32(version) || !reader.u32(headerSize) ||
                    !reader.u64(totalSize) || !reader.u32(meshCount) || !reader.u32(instanceCount) ||
                    !reader.u64(payloadOffset) || !reader.u64(storedHash) || !reader.u32(flags) ||
                    !reader.u32(reserved) || !reader.u64(reserved64))
                    return fail(error, "Hybrid package header is truncated");
                if (std::memcmp(magic, kMagic, sizeof(kMagic)) != 0)
                    return fail(error, "Hybrid package magic is invalid");
                if (version != HybridBakeBinaryVersion)
                    return fail(error, "Unsupported hybrid package version: " + std::to_string(version));
                if (headerSize != kHeaderSize || flags != 0 || reserved != 0 || reserved64 != 0)
                    return fail(error, "Hybrid package header flags, reserved fields, or size are invalid");
                if (totalSize != size) return fail(error, "Hybrid package total size does not match the input");
                if (meshCount > HybridBakeMaxMeshCount || instanceCount > HybridBakeMaxInstanceCount)
                    return fail(error, "Hybrid package exceeds a count limit");

                uint64_t meshBytes, instanceBytes, expectedPayload;
                if (!tableLayout(meshCount, instanceCount, meshBytes, instanceBytes, expectedPayload) ||
                    expectedPayload > totalSize || payloadOffset != expectedPayload)
                    return fail(error, "Hybrid package table layout is invalid");
                if (packageHash(data, size) != storedHash)
                    return fail(error, "Hybrid package hash mismatch");

                struct ImageEntry
                {
                    uint64_t offset;
                    uint64_t size;
                };
                std::vector<ImageEntry> entries(meshCount);
                BinaryReader meshReader(data + kHeaderSize, size_t(meshBytes));
                uint64_t expectedOffset = payloadOffset;
                for (uint32_t i = 0; i < meshCount; ++i)
                {
                    if (!meshReader.u64(entries[i].offset) || !meshReader.u64(entries[i].size))
                        return fail(error, "Hybrid package mesh table is truncated");
                    if (entries[i].size < kBlasHeaderSize || entries[i].size > HybridBakeMaxBlasBytes ||
                        entries[i].size > std::numeric_limits<size_t>::max())
                        return fail(error, "Hybrid package BLAS size is invalid at mesh " + std::to_string(i));
                    if (entries[i].offset != expectedOffset || entries[i].offset > totalSize ||
                        entries[i].size > totalSize - entries[i].offset)
                        return fail(error, "Hybrid package BLAS range is invalid at mesh " + std::to_string(i));
                    if (!checkedAdd(expectedOffset, entries[i].size, expectedOffset))
                        return fail(error, "Hybrid package BLAS ranges overflow");
                }
                if (expectedOffset != totalSize)
                    return fail(error, "Hybrid package has gaps, overlaps, or trailing data");

                BakedScene candidate;
                candidate.instanceDescs_.resize(instanceCount);
                BinaryReader instanceReader(data + kHeaderSize + meshBytes, size_t(instanceBytes));
                for (uint32_t i = 0; i < instanceCount; ++i)
                {
                    HybridInstanceDesc &desc = candidate.instanceDescs_[i];
                    if (!instanceReader.u32(desc.meshIndex) || !instanceReader.u32(desc.mask) ||
                        !instanceReader.u64(desc.userData))
                        return fail(error, "Hybrid package instance table is truncated");
                    for (float &value : desc.transform)
                        if (!instanceReader.f32(value))
                            return fail(error, "Hybrid package instance transform is truncated");
                }

                candidate.blases_.resize(meshCount);
                HybridBakeReport candidateReport;
                candidateReport.meshCount = meshCount;
                candidateReport.instanceCount = instanceCount;
                candidateReport.byteCount = size;
                candidateReport.hash = storedHash;
                for (uint32_t i = 0; i < meshCount; ++i)
                {
                    candidate.blases_[i] = std::make_unique<BLAS>();
                    std::string blasError;
                    if (!candidate.blases_[i]->importBinary(data + entries[i].offset, size_t(entries[i].size), &blasError))
                        return fail(error, "Hybrid package BLAS " + std::to_string(i) +
                                           " import failed: " + blasError);
                    const BLAS &blas = *candidate.blases_[i];
                    if (!checkedAdd(candidateReport.vertexCount, blas.vertexCount(), candidateReport.vertexCount) ||
                        !checkedAdd(candidateReport.triangleCount, blas.triangleCount(), candidateReport.triangleCount) ||
                        !checkedAdd(candidateReport.blasNodeCount, blas.nodes().size(), candidateReport.blasNodeCount))
                        return fail(error, "Hybrid package report counters overflow");
                }
                if (!makeRuntimeInstances(candidate.blases_, candidate.instanceDescs_,
                                          candidate.instances_, error))
                    return false;
                std::string tlasError;
                if (!candidate.tlas_.rebuild(candidate.instances_, &tlasError))
                    return fail(error, "Hybrid package TLAS build failed: " + tlasError);
                candidateReport.tlasNodeCount = candidate.tlas_.nodes().size();
                if (!checkedAdd(candidateReport.blasNodeCount, candidateReport.tlasNodeCount,
                                candidateReport.nodeCount))
                    return fail(error, "Hybrid package node count overflows");

                candidate.report_ = candidateReport;
                candidate.report_.elapsedMilliseconds = elapsedMilliseconds(start);
                candidate.loaded_ = true;
                *this = std::move(candidate);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "Hybrid import ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "Hybrid import exceeds container limits");
            }
        }

        bool BakedScene::loadFromFile(const std::string &path, std::string *error)
        {
            clearError(error);
            const Clock::time_point start = Clock::now();
            try
            {
                std::ifstream stream(path, std::ios::binary | std::ios::ate);
                if (!stream.is_open()) return fail(error, "Cannot open hybrid package: " + path);
                const std::streamoff end = stream.tellg();
                if (end < 0) return fail(error, "Cannot determine hybrid package size: " + path);
                const uint64_t size = uint64_t(end);
                if (size > HybridBakeMaxPackageBytes || size > std::numeric_limits<size_t>::max())
                    return fail(error, "Hybrid package exceeds the package size limit: " + path);
                if (size < kHeaderSize) return fail(error, "Hybrid package header is truncated: " + path);
                stream.seekg(0, std::ios::beg);
                if (!stream) return fail(error, "Cannot seek hybrid package: " + path);

                std::vector<uint8_t> data(static_cast<size_t>(size));
                size_t offset = 0;
                while (offset < data.size())
                {
                    const size_t count = std::min(kIOChunkSize, data.size() - offset);
                    stream.read(reinterpret_cast<char *>(data.data() + offset), std::streamsize(count));
                    if (!stream || stream.gcount() != std::streamsize(count))
                        return fail(error, "Failed reading hybrid package: " + path);
                    offset += count;
                }
                std::string importError;
                if (!importBinary(data, &importError))
                    return fail(error, "Cannot import hybrid package " + path + ": " + importError);
                report_.elapsedMilliseconds = elapsedMilliseconds(start);
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "Hybrid file import ran out of memory");
            }
            catch (const std::exception &exception)
            {
                return fail(error, std::string("Hybrid file import failed: ") + exception.what());
            }
        }

        bool BakedScene::exportBinary(std::vector<uint8_t> &output, HybridBakeReport *report,
                                      std::string *error) const
        {
            clearError(error);
            if (!loaded_) return fail(error, "Baked scene has not been imported");
            return exportPackage(blases_, instanceDescs_, output, report, error, Clock::now());
        }

        bool BakedScene::saveToFile(const std::string &path, HybridBakeReport *report,
                                    std::string *error) const
        {
            clearError(error);
            const Clock::time_point start = Clock::now();
            if (!loaded_) return fail(error, "Baked scene has not been imported");
            std::vector<uint8_t> data;
            HybridBakeReport candidate;
            if (!exportBinary(data, &candidate, error)) return false;
            if (!HybridBaker::writeBinaryAtomically(path, data, error)) return false;
            candidate.elapsedMilliseconds = elapsedMilliseconds(start);
            if (report) *report = candidate;
            return true;
        }

        bool BakedScene::verify(std::string *error, size_t *probeCount) const
        {
            clearError(error);
            try
            {
                if (!loaded_ || !tlas_.valid()) return fail(error, "Baked scene is not valid");
                if (blases_.size() != report_.meshCount || instances_.size() != report_.instanceCount ||
                    instanceDescs_.size() != instances_.size() || tlas_.instances().size() != instances_.size())
                    return fail(error, "Baked scene counts are inconsistent");
                if (tlas_.nodes().size() != report_.tlasNodeCount ||
                    tlas_.nodes().empty() != instances_.empty())
                    return fail(error, "Baked scene TLAS is inconsistent");

                uint64_t vertices = 0, triangles = 0, nodes = 0;
                std::vector<uint8_t> scratch;
                for (size_t i = 0; i < blases_.size(); ++i)
                {
                    if (!blases_[i]) return fail(error, "Baked scene contains a null BLAS");
                    std::string blasError;
                    if (!blases_[i]->exportBinary(scratch, &blasError))
                        return fail(error, "Baked scene BLAS validation failed: " + blasError);
                    if (!checkedAdd(vertices, blases_[i]->vertexCount(), vertices) ||
                        !checkedAdd(triangles, blases_[i]->triangleCount(), triangles) ||
                        !checkedAdd(nodes, blases_[i]->nodes().size(), nodes))
                        return fail(error, "Baked scene report counters overflow");
                }
                uint64_t totalNodes;
                if (!checkedAdd(nodes, tlas_.nodes().size(), totalNodes))
                    return fail(error, "Baked scene node count overflows");
                if (vertices != report_.vertexCount || triangles != report_.triangleCount ||
                    nodes != report_.blasNodeCount || totalNodes != report_.nodeCount)
                    return fail(error, "Baked scene report does not match its geometry");

                std::vector<Instance> expectedInstances;
                if (!makeRuntimeInstances(blases_, instanceDescs_, expectedInstances, error)) return false;
                for (size_t i = 0; i < expectedInstances.size(); ++i)
                {
                    const Instance &expected = expectedInstances[i];
                    const Instance *actual[2] = {&instances_[i], &tlas_.instances()[i]};
                    for (const Instance *instance : actual)
                    {
                        if (instance->blas != expected.blas || instance->mask != expected.mask ||
                            instance->userData != expected.userData ||
                            !matricesEqual(instance->transform, expected.transform) ||
                            !matricesEqual(instance->inverseTransform, expected.inverseTransform))
                            return fail(error, "Baked scene instance " + std::to_string(i) + " is inconsistent");
                    }
                }

                std::vector<Ray> probes;
                const uint32_t masks[3] = {0xFFFFFFFFu, 1u, 0x80000000u};
                const Math::Vec3 origins[3] = {Math::Vec3(0.0f), Math::Vec3(1.0f, 2.0f, 3.0f),
                                               Math::Vec3(-2.0f, 0.5f, 4.0f)};
                const Math::Vec3 directions[3] = {Math::Vec3(0.0f, 0.0f, -1.0f),
                                                  Math::Vec3(1.0f, 1.0f, 1.0f),
                                                  Math::Vec3(-1.0f, -0.5f, 0.25f)};
                for (uint32_t probe = 0; probe < 3; ++probe)
                    for (uint32_t mask : masks) addProbe(probes, origins[probe], directions[probe], mask);

                if (!tlas_.nodes().empty())
                {
                    const BVHNode &root = tlas_.nodes().front();
                    if (!std::isfinite(root.boundsMin.x) || !std::isfinite(root.boundsMin.y) ||
                        !std::isfinite(root.boundsMin.z) || !std::isfinite(root.boundsMax.x) ||
                        !std::isfinite(root.boundsMax.y) || !std::isfinite(root.boundsMax.z) ||
                        root.boundsMin.x > root.boundsMax.x || root.boundsMin.y > root.boundsMax.y ||
                        root.boundsMin.z > root.boundsMax.z)
                        return fail(error, "Baked scene TLAS root bounds are invalid");
                    const Math::Vec3 center = root.boundsMin * 0.5f + root.boundsMax * 0.5f;
                    const double extentX = double(root.boundsMax.x) - root.boundsMin.x;
                    const double extentY = double(root.boundsMax.y) - root.boundsMin.y;
                    const double extentZ = double(root.boundsMax.z) - root.boundsMin.z;
                    const double margin = std::max(1.0, std::max(extentX, std::max(extentY, extentZ)) * 0.25);
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        for (uint32_t side = 0; side < 2; ++side)
                        {
                            const double boundary = side == 0 ? root.boundsMin[axis] : root.boundsMax[axis];
                            const double outside = side == 0 ? boundary - margin : boundary + margin;
                            if (std::fabs(outside) > std::numeric_limits<float>::max()) continue;
                            Math::Vec3 origin = center;
                            origin[axis] = float(outside);
                            Math::Vec3 direction(0.0f);
                            direction[axis] = side == 0 ? 1.0f : -1.0f;
                            for (uint32_t mask : masks) addProbe(probes, origin, direction, mask);
                        }
                    }
                }
                addProbe(probes, Math::Vec3(0.0f), Math::Vec3(0.0f, 0.0f, -1.0f), 0u);

                for (size_t i = 0; i < probes.size(); ++i)
                {
                    Hit actual, expected;
                    const bool actualHit = tlas_.rayCast(probes[i], actual);
                    const bool expectedHit = bruteRayCast(*this, probes[i], expected);
                    if (actualHit != expectedHit || !hitsEqual(actual, expected))
                        return fail(error, "Baked scene fixed probe " + std::to_string(i) + " disagrees with traversal");
                    if (probes[i].mask == 0 && tlas_.rayAny(probes[i]))
                        return fail(error, "Baked scene zero-mask probe unexpectedly hit geometry");
                }
                if (probeCount) *probeCount = probes.size();
                return true;
            }
            catch (const std::bad_alloc &)
            {
                return fail(error, "Baked scene verification ran out of memory");
            }
            catch (const std::length_error &)
            {
                return fail(error, "Baked scene verification exceeds container limits");
            }
        }

        void BakedScene::clear()
        {
            *this = BakedScene();
        }
    } // namespace RT
} // namespace Genesis
