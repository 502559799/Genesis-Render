/*
 * Genesis Render - 3D Gaussian Splatting loader, EWA projector, and renderer.
 */
#include "renderer/gaussian_splat.hpp"

#include "foundation_layer/genesis_log.hpp"
#include "renderer/command_buffer.hpp"
#include "renderer/render_system.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sstream>
#if !defined(__EMSCRIPTEN__)
#include <thread>
#endif
#include <unordered_map>
#include <zlib.h>

namespace Genesis
{
    namespace Gaussian
    {
        namespace
        {
            constexpr float kSHC0 = 0.28209479177387814f;
            constexpr float kSHC1 = 0.4886025119029199f;
            constexpr float kSHC2[5] = {
                1.0925484305920792f,
                -1.0925484305920792f,
                0.31539156525252005f,
                -1.0925484305920792f,
                0.5462742152960396f,
            };
            constexpr float kSHC3[7] = {
                -0.5900435899266435f,
                2.890611442640554f,
                -0.4570457994644658f,
                0.3731763325901154f,
                -0.4570457994644658f,
                1.445305721320277f,
                -0.5900435899266435f,
            };

            enum class PlyType
            {
                Int8,
                UInt8,
                Int16,
                UInt16,
                Int32,
                UInt32,
                Float32,
                Float64,
                Unknown
            };

            size_t typeSize(PlyType type)
            {
                switch (type)
                {
                case PlyType::Int8:
                case PlyType::UInt8: return 1;
                case PlyType::Int16:
                case PlyType::UInt16: return 2;
                case PlyType::Int32:
                case PlyType::UInt32:
                case PlyType::Float32: return 4;
                case PlyType::Float64: return 8;
                default: return 0;
                }
            }

            PlyType typeFrom(const std::string &name)
            {
                if (name == "char" || name == "int8") return PlyType::Int8;
                if (name == "uchar" || name == "uint8") return PlyType::UInt8;
                if (name == "short" || name == "int16") return PlyType::Int16;
                if (name == "ushort" || name == "uint16") return PlyType::UInt16;
                if (name == "int" || name == "int32") return PlyType::Int32;
                if (name == "uint" || name == "uint32") return PlyType::UInt32;
                if (name == "float" || name == "float32") return PlyType::Float32;
                if (name == "double" || name == "float64") return PlyType::Float64;
                return PlyType::Unknown;
            }

            inline void copyScalarBytes(uint8_t *dst, const uint8_t *src, size_t n, bool swap_bytes)
            {
                if (!swap_bytes || n <= 1)
                {
                    std::memcpy(dst, src, n);
                }
                else
                {
                    for (size_t i = 0; i < n; ++i) dst[i] = src[n - 1u - i];
                }
            }

            inline float readScalarFloat(const uint8_t *data, PlyType type, bool big_endian = false)
            {
                uint8_t buf[8];
                switch (type)
                {
                case PlyType::Float32: { copyScalarBytes(buf, data, 4, big_endian); float v; std::memcpy(&v, buf, 4); return v; }
                case PlyType::Float64: { copyScalarBytes(buf, data, 8, big_endian); double v; std::memcpy(&v, buf, 8); return (float)v; }
                case PlyType::UInt8: { uint8_t v = data[0]; return (float)v; }
                case PlyType::Int8: { int8_t v; std::memcpy(&v, data, 1); return (float)v; }
                case PlyType::Int16: { copyScalarBytes(buf, data, 2, big_endian); int16_t v; std::memcpy(&v, buf, 2); return (float)v; }
                case PlyType::UInt16: { copyScalarBytes(buf, data, 2, big_endian); uint16_t v; std::memcpy(&v, buf, 2); return (float)v; }
                case PlyType::Int32: { copyScalarBytes(buf, data, 4, big_endian); int32_t v; std::memcpy(&v, buf, 4); return (float)v; }
                case PlyType::UInt32: { copyScalarBytes(buf, data, 4, big_endian); uint32_t v; std::memcpy(&v, buf, 4); return (float)v; }
                default: return 0.0f;
                }
            }

            inline uint32_t readU32(const uint8_t *data, bool big_endian = false)
            {
                uint8_t buf[4];
                copyScalarBytes(buf, data, 4, big_endian);
                uint32_t v;
                std::memcpy(&v, buf, 4);
                return v;
            }

            inline float readF32(const uint8_t *data, bool big_endian = false)
            {
                uint8_t buf[4];
                copyScalarBytes(buf, data, 4, big_endian);
                float v;
                std::memcpy(&v, buf, 4);
                return v;
            }

            inline float halfToFloat(uint16_t h)
            {
                const uint32_t sign = (uint32_t)(h & 0x8000u) << 16u;
                const uint32_t exp = (h >> 10u) & 0x1Fu;
                const uint32_t mant = h & 0x03FFu;
                uint32_t bits = 0;
                if (exp == 0u)
                {
                    if (mant == 0u)
                    {
                        bits = sign;
                    }
                    else
                    {
                        float f = std::ldexp((float)mant, -24);
                        return sign ? -f : f;
                    }
                }
                else if (exp == 31u)
                {
                    bits = sign | 0x7F800000u | (mant << 13u);
                }
                else
                {
                    bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
                }
                float out = 0.0f;
                std::memcpy(&out, &bits, 4);
                return out;
            }

