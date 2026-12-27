#include "resource/ktx2.hpp"
#include "resource/resource_types.hpp"
#ifndef GENESIS_SKIP_KTX2
#include "external/basisu/transcoder/basisu_transcoder.h"
#include "external/basisu/transcoder/basisu_astc_helpers.h"
#include "external/basisu/zstd/zstd.h"
#include "external/detex/detex.h"
#endif
#include "foundation_layer/genesis_log.hpp"
#if GENESIS_MOBILE_PROFILE
#include <SDL2/SDL.h>
#include <chrono>
#endif
#include <algorithm>
#include <cstring>
#include <mutex>

namespace Genesis::Ktx2
{
    namespace
    {
        constexpr uint8_t magic[] = {0xab, 0x4b, 0x54, 0x58, 0x20, 0x32, 0x30, 0xbb, 13, 10, 26, 10};
    }

    bool isContainer(const uint8_t *data, size_t count)
    {
        return data && count >= sizeof(magic) && !std::memcmp(data, magic, sizeof(magic));
    }

#ifdef GENESIS_SKIP_KTX2
    bool inspect(const Bytes &, Info &out, std::string &error)
    {
        out = {};
        error = "KTX2 decoder omitted from this fixed mobile package";
        return false;
    }
    bool prepare(const Bytes &file, const RHI::DeviceInfo &, int, Texture &out, std::string &error, uint64_t)
    {
        out = {};
        return inspect(file, out, error);
    }
    std::shared_ptr<ImageData> preview(const Bytes &, const std::string &) { return {}; }
#else
    namespace
    {
        using F = RHI::PixelFormat;
        using Target = basist::transcoder_texture_format;
        constexpr uint64_t maxBytes = 256ull << 20;

        uint32_t u32(const uint8_t *p)
        {
            return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        }
        uint64_t u64(const uint8_t *p) { return u32(p) | uint64_t(u32(p + 4)) << 32; }

        // KTX2 stores the Vulkan format number even on non-Vulkan targets.
        struct Format { uint32_t linear, gamma; F unorm, srgb; const char *label; };
        constexpr Format formats[] = {
            {37, 43, F::RGBA8_UNORM, F::RGBA8_SRGB, "RGBA8"},
            {147, 148, F::ETC2_RGB8_UNORM, F::ETC2_RGB8_SRGB, "ETC2 RGB"},
            {151, 152, F::ETC2_RGBA8_UNORM, F::ETC2_RGBA8_SRGB, "ETC2 RGBA"},
            {157, 158, F::ASTC_4x4_UNORM, F::ASTC_4x4_SRGB, "ASTC 4x4"},
            {165, 166, F::ASTC_6x6_UNORM, F::ASTC_6x6_SRGB, "ASTC 6x6"},
            {171, 172, F::ASTC_8x8_UNORM, F::ASTC_8x8_SRGB, "ASTC 8x8"}
        };
        F view(F f, bool srgb)
        {
            for (auto &pair : formats)
                if (pair.unorm == f || pair.srgb == f) return srgb ? pair.srgb : pair.unorm;
            return F::Undefined;
        }

        void initTables()
        {
            static std::once_flag ready;
            std::call_once(ready, [] { basist::basisu_transcoder_init(); });
        }

        bool expandBlocks(const uint8_t *src, F f, uint32_t width, uint32_t height, uint8_t *dst)
        {
            auto block = RHI::pixelBlock(f);
            const bool astc = f >= F::ASTC_4x4_UNORM;
            if (astc) initTables();
            alignas(16) uint8_t rgba[8 * 8 * 4];
            for (uint32_t y = 0; y < height; y += block.side)
                for (uint32_t x = 0; x < width; x += block.side, src += block.bytes)
                {
                    if (astc)
                    {
                        astc_helpers::log_astc_block decoded;
                        auto mode = RHI::pixelFormatIsSRGB(f) ? astc_helpers::cDecodeModeSRGB8 : astc_helpers::cDecodeModeLDR8;
                        if (!astc_helpers::unpack_block(src, decoded, block.side, block.side) ||
                            !astc_helpers::decode_block(decoded, rgba, block.side, block.side, mode)) return false;
                    }
                    else
                    {
                        auto decode = block.bytes == 8 ? detexDecompressBlockETC2 : detexDecompressBlockETC2_EAC;
                        if (!decode(src, DETEX_MODE_MASK_ALL_MODES_ETC2, 0, rgba)) return false;
                    }
                    for (uint32_t row = 0; row < std::min(height - y, block.side); ++row)
                        std::memcpy(dst + ((y + row) * width + x) * 4, rgba + row * block.side * 4,
                                    std::min(width - x, block.side) * 4);
                }
            return true;
        }

    }

    bool inspect(const Bytes &file, Info &out, std::string &error)
    {
        out = {};
        error.clear();
        auto fail = [&](const char *reason) { error = reason; return false; };
        const uint8_t *p = file.data();
        if (file.size() < 80 || file.size() > maxBytes || !isContainer(p, file.size()))
            return fail("Invalid KTX2 header or file exceeds 256 MiB");
        uint32_t vk = u32(p + 12), scheme = u32(p + 44);
        out.width = u32(p + 20);
        out.height = u32(p + 24);
        out.levels = std::max(1u, u32(p + 40));
        if (u32(p + 16) != 1 || !out.width || !out.height || out.width > 16384 || out.height > 16384 ||
            u32(p + 28) || u32(p + 32) || u32(p + 36) != 1)
            return fail("Expected one 2D LDR texture (up to 16384 per axis)");
        if (out.levels > 15 || !(std::max(out.width, out.height) >> (out.levels - 1)) ||
            file.size() < 80 + out.levels * 24)
            return fail("Invalid mip count or truncated index");

        // Validate all 64-bit ranges before allocating or calling a codec.
        struct Range { uint64_t begin, end; };
        Range used[19] = {{0, 80 + out.levels * 24}};
        size_t count = 1;
        auto reserve = [&](uint64_t offset, uint64_t size) {
            if (!size) return offset == 0;
            if (offset > file.size() || size > file.size() - offset) return false;
            for (size_t i = 0; i < count; ++i)
                if (offset < used[i].end && offset + size > used[i].begin) return false;
            used[count++] = {offset, offset + size};
            return true;
        };
        uint32_t dfd = u32(p + 48), dfdSize = u32(p + 52);
        if (dfdSize < 28 || !reserve(dfd, dfdSize) || u32(p + dfd) != dfdSize ||
            !reserve(u32(p + 56), u32(p + 60)) || !reserve(u64(p + 64), u64(p + 72)))
            return fail("Invalid KTX2 metadata range");
        if (dfdSize < 44 || u32(p + dfd + 4) != 0 ||
            (u32(p + dfd + 8) >> 16) < 40 || (u32(p + dfd + 8) >> 16) > dfdSize - 4)
            return fail("Invalid basic data format descriptor");
        const bool etc1s = !vk && p[dfd + 12] == 163;
        if (!vk)
        {
            if (etc1s ? (scheme != 1 || u64(p + 72) < 20 + 20 * out.levels) :
                        (p[dfd + 12] != 166 || (scheme != 0 && scheme != 2)))
                return fail("Expected ETC1S/BasisLZ or UASTC LDR with optional Zstd");
            out.codec = etc1s ? "Basis ETC1S" : "Basis UASTC";
            out.srgb = p[dfd + 14] == 2;
        }
        else
        {
            for (auto &pair : formats)
                if (vk == pair.linear || vk == pair.gamma)
                {
                    out.srgb = vk != pair.linear;
                    out.stored = out.srgb ? pair.srgb : pair.unorm;
                    out.codec = pair.label;
                }
            if (out.stored == F::Undefined || (scheme != 0 && scheme != 2))
                return fail("Unsupported KTX2 GPU format or supercompression");
        }
        const F source = vk ? out.stored : F::ASTC_4x4_UNORM;
        const auto block = RHI::pixelBlock(source);
        if (p[dfd + 16] + 1u != block.side || p[dfd + 17] + 1u != block.side ||
            p[dfd + 18] || p[dfd + 19])
            return fail("KTX2 block extent does not match format");
        for (uint32_t i = 0; i < out.levels; ++i)
        {
            const auto *entry = p + 80 + 24 * i;
            const auto size = u64(entry + 8), raw = u64(entry + 16);
            const auto expected = RHI::textureLevelBytes(source, std::max(1u, out.width >> i), std::max(1u, out.height >> i));
            if (!size || !reserve(u64(entry), size) || raw > maxBytes ||
                (etc1s ? raw != 0 : (raw != expected || (!scheme && size != expected))))
                return fail("Invalid KTX2 mip range or block count");
        }
        return true;
    }