            bool decompressGzip(const uint8_t *src, size_t src_size, std::vector<uint8_t> &out, std::string *error)
            {
                static constexpr size_t kMaxDecompressedBytes = 1024ull * 1024ull * 1024ull; // 1 GiB bomb guard
                z_stream zs{};
                zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(src));
                zs.avail_in = (uInt)std::min<size_t>(src_size, 0xFFFFFFFFu);
                if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK)
                {
                    if (error) *error = "zlib inflateInit2 failed for gzip SPZ stream";
                    return false;
                }
                out.clear();
                out.reserve(std::min<size_t>(src_size * 4u, 64u * 1024u * 1024u));
                uint8_t chunk[32768];
                size_t fed = zs.avail_in;
                bool ok = false;
                while (true)
                {
                    if (zs.avail_in == 0 && fed < src_size)
                    {
                        const size_t rem = src_size - fed;
                        zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(src + fed));
                        zs.avail_in = (uInt)std::min<size_t>(rem, 0xFFFFFFFFu);
                        fed += zs.avail_in;
                    }
                    zs.next_out = chunk;
                    zs.avail_out = sizeof(chunk);
                    const int rc = inflate(&zs, Z_NO_FLUSH);
                    const size_t produced = sizeof(chunk) - zs.avail_out;
                    if (out.size() + produced > kMaxDecompressedBytes)
                    {
                        if (error) *error = "SPZ gzip payload exceeds 1 GiB safety limit";
                        break;
                    }
                    out.insert(out.end(), chunk, chunk + produced);
                    if (rc == Z_STREAM_END) { ok = true; break; }
                    if (rc != Z_OK)
                    {
                        if (error) *error = "corrupt gzip stream in SPZ file";
                        break;
                    }
                }
                inflateEnd(&zs);
                return ok;
            }

            std::string lowercaseExtension(const std::string &path)
            {
                const size_t slash = path.find_last_of("/\\");
                const size_t dot = path.find_last_of('.');
                if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
                std::string ext = path.substr(dot + 1u);
                for (char &c : ext) c = (char)std::tolower((unsigned char)c);
                return ext;
            }

            struct Property
            {
                std::string name;
                PlyType type = PlyType::Unknown;
                size_t byte_offset = 0;
            };

            struct PlyElement
            {
                std::string name;
                uint64_t count = 0;
                std::vector<Property> properties;
                size_t stride = 0;
                bool has_list = false;
            };

            inline float sigmoid(float x) { return 1.0f / (1.0f + std::exp(-x)); }

            inline float channel(float v) { return v > 1.0f ? v / 255.0f : v; }

            inline float srgbToLinear(float c)
            {
                c = Math::saturate(c);
                return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
            }

            inline Math::Vec3 evalSH(const Splat &s,
                                     const float *rest_rgb,
                                     uint32_t degree,
                                     const Math::Vec3 &dir)
            {
                Math::Vec3 c(s.color.r, s.color.g, s.color.b);
                if (degree == 0 || !rest_rgb) return c;
                const float x = dir.x, y = dir.y, z = dir.z;
                auto sh = [&](uint32_t idx) -> Math::Vec3
                {
                    return Math::Vec3(rest_rgb[idx * 3 + 0], rest_rgb[idx * 3 + 1], rest_rgb[idx * 3 + 2]);
                };
                c += (-kSHC1 * y) * sh(0) + (kSHC1 * z) * sh(1) + (-kSHC1 * x) * sh(2);
                if (degree >= 2)
                {
                    const float xx = x * x, yy = y * y, zz = z * z;
                    const float xy = x * y, yz = y * z, xz = x * z;
                    c += (kSHC2[0] * xy) * sh(3)
                       + (kSHC2[1] * yz) * sh(4)
                       + (kSHC2[2] * (2.0f * zz - xx - yy)) * sh(5)
                       + (kSHC2[3] * xz) * sh(6)
                       + (kSHC2[4] * (xx - yy)) * sh(7);
                    if (degree >= 3)
                    {
                        c += (kSHC3[0] * y * (3.0f * xx - yy)) * sh(8)
                           + (kSHC3[1] * xy * z) * sh(9)
                           + (kSHC3[2] * y * (4.0f * zz - xx - yy)) * sh(10)
                           + (kSHC3[3] * z * (2.0f * zz - 3.0f * xx - 3.0f * yy)) * sh(11)
                           + (kSHC3[4] * x * (4.0f * zz - xx - yy)) * sh(12)
                           + (kSHC3[5] * z * (xx - yy)) * sh(13)
                           + (kSHC3[6] * x * (xx - 3.0f * yy)) * sh(14);
                    }
                }
                return Math::Vec3(std::max(0.0f, c.x), std::max(0.0f, c.y), std::max(0.0f, c.z));
            }

            void radixSortSplats(std::vector<ProjectedSplat> &items, std::vector<ProjectedSplat> &scratch)
            {
                const size_t n = items.size();
                if (n <= 1) return;
                if (n < 512)
                {
                    std::stable_sort(items.begin(), items.end(),
                              [](const ProjectedSplat &a, const ProjectedSplat &b) { return a.sort_key < b.sort_key; });
                    return;
                }
                // The GPU key has 24 bits. Two stable passes need only 4096
                // counters each, keeping the histogram small for CPU fallback.
                scratch.resize(n);
                constexpr size_t radix = 1u << 12u;
                std::array<size_t, radix> counts;
                for (unsigned shift : {0u, 12u})
                {
                    counts.fill(0);
                    auto digit = [shift](const ProjectedSplat &item) { return (item.sort_key >> shift) & (radix - 1); };
                    for (const auto &item : items) ++counts[digit(item)];
                    size_t sum = 0;
                    for (size_t &offset : counts)
                    {
                        const size_t count = offset;
                        offset = sum;
                        sum += count;
                    }
                    for (const auto &item : items) scratch[counts[digit(item)]++] = item;
                    items.swap(scratch);
                }
            }

            inline uint32_t depthToFarToNearKey(float depth)
            {
                uint32_t bits = 0;
                std::memcpy(&bits, &depth, sizeof(bits));
                return (~bits >> 7u) & 0xFFFFFFu; // match the stable GPU radix key
            }
        } // namespace

        void GaussianSplatCloud::computeCov3D(const Math::Vec3 &scale, const Math::Quat &rotation, float out_cov[6])
        {
            const Math::Quat q = rotation.normalized();
            const float x = q.x, y = q.y, z = q.z, w = q.w;
            const float r00 = 1.0f - 2.0f * (y * y + z * z);
            const float r01 = 2.0f * (x * y - w * z);
            const float r02 = 2.0f * (x * z + w * y);
            const float r10 = 2.0f * (x * y + w * z);
            const float r11 = 1.0f - 2.0f * (x * x + z * z);
            const float r12 = 2.0f * (y * z - w * x);
            const float r20 = 2.0f * (x * z - w * y);
            const float r21 = 2.0f * (y * z + w * x);
            const float r22 = 1.0f - 2.0f * (x * x + y * y);

            const float m00 = r00 * scale.x, m01 = r01 * scale.y, m02 = r02 * scale.z;
            const float m10 = r10 * scale.x, m11 = r11 * scale.y, m12 = r12 * scale.z;
            const float m20 = r20 * scale.x, m21 = r21 * scale.y, m22 = r22 * scale.z;

            out_cov[0] = m00 * m00 + m01 * m01 + m02 * m02;
            out_cov[1] = m00 * m10 + m01 * m11 + m02 * m12;
            out_cov[2] = m00 * m20 + m01 * m21 + m02 * m22;
            out_cov[3] = m10 * m10 + m11 * m11 + m12 * m12;
            out_cov[4] = m10 * m20 + m11 * m21 + m12 * m22;
            out_cov[5] = m20 * m20 + m21 * m21 + m22 * m22;
        }

        namespace
        {
            std::atomic<uint64_t> g_cloud_generation{1};
        }

        void GaussianSplatCloud::clear()
        {
            loaded_ = false;
            generation_ = g_cloud_generation.fetch_add(1, std::memory_order_relaxed);
            source_path_.clear();
            splats_.clear();
            sh_degree_ = 0;
            sh_rest_coeffs_ = 0;
            sh_rest_.clear();
            bounds_ = Math::AABB{};
            stats_ = LoadStats{};
        }

        bool GaussianSplatCloud::setSplats(std::vector<Splat> splats, uint32_t sh_degree,
                                           std::vector<float> sh_rest, const std::string &label)
        {
            clear();
            if (splats.empty()) return false;
            uint32_t rest_coeffs = 0;
            if (sh_degree > 3) return false;
            if (sh_degree == 3) { rest_coeffs = 15; }
            else if (sh_degree == 2) { rest_coeffs = 8; }
            else if (sh_degree == 1) { rest_coeffs = 3; }
            else { sh_degree = 0; rest_coeffs = 0; }

            if (rest_coeffs > 0)
            {
                const size_t expected = splats.size() * (size_t)rest_coeffs * 3u;
                if (sh_rest.size() != expected) return false;
            }
            else
            {
                sh_rest.clear();
            }

            bounds_.minPoint = splats[0].position;
            bounds_.maxPoint = splats[0].position;
            bounds_.valid = true;
            for (Splat &s : splats)
            {
                s.rotation = s.rotation.normalized();
                computeCov3D(s.scale, s.rotation, s.cov3d);
                bounds_.expand(s.position);
            }

            splats_ = std::move(splats);
            sh_degree_ = sh_degree;
            sh_rest_coeffs_ = rest_coeffs;
            sh_rest_ = std::move(sh_rest);
            source_path_ = label;
            stats_.vertices = splats_.size();
            stats_.skipped = 0;
            stats_.sh_degree = sh_degree_;
            stats_.has_sh = (sh_degree_ > 0);
            stats_.binary = false;
            stats_.format = "memory";
            loaded_ = true;
            generation_ = g_cloud_generation.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        bool GaussianSplatCloud::load(const std::string &path, std::string *error)
        {
            const std::string ext = lowercaseExtension(path);
            if (ext == "ply") return loadPly(path, error);
            if (ext == "spz") return loadSpz(path, error);
            if (ext == "splat") return loadSplat(path, error);

            // Unknown/missing extension: inspect magic bytes
            clear();
            std::vector<uint8_t> head;
            if (!ResourceIO::readFile(path, head) || head.empty())
            {
                if (error) *error = "cannot read splat file: " + path;
                return false;
            }
            if (head.size() >= 3 && head[0] == 'p' && head[1] == 'l' && head[2] == 'y')
                return loadPly(path, error);
            if ((head.size() >= 2 && head[0] == 0x1Fu && head[1] == 0x8Bu) ||
                (head.size() >= 4 && head[0] == 'N' && head[1] == 'G' && head[2] == 'S' && head[3] == 'P'))
                return loadSpz(path, error);
            if (head.size() >= 32u && (head.size() % 32u) == 0u)
                return loadSplat(path, error);
            return loadPly(path, error);
        }

        bool GaussianSplatCloud::loadSplat(const std::string &path, std::string *error)
        {
            clear();
            std::vector<uint8_t> file;
            if (!ResourceIO::readFile(path, file) || file.size() < 32u)
            {
                if (error) *error = "cannot read .splat file: " + path;
                return false;
            }
            if ((file.size() % 32u) != 0u)
            {
                if (error) *error = ".splat file size is not a multiple of 32 bytes: " + path;
                return false;
            }

            const size_t count = file.size() / 32u;
            stats_.binary = true;
            stats_.vertices = count;
            stats_.has_sh = false;
            stats_.sh_degree = 0;
            stats_.format = "splat";
            splats_.reserve(count);

            const uint8_t *cur = file.data();
            for (size_t i = 0; i < count; ++i, cur += 32u)
            {
                Splat s;
                s.position = Math::Vec3(readF32(cur + 0u), readF32(cur + 4u), readF32(cur + 8u));
                if (!std::isfinite(s.position.x) || !std::isfinite(s.position.y) || !std::isfinite(s.position.z))
                {
                    ++stats_.skipped;
                    continue;
                }
                const float sx = readF32(cur + 12u);
                const float sy = readF32(cur + 16u);
                const float sz = readF32(cur + 20u);
                if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz))
                {
                    ++stats_.skipped;
                    continue;
                }
                s.scale = Math::Vec3(std::max(1e-6f, std::fabs(sx)),
                                     std::max(1e-6f, std::fabs(sy)),
                                     std::max(1e-6f, std::fabs(sz)));

                const uint8_t *rgba = cur + 24u;
                s.color = Math::Color((float)rgba[0] / 255.0f, (float)rgba[1] / 255.0f,
                                      (float)rgba[2] / 255.0f, 1.0f);
                s.opacity = (float)rgba[3] / 255.0f;
                if (s.opacity < 0.002f)
                {
                    ++stats_.skipped;
                    continue;
                }

                // antimatter15 .splat stores quaternion as (rot_0, rot_1, rot_2, rot_3) = (w, x, y, z)
                const uint8_t *rq = cur + 28u;
                Math::Quat q(((float)rq[1] - 128.0f) / 128.0f,
                             ((float)rq[2] - 128.0f) / 128.0f,
                             ((float)rq[3] - 128.0f) / 128.0f,
                             ((float)rq[0] - 128.0f) / 128.0f);
                s.rotation = q.normalized();
                computeCov3D(s.scale, s.rotation, s.cov3d);
                splats_.push_back(s);
            }

            if (splats_.empty())
            {
                if (error) *error = ".splat file contains no usable splats";
                return false;
            }
            bounds_.minPoint = splats_[0].position;
            bounds_.maxPoint = splats_[0].position;
            bounds_.valid = true;
            for (const Splat &s : splats_) bounds_.expand(s.position);

            loaded_ = true;
            generation_ = g_cloud_generation.fetch_add(1, std::memory_order_relaxed);
            source_path_ = path;
            GEN_LOG_INFO("[Splat] loaded %zu splats from %s (.splat)", splats_.size(), path.c_str());
            return true;
        }

        bool GaussianSplatCloud::loadSpz(const std::string &path, std::string *error)
        {
            clear();
            std::vector<uint8_t> raw;
            if (!ResourceIO::readFile(path, raw) || raw.size() < 16u)
            {
                if (error) *error = "cannot read .spz file: " + path;
                return false;
            }

            std::vector<uint8_t> data;
            const uint8_t *buf = nullptr;
            size_t buf_size = 0;
            if (raw[0] == 0x1Fu && raw[1] == 0x8Bu)
            {
                if (!decompressGzip(raw.data(), raw.size(), data, error))
                    return false;
                buf = data.data();
                buf_size = data.size();
            }
            else
            {
                buf = raw.data();
                buf_size = raw.size();
            }

            if (buf_size < 16u)
            {
                if (error) *error = "SPZ stream shorter than 16-byte header";
                return false;
            }

            const uint32_t magic = readU32(buf + 0u, false);
            if (magic != 0x5053474Eu) // "NGSP" little-endian
            {
                if (error) *error = "invalid SPZ magic (expected NGSP)";
                return false;
            }
            const uint32_t version = readU32(buf + 4u, false);
            const uint32_t num_points = readU32(buf + 8u, false);
            const uint8_t sh_deg = buf[12];
            const uint8_t frac_bits = buf[13];
            const uint8_t flags = buf[14];

            if (version >= 4u)
            {
                if (error) *error = "SPZ v4 (zstd multi-stream) is not yet supported; export SPZ v2 or v3";
                return false;
            }
            if (version < 1u || version > 3u)
            {
                if (error) *error = "unsupported SPZ version: " + std::to_string(version);
                return false;
            }
            if (num_points == 0u)
            {
                if (error) *error = "SPZ contains 0 points";
                return false;
            }
            if (sh_deg > 3u)
            {
                if (error) *error = "unsupported SPZ SH degree: " + std::to_string(sh_deg);
                return false;
            }
            if (frac_bits > 24u)
            {
                if (error) *error = "invalid SPZ fractionalBits: " + std::to_string(frac_bits);
                return false;
            }

            static constexpr uint32_t kShDimTable[4] = {0u, 3u, 8u, 15u};
            const uint32_t sh_dim = kShDimTable[sh_deg];
            const bool uses_f16 = (version == 1u);
            const bool uses_smallest_three = (version >= 3u);
            const uint64_t n64 = (uint64_t)num_points;
            const uint64_t pos_bytes64 = n64 * 3ull * (uses_f16 ? 2ull : 3ull);
            const uint64_t alpha_bytes64 = n64;
            const uint64_t color_bytes64 = n64 * 3ull;
            const uint64_t scale_bytes64 = n64 * 3ull;
            const uint64_t rot_bytes64 = n64 * (uses_smallest_three ? 4ull : 3ull);
            const uint64_t sh_bytes64 = n64 * (uint64_t)sh_dim * 3ull;
            const uint64_t needed64 = 16ull + pos_bytes64 + alpha_bytes64 + color_bytes64 +
                                      scale_bytes64 + rot_bytes64 + sh_bytes64;
            if (needed64 > (uint64_t)buf_size)
            {
                if (error) *error = "truncated SPZ payload";
                return false;
            }
            const size_t n = (size_t)num_points;
            const size_t pos_bytes = (size_t)pos_bytes64;
            const size_t alpha_bytes = (size_t)alpha_bytes64;
            const size_t color_bytes = (size_t)color_bytes64;
            const size_t scale_bytes = (size_t)scale_bytes64;
            const size_t rot_bytes = (size_t)rot_bytes64;
            const uint8_t *p_pos = buf + 16u;
            const uint8_t *p_alpha = p_pos + pos_bytes;
            const uint8_t *p_color = p_alpha + alpha_bytes;
            const uint8_t *p_scale = p_color + color_bytes;
            const uint8_t *p_rot = p_scale + scale_bytes;
            const uint8_t *p_sh = p_rot + rot_bytes;

            const float pos_scale = 1.0f / (float)(1u << frac_bits);
            constexpr float kColorScale = 0.15f;
            constexpr float kSqrt1_2 = 0.7071067811865475244f;

            sh_degree_ = sh_deg;
            sh_rest_coeffs_ = sh_dim;
            stats_.binary = true;
            stats_.vertices = n;
            stats_.has_sh = true;
            stats_.sh_degree = sh_degree_;
            stats_.antialiased = (flags & 0x01u) != 0u;
            stats_.format = "spz_v" + std::to_string(version);
            splats_.reserve(n);
            if (sh_dim > 0u) sh_rest_.reserve(n * (size_t)sh_dim * 3u);

            for (size_t i = 0; i < n; ++i)
            {
                const float op = (float)p_alpha[i] / 255.0f;
                if (op < 0.002f)
                {
                    ++stats_.skipped;
                    continue;
                }

                Math::Vec3 pos;
                if (uses_f16)
                {
                    const uint8_t *pp = p_pos + i * 6u;
                    uint16_t hx = (uint16_t)pp[0] | ((uint16_t)pp[1] << 8u);
                    uint16_t hy = (uint16_t)pp[2] | ((uint16_t)pp[3] << 8u);
                    uint16_t hz = (uint16_t)pp[4] | ((uint16_t)pp[5] << 8u);
                    pos = Math::Vec3(halfToFloat(hx), halfToFloat(hy), halfToFloat(hz));
                }
                else
                {
                    const uint8_t *pp = p_pos + i * 9u;
                    auto dec24 = [&](const uint8_t *b) -> float {
                        int32_t v = (int32_t)b[0] | ((int32_t)b[1] << 8) | ((int32_t)b[2] << 16);
                        if (v & 0x800000) v |= (int32_t)0xFF000000;
                        return (float)v * pos_scale;
                    };
                    pos = Math::Vec3(dec24(pp + 0u), dec24(pp + 3u), dec24(pp + 6u));
                }
                if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z))
                {
                    ++stats_.skipped;
                    continue;
                }

                Splat s;
                s.position = pos;
                s.opacity = op;

                const uint8_t *pc = p_color + i * 3u;
                const float dc_r = ((float)pc[0] / 255.0f - 0.5f) / kColorScale;
                const float dc_g = ((float)pc[1] / 255.0f - 0.5f) / kColorScale;
                const float dc_b = ((float)pc[2] / 255.0f - 0.5f) / kColorScale;
                const float r = 0.5f + kSHC0 * dc_r;
                const float g = 0.5f + kSHC0 * dc_g;
                const float b = 0.5f + kSHC0 * dc_b;
                s.color = (sh_degree_ > 0u)
                    ? Math::Color(r, g, b, 1.0f)
                    : Math::Color(std::max(0.0f, r), std::max(0.0f, g), std::max(0.0f, b), 1.0f);

                const uint8_t *ps = p_scale + i * 3u;
                s.scale = Math::Vec3(std::exp((float)ps[0] / 16.0f - 10.0f),
                                     std::exp((float)ps[1] / 16.0f - 10.0f),
                                     std::exp((float)ps[2] / 16.0f - 10.0f));

                if (uses_smallest_three)
                {
                    uint32_t comp = readU32(p_rot + i * 4u, false);
                    const uint32_t i_largest = comp >> 30u;
                    float qv[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    float sum_sq = 0.0f;
                    for (int k = 3; k >= 0; --k)
                    {
                        if ((uint32_t)k == i_largest) continue;
                        const uint32_t mag = comp & 511u;
                        const uint32_t neg = (comp >> 9u) & 1u;
                        comp >>= 10u;
                        float val = kSqrt1_2 * ((float)mag / 511.0f);
                        if (neg) val = -val;
                        qv[k] = val;
                        sum_sq += val * val;
                    }
                    qv[i_largest] = std::sqrt(std::max(0.0f, 1.0f - sum_sq));
                    // SPZ stores quaternion components in (x, y, z, w) order.
                    s.rotation = Math::Quat(qv[0], qv[1], qv[2], qv[3]).normalized();
                }
                else
                {
                    const uint8_t *pr = p_rot + i * 3u;
                    const float qx = (float)pr[0] / 127.5f - 1.0f;
                    const float qy = (float)pr[1] / 127.5f - 1.0f;
                    const float qz = (float)pr[2] / 127.5f - 1.0f;
                    const float qw = std::sqrt(std::max(0.0f, 1.0f - (qx * qx + qy * qy + qz * qz)));
                    s.rotation = Math::Quat(qx, qy, qz, qw).normalized();
                }

                computeCov3D(s.scale, s.rotation, s.cov3d);
                splats_.push_back(s);

                if (sh_dim > 0u)
                {
                    const uint8_t *psh = p_sh + i * (size_t)sh_dim * 3u;
                    for (size_t k = 0; k < (size_t)sh_dim * 3u; ++k)
                        sh_rest_.push_back(((float)psh[k] - 128.0f) / 128.0f);
                }
            }

            if (splats_.empty())
            {
                if (error) *error = "SPZ contains no usable splats";
                return false;
            }
            bounds_.minPoint = splats_[0].position;
            bounds_.maxPoint = splats_[0].position;
            bounds_.valid = true;
            for (const Splat &s : splats_) bounds_.expand(s.position);

            loaded_ = true;
            generation_ = g_cloud_generation.fetch_add(1, std::memory_order_relaxed);
            source_path_ = path;
            GEN_LOG_INFO("[Splat] loaded %zu splats from %s (%s, SH deg %u)",
                         splats_.size(), path.c_str(), stats_.format.c_str(), sh_degree_);
            return true;
        }

        bool GaussianSplatCloud::loadPly(const std::string &path, std::string *error)
        {
            clear();
            std::vector<uint8_t> file;
            if (!ResourceIO::readFile(path, file) || file.size() < 16)
            {
                if (error) *error = "cannot read splat file: " + path;
                return false;
            }
            const std::string text(reinterpret_cast<const char *>(file.data()),
                                   std::min<size_t>(file.size(), 1u << 20));
            if (text.compare(0, 3, "ply") != 0)
            {
                if (error) *error = "not a PLY file: " + path;
                return false;
            }
            const size_t header_end_marker = text.find("end_header");
            if (header_end_marker == std::string::npos)
            {
                if (error) *error = "PLY header has no end_header";
                return false;
            }
            const size_t header_end = text.find('\n', header_end_marker);
            if (header_end == std::string::npos)
            {
                if (error) *error = "truncated PLY header";
                return false;
            }

            bool ascii = false;
            bool big_endian = false;
            std::vector<PlyElement> elements;
            {
                std::istringstream header(text.substr(0, header_end));
                std::string line;
                while (std::getline(header, line))
                {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    std::istringstream ls(line);
                    std::string tag;
                    ls >> tag;
                    if (tag == "format")
                    {
                        std::string fmt;
                        ls >> fmt;
                        ascii = (fmt == "ascii");
                        big_endian = (fmt.find("big") != std::string::npos);
                        stats_.format = fmt;
                    }
                    else if (tag == "element")
                    {
                        PlyElement el;
                        if (!(ls >> el.name >> el.count))
                        {
                            if (error) *error = "invalid PLY element count";
                            return false;
                        }
                        elements.push_back(std::move(el));
                    }
                    else if (tag == "property" && !elements.empty())
                    {
                        std::string type_name, prop_name;
                        ls >> type_name;
                        if (type_name == "list")
                        {
                            elements.back().has_list = true;
                            continue;
                        }
                        ls >> prop_name;
                        PlyType pt = typeFrom(type_name);
                        if (pt == PlyType::Unknown || prop_name.empty())
                        {
                            if (error) *error = "invalid PLY property";
                            return false;
                        }
                        Property pr{prop_name, pt, elements.back().stride};
                        elements.back().stride += typeSize(pt);
                        elements.back().properties.push_back(std::move(pr));
                    }
                }
            }

            auto findElement = [&](const char *name) -> int {
                for (size_t i = 0; i < elements.size(); ++i)
                    if (elements[i].name == name) return (int)i;
                return -1;
            };
            const int chunk_el_idx = findElement("chunk");
            const int vertex_el_idx = findElement("vertex");
            const int sh_el_idx = findElement("sh");

            if (vertex_el_idx < 0 || elements[(size_t)vertex_el_idx].count == 0 ||
                elements[(size_t)vertex_el_idx].properties.empty())
            {
                if (error) *error = "PLY has no vertex element";
                return false;
            }

            const PlyElement &vert_el = elements[(size_t)vertex_el_idx];
            std::unordered_map<std::string, int> prop_idx;
            for (size_t i = 0; i < vert_el.properties.size(); ++i)
                prop_idx[vert_el.properties[i].name] = (int)i;
            auto findProp = [&](const char *name) -> int {
                auto it = prop_idx.find(name);
                return it == prop_idx.end() ? -1 : it->second;
            };

            const uint8_t *payload = file.data() + header_end + 1;
            const uint8_t *end = file.data() + file.size();

            // Bound all element counts before reserving arrays or advancing
            // a cursor. The header alone cannot determine allocation sizes.
            if ((stats_.format != "ascii" && stats_.format != "binary_little_endian" &&
                 stats_.format != "binary_big_endian") || vert_el.has_list ||
                vert_el.count > size_t(end - payload) || vert_el.count > UINT32_MAX)
            {
                if (error) *error = "invalid PLY vertex layout or count";
                return false;
            }
            // ---- PlayCanvas SuperSplat compressed PLY path ----
            const int ip_pos = findProp("packed_position");
            const int ip_rot = findProp("packed_rotation");
            const int ip_scl = findProp("packed_scale");
            const int ip_col = findProp("packed_color");
            if (!ascii && chunk_el_idx >= 0 && ip_pos >= 0 && ip_rot >= 0 && ip_scl >= 0 && ip_col >= 0)
            {
                const PlyElement &chunk_el = elements[(size_t)chunk_el_idx];
                if (chunk_el.count < (vert_el.count + 255u) / 256u ||
                    vert_el.properties[ip_pos].type != PlyType::UInt32 ||
                    vert_el.properties[ip_rot].type != PlyType::UInt32 ||
                    vert_el.properties[ip_scl].type != PlyType::UInt32 ||
                    vert_el.properties[ip_col].type != PlyType::UInt32)
                {
                    if (error) *error = "invalid compressed PLY chunk/vertex layout";
                    return false;
                }
                // Locate byte offsets of chunk, vertex, and optional sh elements in header order.
                const uint8_t *el_ptr[3] = {nullptr, nullptr, nullptr};
                const uint8_t *scan = payload;
                for (size_t ei = 0; ei < elements.size(); ++ei)
                {
                    if ((int)ei == chunk_el_idx) el_ptr[0] = scan;
                    if ((int)ei == vertex_el_idx) el_ptr[1] = scan;
                    if ((int)ei == sh_el_idx) el_ptr[2] = scan;
                    const auto &el = elements[ei];
                    if (el.has_list || !el.stride || el.count > size_t(end - scan) / el.stride)
                    {
                        if (error) *error = "truncated compressed PLY payload";
                        return false;
                    }
                    scan += size_t(el.count) * el.stride;
                }

                std::unordered_map<std::string, int> cprop;
                for (size_t i = 0; i < chunk_el.properties.size(); ++i)
                    cprop[chunk_el.properties[i].name] = (int)i;
                auto findC = [&](const char *name) -> int {
                    auto it = cprop.find(name);
                    return it == cprop.end() ? -1 : it->second;
                };
                const int c_min_x = findC("min_x"), c_min_y = findC("min_y"), c_min_z = findC("min_z");
                const int c_max_x = findC("max_x"), c_max_y = findC("max_y"), c_max_z = findC("max_z");
                const int c_min_sx = findC("min_scale_x"), c_min_sy = findC("min_scale_y"), c_min_sz = findC("min_scale_z");
                const int c_max_sx = findC("max_scale_x"), c_max_sy = findC("max_scale_y"), c_max_sz = findC("max_scale_z");
                const int c_min_r = findC("min_r"), c_min_g = findC("min_g"), c_min_b = findC("min_b");
                const int c_max_r = findC("max_r"), c_max_g = findC("max_g"), c_max_b = findC("max_b");
                if (std::min({c_min_x, c_min_y, c_min_z, c_max_x, c_max_y, c_max_z,
                              c_min_sx, c_min_sy, c_min_sz, c_max_sx, c_max_sy, c_max_sz}) < 0)
                {
                    if (error) *error = "compressed PLY chunk missing required min/max properties";
                    return false;
                }
                const bool has_color_bounds = (c_min_r >= 0 && c_min_g >= 0 && c_min_b >= 0 &&
                                               c_max_r >= 0 && c_max_g >= 0 && c_max_b >= 0);

                // Optional SH element (9, 24, or 45 uchar properties)
                uint32_t sh_src_coeffs = 0;
                if (sh_el_idx >= 0)
                {
                    const auto &sh = elements[(size_t)sh_el_idx];
                    const size_t nprops = sh.properties.size();
                    if (sh.count != vert_el.count || sh.stride != nprops ||
                        (nprops != 9 && nprops != 24 && nprops != 45))
                    {
                        if (error) *error = "invalid compressed PLY SH layout";
                        return false;
                    }
                    const uint32_t c_per_ch = (uint32_t)(nprops / 3u);
                    if (c_per_ch >= 15u) { sh_degree_ = 3; sh_rest_coeffs_ = 15; sh_src_coeffs = c_per_ch; }
                    else if (c_per_ch >= 8u) { sh_degree_ = 2; sh_rest_coeffs_ = 8; sh_src_coeffs = c_per_ch; }
                    else if (c_per_ch >= 3u) { sh_degree_ = 1; sh_rest_coeffs_ = 3; sh_src_coeffs = c_per_ch; }
                }

                const size_t n_verts = (size_t)vert_el.count;
                const size_t n_chunks = (size_t)chunk_el.count;
                stats_.binary = true;
                stats_.vertices = n_verts;
                stats_.has_sh = true;
                stats_.sh_degree = sh_degree_;
                stats_.format = "compressed_ply";
                splats_.reserve(n_verts);
                if (sh_rest_coeffs_ > 0u) sh_rest_.reserve(n_verts * (size_t)sh_rest_coeffs_ * 3u);

                auto readC = [&](const uint8_t *cp, int idx) -> float {
                    const Property &pr = chunk_el.properties[(size_t)idx];
                    return readScalarFloat(cp + pr.byte_offset, pr.type, big_endian);
                };
                auto readV32 = [&](const uint8_t *vp, int idx) -> uint32_t {
                    return readU32(vp + vert_el.properties[(size_t)idx].byte_offset, big_endian);
                };
                auto lerpF = [](float a, float b, float t) { return a + (b - a) * t; };
                constexpr float kSqrt2 = 1.4142135623730950488f;

                const uint8_t *sh_base = el_ptr[2];
                const size_t sh_stride_bytes = (sh_el_idx >= 0) ? elements[(size_t)sh_el_idx].stride : 0u;

                for (size_t i = 0; i < n_verts; ++i)
                {
                    const size_t ci = std::min(i / 256u, n_chunks - 1u);
                    const uint8_t *cp = el_ptr[0] + ci * chunk_el.stride;
                    const uint8_t *vp = el_ptr[1] + i * vert_el.stride;

                    const uint32_t pcol = readV32(vp, ip_col);
                    const float op = (float)(pcol & 0xFFu) / 255.0f;
                    if (op < 0.002f)
                    {
                        ++stats_.skipped;
                        continue;
                    }

                    const uint32_t ppos = readV32(vp, ip_pos);
                    const float px = lerpF(readC(cp, c_min_x), readC(cp, c_max_x), (float)((ppos >> 21u) & 0x7FFu) / 2047.0f);
                    const float py = lerpF(readC(cp, c_min_y), readC(cp, c_max_y), (float)((ppos >> 11u) & 0x3FFu) / 1023.0f);
                    const float pz = lerpF(readC(cp, c_min_z), readC(cp, c_max_z), (float)(ppos & 0x7FFu) / 2047.0f);
                    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz))
                    {
                        ++stats_.skipped;
                        continue;
                    }

                    const uint32_t pscl = readV32(vp, ip_scl);
                    const float lsx = lerpF(readC(cp, c_min_sx), readC(cp, c_max_sx), (float)((pscl >> 21u) & 0x7FFu) / 2047.0f);
                    const float lsy = lerpF(readC(cp, c_min_sy), readC(cp, c_max_sy), (float)((pscl >> 11u) & 0x3FFu) / 1023.0f);
                    const float lsz = lerpF(readC(cp, c_min_sz), readC(cp, c_max_sz), (float)(pscl & 0x7FFu) / 2047.0f);

                    const uint32_t prot = readV32(vp, ip_rot);
                    const float qa = ((float)((prot >> 20u) & 0x3FFu) / 1023.0f - 0.5f) * kSqrt2;
                    const float qb = ((float)((prot >> 10u) & 0x3FFu) / 1023.0f - 0.5f) * kSqrt2;
                    const float qc = ((float)(prot & 0x3FFu) / 1023.0f - 0.5f) * kSqrt2;
                    const float qm = std::sqrt(std::max(0.0f, 1.0f - (qa * qa + qb * qb + qc * qc)));
                    Math::Quat rot;
                    switch (prot >> 30u)
                    {
                    case 0u: rot = Math::Quat(qa, qb, qc, qm); break;
                    case 1u: rot = Math::Quat(qm, qb, qc, qa); break;
                    case 2u: rot = Math::Quat(qb, qm, qc, qa); break;
                    default: rot = Math::Quat(qb, qc, qm, qa); break;
                    }

                    float cr = (float)((pcol >> 24u) & 0xFFu) / 255.0f;
                    float cg = (float)((pcol >> 16u) & 0xFFu) / 255.0f;
                    float cb = (float)((pcol >> 8u) & 0xFFu) / 255.0f;
                    if (has_color_bounds)
                    {
                        cr = lerpF(readC(cp, c_min_r), readC(cp, c_max_r), cr);
                        cg = lerpF(readC(cp, c_min_g), readC(cp, c_max_g), cg);
                        cb = lerpF(readC(cp, c_min_b), readC(cp, c_max_b), cb);
                    }

                    Splat s;
                    s.position = Math::Vec3(px, py, pz);
                    s.scale = Math::Vec3(std::exp(lsx), std::exp(lsy), std::exp(lsz));
                    s.rotation = rot.normalized();
                    s.color = (sh_degree_ > 0u)
                        ? Math::Color(cr, cg, cb, 1.0f)
                        : Math::Color(std::max(0.0f, cr), std::max(0.0f, cg), std::max(0.0f, cb), 1.0f);
                    s.opacity = op;
                    computeCov3D(s.scale, s.rotation, s.cov3d);
                    splats_.push_back(s);

                    if (sh_rest_coeffs_ > 0u && sh_base)
                    {
                        const uint8_t *sp = sh_base + i * sh_stride_bytes;
                        for (uint32_t k = 0; k < sh_rest_coeffs_; ++k)
                        {
                            sh_rest_.push_back((float)sp[k] * (8.0f / 255.0f) - 4.0f);
                            sh_rest_.push_back((float)sp[sh_src_coeffs + k] * (8.0f / 255.0f) - 4.0f);
                            sh_rest_.push_back((float)sp[2u * sh_src_coeffs + k] * (8.0f / 255.0f) - 4.0f);
                        }
                    }
                }

                if (splats_.empty())
                {
                    if (error) *error = "compressed PLY contains no usable splats";
                    return false;
                }
                bounds_.minPoint = splats_[0].position;
                bounds_.maxPoint = splats_[0].position;
                bounds_.valid = true;
                for (const Splat &s : splats_) bounds_.expand(s.position);

                loaded_ = true;
                generation_ = g_cloud_generation.fetch_add(1, std::memory_order_relaxed);
                source_path_ = path;
                GEN_LOG_INFO("[Splat] loaded %zu splats from %s (compressed_ply, SH deg %u)",
                             splats_.size(), path.c_str(), sh_degree_);
                return true;
            }

            // ---- Standard PLY path (ASCII, binary_little_endian, binary_big_endian) ----
            const uint64_t vertex_count = vert_el.count;
            const std::vector<Property> &properties = vert_el.properties;
            const size_t stride = vert_el.stride;
            if (!stride || findProp("x") < 0 || findProp("y") < 0 || findProp("z") < 0)
            {
                if (error) *error = "PLY vertex requires x, y and z";
                return false;
            }

            const int ix = findProp("x"), iy = findProp("y"), iz = findProp("z");
            const int idc0 = findProp("f_dc_0"), idc1 = findProp("f_dc_1"), idc2 = findProp("f_dc_2");
            const int iop = findProp("opacity");
            const int is0 = findProp("scale_0"), is1 = findProp("scale_1"), is2 = findProp("scale_2");
            const int ir0 = findProp("rot_0"), ir1 = findProp("rot_1"), ir2 = findProp("rot_2"), ir3 = findProp("rot_3");
            const int ired = findProp("red"), igreen = findProp("green"), iblue = findProp("blue"), ialpha = findProp("alpha");
            const int iscale = findProp("scale");
            const bool has_3dgs = (idc0 >= 0);

            std::vector<int> irest;
            if (has_3dgs)
            {
                for (int r = 0; r < 45; ++r)
                {
                    std::string key = "f_rest_" + std::to_string(r);
                    int idx = findProp(key.c_str());
                    if (idx < 0) break;
                    irest.push_back(idx);
                }
                const uint32_t coeffs = (uint32_t)(irest.size() / 3u);
                if (coeffs >= 15u) { sh_degree_ = 3; sh_rest_coeffs_ = 15; }
                else if (coeffs >= 8u) { sh_degree_ = 2; sh_rest_coeffs_ = 8; }
                else if (coeffs >= 3u) { sh_degree_ = 1; sh_rest_coeffs_ = 3; }
                else { sh_degree_ = 0; sh_rest_coeffs_ = 0; }
            }

            stats_.binary = !ascii;
            stats_.vertices = vertex_count;
            stats_.has_sh = has_3dgs;
            stats_.sh_degree = sh_degree_;
            const uint8_t *cursor = payload;
            if (!ascii)
            {
                for (int ei = 0; ei <= vertex_el_idx; ++ei)
                {
                    const auto &el = elements[size_t(ei)];
                    if (el.has_list || !el.stride || el.count > size_t(end - cursor) / el.stride)
                    {
                        if (error) *error = "invalid or truncated PLY data";
                        return false;
                    }
                    if (ei < vertex_el_idx) cursor += size_t(el.count) * el.stride;
                }
            }
            const size_t reserve_count = ascii ? std::min<size_t>(vertex_count, 65536) : size_t(vertex_count);
            splats_.reserve(reserve_count);
            if (sh_rest_coeffs_ > 0) sh_rest_.reserve(reserve_count * sh_rest_coeffs_ * 3u);

            auto pushVertex = [&](auto getField)
            {
                Splat splat;
                splat.position = Math::Vec3(getField(ix, 0.0f), getField(iy, 0.0f), getField(iz, 0.0f));
                if (!std::isfinite(splat.position.x) || !std::isfinite(splat.position.y) ||
                    !std::isfinite(splat.position.z))
                {
                    ++stats_.skipped;
                    return;
                }
                if (has_3dgs)
                {
                    const float r = 0.5f + kSHC0 * getField(idc0, 0.0f);
                    const float g = 0.5f + kSHC0 * getField(idc1, 0.0f);
                    const float b = 0.5f + kSHC0 * getField(idc2, 0.0f);
                    splat.color = (sh_degree_ > 0)
                        ? Math::Color(r, g, b, 1.0f)
                        : Math::Color(std::max(0.0f, r), std::max(0.0f, g), std::max(0.0f, b), 1.0f);
                    splat.opacity = sigmoid(getField(iop, 0.0f));
                    splat.scale = Math::Vec3(std::exp(getField(is0, -3.0f)),
                                             std::exp(getField(is1, -3.0f)),
                                             std::exp(getField(is2, -3.0f)));
                    const Math::Quat q(getField(ir1, 0.0f), getField(ir2, 0.0f),
                                       getField(ir3, 0.0f), getField(ir0, 1.0f));
                    splat.rotation = q.normalized();
                }
                else
                {
                    splat.color = Math::Color(channel(getField(ired, 255.0f)),
                                              channel(getField(igreen, 255.0f)),
                                              channel(getField(iblue, 255.0f)), 1.0f);
                    splat.opacity = channel(getField(ialpha, 255.0f));
                    const float s = getField(iscale, 0.04f) * (is0 >= 0 ? std::exp(getField(is0, -3.0f)) : 1.0f);
                    splat.scale = Math::Vec3(std::max(1e-4f, s));
                    splat.rotation = Math::Quat::identity();
                }
                if (!std::isfinite(splat.opacity) || splat.opacity < 0.002f)
                {
                    ++stats_.skipped;
                    return;
                }
                computeCov3D(splat.scale, splat.rotation, splat.cov3d);
                splats_.push_back(splat);
                if (sh_rest_coeffs_ > 0)
                {
                    const size_t n_per_ch = irest.size() / 3u;
                    for (uint32_t k = 0; k < sh_rest_coeffs_; ++k)
                    {
                        sh_rest_.push_back(getField(irest[k], 0.0f));
                        sh_rest_.push_back(getField(irest[n_per_ch + k], 0.0f));
                        sh_rest_.push_back(getField(irest[2u * n_per_ch + k], 0.0f));
                    }
                }
            };

            if (ascii)
            {
                std::istringstream body(std::string(reinterpret_cast<const char *>(payload),
                                                    (size_t)(end - payload)));
                std::string line;
                // Skip lines belonging to any elements that precede `vertex`.
                for (int ei = 0; ei < vertex_el_idx; ++ei)
                    for (uint64_t skip = 0; skip < elements[(size_t)ei].count && std::getline(body, line); ++skip) {}

                std::vector<float> values(properties.size());
                for (uint64_t i = 0; i < vertex_count; ++i)
                {
                    if (!std::getline(body, line))
                    {
                        clear();
                        if (error) *error = "truncated ASCII PLY data";
                        return false;
                    }
                    std::istringstream ls(line);
                    bool ok = true;
                    for (size_t p = 0; p < properties.size(); ++p)
                        if (!(ls >> values[p])) { ok = false; break; }
                    if (ok)
                        pushVertex([&](int idx, float fb) { return idx >= 0 ? values[(size_t)idx] : fb; });
                    else
                        ++stats_.skipped;
                }
            }
            else
            {
                for (uint64_t i = 0; i < vertex_count; ++i)
                {
                    pushVertex([&](int idx, float fb) -> float
                    {
                        if (idx < 0) return fb;
                        const Property &pr = properties[(size_t)idx];
                        return readScalarFloat(cursor + pr.byte_offset, pr.type, big_endian);
                    });
                    cursor += stride;
                }
            }

            if (splats_.empty())
            {
                if (error) *error = "PLY contains no usable splats";
                return false;
            }
            bounds_.minPoint = splats_[0].position;
            bounds_.maxPoint = splats_[0].position;
            bounds_.valid = true;
            for (const Splat &s : splats_)
            {
                bounds_.expand(s.position);
            }
            loaded_ = true;
            generation_ = g_cloud_generation.fetch_add(1, std::memory_order_relaxed);
            source_path_ = path;
            GEN_LOG_INFO("[Splat] loaded %zu splats from %s (%s, %s, SH deg %u)",
                         splats_.size(), path.c_str(),
                         stats_.format.c_str(),
                         stats_.has_sh ? "3DGS" : "point cloud", sh_degree_);
            return true;
        }

        size_t SplatSettings::inputCount(size_t available, const Render::CameraState &camera) const
        {
            size_t count = max_splats ? std::min<size_t>(available, max_splats) : available;
            if (!(lod_distance > 0.f) || camera.orthographic || count <= 1) return count;

            // A scan's bounds may include a distant sky shell. Use the author's
            // pivot and fixed bands so changing views reuses the same GPU prefix.
            const float distance = Math::length(camera.position - model_matrix.translation());
            for (unsigned level = 0; level < 3 && distance >= lod_distance * (1u << level); ++level)
                count = count / 2 + count % 2;
            return count;
        }

        size_t GaussianSplatRenderer::projectAndSort(const Render::CameraState &camera,
                                                     float width,
                                                     float height,
                                                     const GaussianSplatCloud &cloud,
                                                     const SplatSettings &settings,
                                                     std::vector<ProjectedSplat> &out_instances)
        {
            CloudBatchEntry entry;
            entry.cloud = &cloud;
            entry.settings = settings;
            return projectAndSortBatch(camera, width, height, &entry, 1u, out_instances, settings.sort);
        }

        size_t GaussianSplatRenderer::projectAndSortBatch(const Render::CameraState &camera,
                                                          float width,
                                                          float height,
                                                          const CloudBatchEntry *entries,
                                                          size_t entry_count,
                                                          std::vector<ProjectedSplat> &out_instances,
                                                          bool sort)
        {
            stats_ = SplatRenderStats{};
            out_instances.clear();
            if (!entries || entry_count == 0 || width <= 0.0f || height <= 0.0f) return 0;

            const Math::Vec3 R0 = camera.right;
            const Math::Vec3 R1 = -camera.up;
            const Math::Vec3 R2 = camera.forward;
            const Math::Vec3 eye = camera.position;

            const float fy = 0.5f * height * camera.projection.m[5];
            const float fx = 0.5f * width * camera.projection.m[0];
            const float tan_fovx = 0.5f * width / fx;
            const float tan_fovy = 0.5f * height / fy;
            const float lim_x = 1.3f * tan_fovx;
            const float lim_y = 1.3f * tan_fovy;
            const float inv_w2 = 2.0f / width;
            const float inv_h2 = 2.0f / height;
            const float far_clip = camera.far_plane;

            const auto t_proj0 = std::chrono::steady_clock::now();
#if defined(__EMSCRIPTEN__)
            const unsigned hw_threads = 1u;
#else
            const unsigned hw_threads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
#endif

            auto &items = out_instances;
            size_t total_input = 0;
            for (size_t e = 0; e < entry_count; ++e)
            {
                const GaussianSplatCloud *cloud = entries[e].cloud;
                if (!cloud || !cloud->loaded()) continue;
                const SplatSettings &settings = entries[e].settings;
                const size_t total = cloud->count();
                const size_t limit = settings.inputCount(total, camera);
                stats_.selected += limit;
                total_input += total;
                if (limit == 0) continue;

                const Math::Mat4 &M = settings.model_matrix;
                const bool has_model = std::memcmp(M.m, Math::Mat4::identity().m, sizeof(M.m)) != 0;

                const float scale2 = settings.size_scale * settings.size_scale;
                const float eps2d = std::max(1e-4f, settings.eps2d);
                const float near_clip = std::max({1e-5f, settings.near_plane, camera.near_plane});
                const float alpha_cut = std::max(1e-5f, settings.alpha_cutoff);
                const float large_sigma = std::clamp(settings.large_splat_sigma, 1.5f, 3.33f);
                const float max_rad = settings.max_screen_radius;
                const bool do_sh = settings.evaluate_sh && settings.colored &&
                                   cloud->shDegree() > 0 && !cloud->shRest().empty();
                const uint32_t sh_deg = cloud->shDegree();
                const uint32_t sh_stride = cloud->shRestCoeffsPerChannel() * 3u;
                const float *sh_rest_ptr = cloud->shRest().data();
                const Splat *splats = cloud->splats().data();

                // Transform world-space view direction back into the cloud's local frame so
                // view-dependent SH lobes (degrees 1..3) rotate accurately with `model_matrix`.
                Math::Vec3 eye_local = eye;
                bool has_inv_model = false;
                if (has_model && do_sh)
                {
                    const float det3 =
                        M.m[0] * (M.m[5] * M.m[10] - M.m[6] * M.m[9]) -
                        M.m[4] * (M.m[1] * M.m[10] - M.m[2] * M.m[9]) +
                        M.m[8] * (M.m[1] * M.m[6] - M.m[2] * M.m[5]);
                    if (std::fabs(det3) > 1e-10f)
                    {
                        eye_local = camera.orthographic ? Math::normalize(M.inversed().transformDirection(R2))
                                                        : M.inversed().transformPoint(eye);
                        has_inv_model = true;
                    }
                }

                auto transformRow = [&](const Math::Vec3 &r) -> Math::Vec3
                {
                    if (!has_model) return r;
                    return Math::Vec3(
                        r.x * M.m[0] + r.y * M.m[1] + r.z * M.m[2],
                        r.x * M.m[4] + r.y * M.m[5] + r.z * M.m[6],
                        r.x * M.m[8] + r.y * M.m[9] + r.z * M.m[10]);
                };
                const Math::Vec3 w0 = transformRow(R0);
                const Math::Vec3 w1 = transformRow(R1);
                const Math::Vec3 w2 = transformRow(R2);

                const unsigned num_threads = (limit >= 16384u) ? hw_threads : 1u;
                std::vector<std::vector<ProjectedSplat>> buckets(num_threads);

                auto worker = [&](unsigned tid)
                {
                    const size_t begin = (limit * tid) / num_threads;
                    const size_t end = (limit * (tid + 1u)) / num_threads;
                    auto &local = buckets[tid];
                    local.reserve((end - begin) / 2u + 64u);

                    for (size_t i = begin; i < end; ++i)
                    {
                        const Splat &sp = splats[i];
                        const float op = Math::saturate(sp.opacity * settings.opacity_scale * settings.tint.a);
                        if (std::min(op, settings.max_alpha) < alpha_cut) continue;

                        const Math::Vec3 p = has_model ? M.transformPoint(sp.position) : sp.position;
                        const Math::Vec3 rel = p - eye;
                        const float tz = Math::dot(R2, rel);
                        if (tz <= near_clip || tz >= far_clip) continue;
                        const float tx = Math::dot(R0, rel);
                        const float ty = Math::dot(R1, rel);

                        const float inv_tz = camera.orthographic ? 1.0f : 1.0f / tz;
                        const auto clip = camera.view_projection * Math::Vec4(p, 1.0f);
                        if (clip.w <= 1e-5f) continue;
                        const float ndc_x = clip.x / clip.w, ndc_y = clip.y / clip.w;
                        const float sx = (ndc_x + 1.0f) * width * 0.5f;
                        const float sy = (1.0f - ndc_y) * height * 0.5f;

                        float a = eps2d, b = 0.0f, c = eps2d;
                        if (settings.anisotropic)
                        {
                            const float tx_c = std::clamp(tx * inv_tz, -lim_x, lim_x) * tz;
                            const float ty_c = std::clamp(ty * inv_tz, -lim_y, lim_y) * tz;
                            const float j00 = fx * inv_tz;
                            const float j02 = camera.orthographic ? 0.f : -fx * tx_c * inv_tz * inv_tz;
                            const float j11 = fy * inv_tz;
                            const float j12 = camera.orthographic ? 0.f : -fy * ty_c * inv_tz * inv_tz;

                            const Math::Vec3 t0 = j00 * w0 + j02 * w2;
                            const Math::Vec3 t1 = j11 * w1 + j12 * w2;

                            const float s00 = sp.cov3d[0] * scale2;
                            const float s01 = sp.cov3d[1] * scale2;
                            const float s02 = sp.cov3d[2] * scale2;
                            const float s11 = sp.cov3d[3] * scale2;
                            const float s12 = sp.cov3d[4] * scale2;
                            const float s22 = sp.cov3d[5] * scale2;

                            const float u0x = s00 * t0.x + s01 * t0.y + s02 * t0.z;
                            const float u0y = s01 * t0.x + s11 * t0.y + s12 * t0.z;
                            const float u0z = s02 * t0.x + s12 * t0.y + s22 * t0.z;

                            const float u1x = s00 * t1.x + s01 * t1.y + s02 * t1.z;
                            const float u1y = s01 * t1.x + s11 * t1.y + s12 * t1.z;
                            const float u1z = s02 * t1.x + s12 * t1.y + s22 * t1.z;

                            a = t0.x * u0x + t0.y * u0y + t0.z * u0z + eps2d;
                            b = t0.x * u1x + t0.y * u1y + t0.z * u1z;
                            c = t1.x * u1x + t1.y * u1y + t1.z * u1z + eps2d;
                        }
                        else
                        {
                            const float ms = std::max(sp.scale.x, std::max(sp.scale.y, sp.scale.z)) * settings.size_scale;
                            const float r_px = ms * fx * inv_tz;
                            a = c = r_px * r_px + eps2d;
                            b = 0.0f;
                        }

                        const float det = a * c - b * b;
                        if (!(det > 1e-8f)) continue;

                        const float mid = 0.5f * (a + c);
                        const float disc = std::sqrt(std::max(0.0f, mid * mid - det));
                        const float lambda1 = std::max(0.1f, mid + disc);
                        const float lambda2 = std::max(0.1f, mid - disc);

                        float k = std::min(3.33f, std::sqrt(std::max(0.0f, 2.0f * std::log(op / alpha_cut))));
                        if (k <= 1e-3f) continue;
                        float r1 = std::min(max_rad, k * std::sqrt(lambda1));
                        float r2 = std::min(max_rad, k * std::sqrt(lambda2));
                        float cutoff = alpha_cut;
                        // Scale the capped axes and UV domain together. Keep at least 12 px
                        // on the minor axis to protect fine detail and thin silhouettes.
                        if (r2 > 12.f && k > large_sigma)
                        {
                            const float scale = std::max(large_sigma / k, 12.f / r2);
                            r1 *= scale;
                            r2 *= scale;
                            k *= scale;
                            cutoff = std::max(alpha_cut, op * std::exp(-0.5f * k * k));
                        }
                        const float bound_r = std::max(r1, r2);
                        if (bound_r < 0.25f) continue;
                        if (sx + bound_r < 0.0f || sx - bound_r > width || sy + bound_r < 0.0f || sy - bound_r > height)
                            continue;

                        float e1x = 1.0f, e1y = 0.0f;
                        if (std::fabs(b) > 1e-6f)
                        {
                            const float vx = lambda1 - c;
                            const float vy = b;
                            const float len = std::sqrt(vx * vx + vy * vy);
                            if (len > 1e-8f) { e1x = vx / len; e1y = vy / len; }
                        }
                        else if (c > a)
                        {
                            e1x = 0.0f; e1y = 1.0f;
                        }
                        const float e2x = -e1y;
                        const float e2y = e1x;
                        // For offscreen centers, bound the rotated quad before SH and sorting.
                        if (sx < 0.f || sx > width || sy < 0.f || sy > height)
                        {
                            const float ex = std::abs(e1x) * r1 + std::abs(e2x) * r2 + .5f;
                            const float ey = std::abs(e1y) * r1 + std::abs(e2y) * r2 + .5f;
                            if (sx + ex < 0.f || sx - ex > width || sy + ey < 0.f || sy - ey > height)
                                continue;
                        }

                        const float ndc_z = settings.depth_test ? clip.z / clip.w : 0.5f;
                        Math::Vec3 rgb(1.0f, 1.0f, 1.0f);
                        if (settings.colored)
                        {
                            if (do_sh)
                            {
                                const Math::Vec3 vdir = camera.orthographic
                                    ? (has_inv_model ? eye_local : R2)
                                    : Math::normalize(has_inv_model ? sp.position - eye_local : rel);
                                rgb = evalSH(sp, sh_rest_ptr + i * sh_stride, sh_deg, vdir);
                            }
                            else
                            {
                                rgb = Math::Vec3(sp.color.r, sp.color.g, sp.color.b);
                            }
                        }
                        rgb.x = Math::saturate(rgb.x * settings.tint.r);
                        rgb.y = Math::saturate(rgb.y * settings.tint.g);
                        rgb.z = Math::saturate(rgb.z * settings.tint.b);
                        if (settings.srgb_to_linear)
                        {
                            rgb.x = srgbToLinear(rgb.x);
                            rgb.y = srgbToLinear(rgb.y);
                            rgb.z = srgbToLinear(rgb.z);
                        }

                        ProjectedSplat ps{};
                        ps.sort_key = depthToFarToNearKey(tz);
                        ps.ndc_x = ndc_x;
                        ps.ndc_y = ndc_y;
                        ps.ndc_z = ndc_z;
                        ps.axis1_x = (e1x * r1) * inv_w2;
                        ps.axis1_y = -(e1y * r1) * inv_h2;
                        ps.axis2_x = (e2x * r2) * inv_w2;
                        ps.axis2_y = -(e2y * r2) * inv_h2;
                        ps.sigma_k = k;
                        ps.color[0] = rgb.x;
                        ps.color[1] = rgb.y;
                        ps.color[2] = rgb.z;
                        ps.color[3] = op;
                        ps.alpha_cutoff = cutoff;
                        ps.max_alpha = Math::saturate(settings.max_alpha);
                        local.push_back(ps);
                    }
                };

#if defined(__EMSCRIPTEN__)
                worker(0u);
#else
                if (num_threads == 1u)
                {
                    worker(0u);
                }
                else
                {
                    std::vector<std::thread> threads;
                    threads.reserve(num_threads - 1u);
                    for (unsigned t = 1u; t < num_threads; ++t) threads.emplace_back(worker, t);
                    worker(0u);
                    for (auto &th : threads) th.join();
                }
#endif

                size_t added = 0;
                for (const auto &b : buckets) added += b.size();
                if (added == 0) continue;

                if (items.empty() && num_threads == 1u && entry_count == 1u)
                {
                    items = std::move(buckets[0]);
                }
                else
                {
                    items.reserve(items.size() + added);
                    for (auto &b : buckets) items.insert(items.end(), b.begin(), b.end());
                }
            }

            stats_.total = total_input;
            const size_t visible = items.size();
            stats_.visible = visible;
            stats_.project_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_proj0).count();
            if (visible == 0) return 0;

            const auto t_sort0 = std::chrono::steady_clock::now();
            if (sort)
            {
                std::vector<ProjectedSplat> scratch;
                radixSortSplats(items, scratch);
            }
            stats_.sort_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_sort0).count();

            stats_.drawn = visible;
            return visible;
        }

        RHI::RHITexture *GaussianSplatRenderer::falloffTexture(Render::RenderSystem &render)
        {
            if (owner_ != &render) { falloff_ = Render::GpuTexture{}; owner_ = &render; }
            if (falloff_.valid()) return falloff_.texture;
            constexpr uint32_t size = 64;
            ImageData image;
            image.width = image.height = size;
            image.channels = 4;
            image.is_hdr = false;
            image.pixels.resize((size_t)size * size * 4);
            for (uint32_t y = 0; y < size; ++y)
                for (uint32_t x = 0; x < size; ++x)
                {
                    const float nx = (x + 0.5f) / size * 2.0f - 1.0f;
                    const float ny = (y + 0.5f) / size * 2.0f - 1.0f;
                    const float r2 = nx * nx + ny * ny;
                    const float a = r2 >= 1.0f ? 0.0f : std::exp(-4.5f * r2) * (1.0f - r2 * r2);
                    const uint8_t alpha = (uint8_t)(Math::saturate(a) * 255.0f);
                    uint8_t *p = &image.pixels[((size_t)y * size + x) * 4];
                    p[0] = p[1] = p[2] = 255;
                    p[3] = alpha;
                }
            falloff_ = render.scene().textures().createFromImage(image, "__gaussian_falloff", false, false);
            return falloff_.texture;
        }

        RHI::RHISampler *GaussianSplatRenderer::falloffSampler(Render::RenderSystem &render)
        {
            if (!falloff_.valid()) falloffTexture(render);
            return falloff_.sampler;
        }

        void GaussianSplatRenderer::record(Render::RenderSystem &render, Render::CommandBuffer &cb,
                                           const GaussianSplatCloud &cloud, const SplatSettings &settings)
        {
            stats_ = SplatRenderStats{};
            if (!cloud.loaded()) return;
            RHI::RHITexture *texture = falloffTexture(render);
            RHI::RHISampler *sampler = falloffSampler(render);
            if (!texture) return;

            const Render::CameraState &camera = render.camera();
            Render::RenderTexturePtr target = render.hdrTarget();
            const float width = target ? (float)target->width() : 1280.0f;
            const float height = target ? (float)target->height() : 720.0f;
            const float focal = 0.5f * height / std::tan(Math::toRadians(camera.fov_degrees) * 0.5f);
            const Math::Vec3 eye = camera.position;

            struct Item
            {
                float depth;
                float sx, sy, radius;
                Math::Color color;
            };
            std::vector<Item> items;
            const size_t limit = settings.inputCount(cloud.count(), camera);
            items.reserve(limit);
            stats_.total = cloud.count();
            stats_.selected = limit;

            const auto project_start = std::chrono::steady_clock::now();
            for (size_t i = 0; i < limit; ++i)
            {
                const Splat &splat = cloud.splats()[i];
                const Math::Vec3 relative = splat.position - eye;
                const float depth = Math::dot(relative, camera.forward);
                if (depth <= camera.near_plane) continue;
                const Math::Vec4 clip = camera.view_projection * Math::Vec4(splat.position, 1.0f);
                if (clip.w <= 1e-4f) continue;
                const float ndc_x = clip.x / clip.w;
                const float ndc_y = clip.y / clip.w;
                const float sx = (ndc_x * 0.5f + 0.5f) * width;
                const float sy = (1.0f - (ndc_y * 0.5f + 0.5f)) * height;

                const float world_scale = std::max(splat.scale.x, std::max(splat.scale.y, splat.scale.z)) *
                                          settings.size_scale * 2.0f;
                float radius = world_scale * focal / depth;
                if (radius < 0.75f) radius = 0.75f;
                if (radius > settings.max_screen_radius) radius = settings.max_screen_radius;
                if (sx + radius < 0.0f || sx - radius > width || sy + radius < 0.0f || sy - radius > height)
                    continue;

                Item item;
                item.depth = depth;
                item.sx = sx;
                item.sy = sy;
                item.radius = radius;
                Math::Color base = settings.colored ? splat.color : Math::Color(1.0f, 1.0f, 1.0f, 1.0f);
                const float alpha = Math::saturate(splat.opacity * settings.opacity_scale);
                item.color = Math::Color(base.r * settings.tint.r, base.g * settings.tint.g,
                                         base.b * settings.tint.b, alpha * settings.tint.a);
                items.push_back(item);
            }
            stats_.visible = items.size();
            stats_.project_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - project_start).count();

            const auto sort_start = std::chrono::steady_clock::now();
            if (settings.sort)
            {
                std::stable_sort(items.begin(), items.end(),
                          [](const Item &a, const Item &b) { return a.depth > b.depth; });
            }
            stats_.sort_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - sort_start).count();

            for (const Item &item : items)
            {
                cb.drawImageTexture(texture, sampler, item.sx - item.radius, item.sy - item.radius,
                                    item.radius * 2.0f, item.radius * 2.0f, item.color);
            }
            stats_.drawn = items.size();
        }

    } // namespace Gaussian
} // namespace Genesis