    static bool decode(const Bytes &file, const RHI::DeviceInfo &device, int colorSpace,
                       Texture &out, std::string &error, bool cpuOnly, uint64_t limit)
    {
        out = {};
        if (!inspect(file, out, error)) return false;
        auto fail = [&](const char *reason) { error = reason; out = {}; return false; };
        auto dropLevel = [&]() {
            out.width = std::max(1u, out.width >> 1);
            out.height = std::max(1u, out.height >> 1);
            ++out.first_level;
            --out.levels;
        };
        while (!cpuOnly && (out.width > device.max_texture_size || out.height > device.max_texture_size))
        {
            if (out.levels == 1) return fail("No mip fits device texture limits");
            dropLevel();
        }
        const bool srgb = colorSpace < 0 ? out.srgb : colorSpace != 0;
        out.srgb = srgb;
        if (cpuOnly) out.levels = 1;
        const bool basis = out.stored == F::Undefined;
        const auto rgba = view(F::RGBA8_UNORM, srgb);
        F preferred = rgba;
        std::unique_ptr<basist::ktx2_transcoder> transcoder;
        Target target = Target::cTFRGBA32;
        if (basis)
        {
            initTables();
            transcoder = std::make_unique<basist::ktx2_transcoder>();
            if (!transcoder->init(file.data(), uint32_t(file.size())) ||
                (!transcoder->is_etc1s() && !transcoder->is_uastc()) || !transcoder->start_transcoding())
                return fail("Basis initialization failed");
            // UASTC maps directly to ASTC. Opaque ETC1S needs only 8 bytes
            // per ETC2 RGB block. Never lose alpha to save space.
            if (device.supports_astc_ldr && (transcoder->is_uastc() || !device.supports_etc2))
            {
                preferred = view(F::ASTC_4x4_UNORM, srgb);
                target = Target::cTFASTC_4x4_RGBA;
            }
            else if (device.supports_etc2)
            {
                const bool alpha = transcoder->get_has_alpha();
                preferred = view(alpha ? F::ETC2_RGBA8_UNORM : F::ETC2_RGB8_UNORM, srgb);
                target = alpha ? Target::cTFETC2_RGBA : Target::cTFETC1_RGB;
            }
        }
        else preferred = view(out.stored, srgb);

        // WebGPU checks block alignment at the chosen base level. An unaligned
        // mip can still fit as RGBA, and a smaller one may be aligned again.
        uint64_t total;
        for (;;)
        {
            out.format = !cpuOnly && device.supportsTexture2D(preferred, out.width, out.height) ? preferred : rgba;
            total = RHI::textureMipBytes(out.format, out.width, out.height, out.levels);
            if (total <= std::min(limit, maxBytes)) break;
            if (out.levels == 1) return fail("No mip fits texture budget or device limits");
            dropLevel();
        }
        if (out.format == rgba) target = Target::cTFRGBA32;
        out.data.resize(size_t(total));
        auto *dst = out.data.data();
        Bytes inflated;
        for (uint32_t mip = 0; mip < out.levels; ++mip)
        {
            const uint32_t w = std::max(1u, out.width >> mip), h = std::max(1u, out.height >> mip);
            const auto size = RHI::textureLevelBytes(out.format, w, h);
            if (basis)
            {
                const uint32_t units = uint32_t(size / RHI::pixelBlock(out.format).bytes);
                if (!transcoder->transcode_image_level(out.first_level + mip, 0, 0, dst, units, target))
                    return fail("Basis level transcode failed");
            }
            else
            {
                const auto *entry = file.data() + 80 + 24 * (out.first_level + mip);
                const uint8_t *src = file.data() + u64(entry);
                const auto packed = u64(entry + 8), raw = u64(entry + 16);
                const bool expand = RHI::pixelFormatIsCompressed(out.stored) && !RHI::pixelFormatIsCompressed(out.format);
                if (u32(file.data() + 44) == 2)
                {
                    if (expand) inflated.resize(raw);
                    uint8_t *dest = expand ? inflated.data() : dst;
                    if (ZSTD_decompress(dest, raw, src, packed) != raw) return fail("Invalid Zstd level");
                    src = dest;
                }
                if (expand)
                {
                    if (!expandBlocks(src, view(out.stored, srgb), w, h, dst)) return fail("Invalid GPU texture block");
                }
                else if (src != dst) std::memcpy(dst, src, size);
            }
            dst += size;
        }
        return true;
    }

    bool prepare(const Bytes &file, const RHI::DeviceInfo &device, int srgb, Texture &result, std::string &error,
                 uint64_t byteLimit)
    {
#if GENESIS_MOBILE_PROFILE
        const auto start = std::chrono::steady_clock::now();
#endif
        const bool ok = decode(file, device, srgb, result, error, false, byteLimit);
#if GENESIS_MOBILE_PROFILE
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        SDL_Log("Genesis ktx2 prepare_ms=%.3f ok=%d first_mip=%u bytes=%llu",
                elapsed.count(), int(ok), result.first_level, (unsigned long long)result.data.size());
#endif
        return ok;
    }

    std::shared_ptr<ImageData> preview(const Bytes &file, const std::string &name)
    {
        Texture tex;
        std::string error;
        if (!decode(file, {}, -1, tex, error, true, maxBytes)) return nullptr;
        auto image = std::make_shared<ImageData>();
        image->name = name;
        image->width = tex.width;
        image->height = tex.height;
        image->pixels = std::move(tex.data);
        return image;
    }

#endif

    RHI::RHITexture *upload(RHI::RHIDevice &device, const Texture &tex, const std::string &name)
    {
        if (tex.levels == 0 || tex.levels > 15 || !((tex.width | tex.height) >> (tex.levels - 1)) ||
            !device.info().supportsTexture2D(tex.format, tex.width, tex.height) ||
            tex.data.empty() || RHI::textureMipBytes(tex.format, tex.width, tex.height, tex.levels) != tex.data.size()) return nullptr;
        RHI::TextureDesc desc;
        desc.format = tex.format;
        desc.width = tex.width;
        desc.height = tex.height;
        desc.mip_levels = tex.levels;
        desc.name = name;
        desc.usage = uint32_t(RHI::TextureUsageFlagBits::Sampled) | uint32_t(RHI::TextureUsageFlagBits::TransferDst);
        // Only retry smaller, already validated levels on allocation failure.
        // Expanding to RGBA would make memory pressure worse. Never retry
        // submissions, since an asynchronous GPU failure may mean device loss.
        const auto backend = device.info().backend;
        const bool staged = backend == RHI::BackendType::Metal || backend == RHI::BackendType::Vulkan;
        RHI::RHITexture *texture = nullptr;
        RHI::RHIBuffer *staging = nullptr;
        size_t offset = 0;
        for (;;)
        {
            if (device.info().supportsTexture2D(desc.format, desc.width, desc.height))
                texture = device.createTexture(desc);
            if (texture)
            {
                if (!staged) break;
                RHI::BufferDesc buffer;
                buffer.name = "ktx2.mips";
                buffer.size = buffer.initial_data_size = tex.data.size() - offset;
                buffer.initial_data = tex.data.data() + offset;
                buffer.usage = uint32_t(RHI::BufferUsageFlagBits::TransferSrc);
                buffer.memory_usage = RHI::MemoryUsage::CpuToGpu;
                staging = device.createBuffer(buffer);
                if (staging) break;
                device.destroyTexture(texture);
                texture = nullptr;
            }
            if (desc.mip_levels == 1 || device.deviceLost()) return nullptr;
            offset += RHI::textureLevelBytes(desc.format, desc.width, desc.height);
            desc.width = std::max(1u, desc.width >> 1);
            desc.height = std::max(1u, desc.height >> 1);
            --desc.mip_levels;
        }
        if (offset || tex.first_level)
            GEN_LOG_WARN("[KTX2] '%s' using mip %u (%ux%u)", name.c_str(),
                         tex.first_level + tex.levels - desc.mip_levels, desc.width, desc.height);
        if (staging)
        {
            struct Copy { RHI::RHIBuffer *src; RHI::RHITexture *dst; } copy{staging, texture};
            device.submitImmediate([](RHI::RHICommandBuffer *cmd, void *arg) {
                auto &job = *static_cast<Copy *>(arg);
                RHI::TextureBarrier barrier;
                barrier.texture = job.dst;
                barrier.new_layout = RHI::TextureLayout::TransferDstOptimal;
                cmd->pipelineBarrier(&barrier, 1);
                RHI::BufferImageCopy region;
                for (uint32_t i = 0; i < job.dst->mipLevels(); ++i)
                {
                    region.mip_level = i;
                    region.width = std::max(1u, job.dst->width() >> i);
                    region.height = std::max(1u, job.dst->height() >> i);
                    cmd->copyBufferToImage(job.src, job.dst, region);
                    region.buffer_offset += RHI::textureLevelBytes(job.dst->format(), region.width, region.height);
                }
                barrier.old_layout = barrier.new_layout;
                barrier.new_layout = RHI::TextureLayout::ShaderReadOnlyOptimal;
                cmd->pipelineBarrier(&barrier, 1);
            }, &copy);
            device.destroyBuffer(staging);
        }
        else
        {
            auto *data = tex.data.data() + offset;
            for (uint32_t i = 0; i < desc.mip_levels; ++i)
            {
                const auto w = std::max(1u, desc.width >> i), h = std::max(1u, desc.height >> i);
                const auto bytes = RHI::textureLevelBytes(tex.format, w, h);
                device.writeTexture(texture, data, bytes, w, h, i);
                data += bytes;
            }
        }
        return texture;
    }
}
