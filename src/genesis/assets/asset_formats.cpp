/*
 * Genesis Render - Asset Pipeline binary container formats implementation
 */
#include "assets/asset_formats.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Assets
    {
        namespace
        {
            static constexpr uint32_t kGtexMagic = 0x58455447u; // "GTEX" little-endian
            static constexpr uint32_t kGtexVersion = 1u;

            struct GtexHeaderV1
            {
                uint32_t magic = kGtexMagic;
                uint32_t version = kGtexVersion;
                uint32_t resource_type = 0;
                uint32_t width = 0;
                uint32_t height = 0;
                uint32_t layers = 1;
                uint32_t channels = 4;
                uint32_t flags = 0;          // bit0 = is_hdr, bit1 = generate_mipmaps, bit2 = has_bitmap
                int32_t color_space = 1;     // -1 = auto, 0 = linear, 1 = srgb
                uint32_t filter_mode = 0;
                uint32_t wrap_mode = 0;
                uint32_t preview_layer = 0;
                uint64_t pixel_bytes = 0;
                uint64_t bitmap_bytes = 0;
            };

            void appendBytes(std::vector<uint8_t> &buf, const void *src, size_t n)
            {
                if (!src || n == 0) return;
                const uint8_t *p = static_cast<const uint8_t *>(src);
                buf.insert(buf.end(), p, p + n);
            }

            void appendU16LE(std::vector<uint8_t> &buf, uint16_t v)
            {
                uint8_t b[2] = {(uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu)};
                buf.insert(buf.end(), b, b + 2);
            }

            void appendU32LE(std::vector<uint8_t> &buf, uint32_t v)
            {
                uint8_t b[4] = {
                    (uint8_t)(v & 0xFFu),
                    (uint8_t)((v >> 8) & 0xFFu),
                    (uint8_t)((v >> 16) & 0xFFu),
                    (uint8_t)((v >> 24) & 0xFFu),
                };
                buf.insert(buf.end(), b, b + 4);
            }

            uint32_t calcMipLevels(uint32_t w, uint32_t h, uint32_t d = 1)
            {
                uint32_t levels = 1;
                while (w > 1 || h > 1 || d > 1)
                {
                    w = std::max(1u, w >> 1);
                    h = std::max(1u, h >> 1);
                    d = std::max(1u, d >> 1);
                    ++levels;
                }
                return levels;
            }

            struct ImmediateMipReq
            {
                RHI::RHITexture *tex = nullptr;
            };

            void recordGenerateMips(RHI::RHICommandBuffer *cb, void *user)
            {
                auto *req = static_cast<ImmediateMipReq *>(user);
                if (cb && req && req->tex) cb->generateMipmaps(req->tex);
            }
        } // namespace

        bool writeGtexFile(const std::string &path, const GtexContainer &c, std::string *error)
        {
            if (!c.valid())
            {
                if (error) *error = "Invalid GtexContainer dimensions or pixel payload";
                return false;
            }

            GtexHeaderV1 hdr{};
            hdr.resource_type = (uint32_t)c.resource_type;
            hdr.width = c.width;
            hdr.height = c.height;
            hdr.layers = c.layers;
            hdr.channels = 4;
            hdr.flags = (c.is_hdr ? 1u : 0u) | (c.generate_mipmaps ? 2u : 0u) | (c.bitmap.valid() ? 4u : 0u);
            hdr.color_space = c.color_space;
            hdr.filter_mode = c.filter_mode;
            hdr.wrap_mode = c.wrap_mode;
            hdr.preview_layer = std::min(c.preview_layer, c.layers - 1);

            const size_t texels = (size_t)c.layers * c.width * c.height * 4;
            hdr.pixel_bytes = c.is_hdr ? (uint64_t)(texels * sizeof(float)) : (uint64_t)texels;
            hdr.bitmap_bytes = c.bitmap.valid() ? (uint64_t)c.bitmap.bits.size() : 0ull;

            std::vector<uint8_t> out;
            out.reserve(sizeof(GtexHeaderV1) + (size_t)hdr.pixel_bytes + (size_t)hdr.bitmap_bytes);
            appendBytes(out, &hdr, sizeof(hdr));
            if (c.is_hdr)
                appendBytes(out, c.hdr_slices.data(), (size_t)hdr.pixel_bytes);
            else
                appendBytes(out, c.rgba8_slices.data(), (size_t)hdr.pixel_bytes);

            if (hdr.bitmap_bytes > 0)
                appendBytes(out, c.bitmap.bits.data(), (size_t)hdr.bitmap_bytes);

            if (!ResourceIO::writeFile(path, out.data(), out.size()))
            {
                if (error) *error = "Failed writing .gtex file: " + path;
                return false;
            }
            return true;
        }

        bool readGtexFile(const std::string &path, GtexContainer &out, std::string *error)
        {
            std::vector<uint8_t> raw;
            if (!ResourceIO::readFileDirect(path, raw))
            {
                if (error) *error = "Cannot read .gtex file: " + path;
                return false;
            }
            if (raw.size() < sizeof(GtexHeaderV1))
            {
                if (error) *error = "Truncated .gtex header: " + path;
                return false;
            }

            GtexHeaderV1 hdr{};
            std::memcpy(&hdr, raw.data(), sizeof(hdr));
            if (hdr.magic != kGtexMagic || hdr.version != kGtexVersion)
            {
                if (error) *error = "Unsupported .gtex magic or version: " + path;
                return false;
            }
            if (hdr.width == 0 || hdr.height == 0 || hdr.layers == 0)
            {
                if (error) *error = "Zero dimension in .gtex header: " + path;
                return false;
            }

            const size_t needed = sizeof(GtexHeaderV1) + (size_t)hdr.pixel_bytes + (size_t)hdr.bitmap_bytes;
            if (raw.size() < needed)
            {
                if (error) *error = "Truncated .gtex payload: " + path;
                return false;
            }

            out = GtexContainer{};
            out.resource_type = hdr.resource_type < (uint32_t)ImportResourceType::Count
                                    ? (ImportResourceType)hdr.resource_type
                                    : ImportResourceType::Texture2D;
            out.width = hdr.width;
            out.height = hdr.height;
            out.layers = hdr.layers;
            out.channels = 4;
            out.is_hdr = (hdr.flags & 1u) != 0;
            out.generate_mipmaps = (hdr.flags & 2u) != 0;
            out.color_space = hdr.color_space;
            out.filter_mode = hdr.filter_mode;
            out.wrap_mode = hdr.wrap_mode;
            out.preview_layer = std::min(hdr.preview_layer, out.layers - 1);

            const uint8_t *payload = raw.data() + sizeof(GtexHeaderV1);
            if (out.is_hdr)
            {
                const size_t float_count = (size_t)hdr.pixel_bytes / sizeof(float);
                out.hdr_slices.resize(float_count);
                if (hdr.pixel_bytes > 0) std::memcpy(out.hdr_slices.data(), payload, (size_t)hdr.pixel_bytes);
            }
            else
            {
                out.rgba8_slices.assign(payload, payload + (size_t)hdr.pixel_bytes);
            }

            if ((hdr.flags & 4u) != 0 && hdr.bitmap_bytes > 0)
            {
                out.bitmap.width = out.width;
                out.bitmap.height = out.height;
                const uint8_t *bm_ptr = payload + (size_t)hdr.pixel_bytes;
                out.bitmap.bits.assign(bm_ptr, bm_ptr + (size_t)hdr.bitmap_bytes);
            }
            return out.valid();
        }

        std::shared_ptr<ImageData> extractSliceAsImage(const GtexContainer &c,
                                                       uint32_t slice_index,
                                                       const std::string &source_path)
        {
            if (!c.valid()) return nullptr;
            const uint32_t layer = std::min(slice_index, c.layers - 1);
            const size_t slice_elems = (size_t)c.width * c.height * 4;

            auto img = std::make_shared<ImageData>();
            img->width = c.width;
            img->height = c.height;
            img->channels = 4;
            img->is_hdr = c.is_hdr;
            img->is_cube = (c.resource_type == ImportResourceType::Cubemap);
            img->source_path = source_path;
            img->name = ResourceIO::pathFilename(source_path);
            img->color_space_override = c.color_space;
            img->mipmap_override = c.generate_mipmaps ? 1 : 0;
            img->filter_mode = c.filter_mode;
            img->wrap_mode = c.wrap_mode;
            img->slice_count = c.layers;
            img->imported_kind = importResourceTypeId(c.resource_type);

            if (c.is_hdr)
            {
                const float *src = c.hdr_slices.data() + (size_t)layer * slice_elems;
                img->hdr.assign(src, src + slice_elems);
            }
            else
            {
                const uint8_t *src = c.rgba8_slices.data() + (size_t)layer * slice_elems;
                img->pixels.assign(src, src + slice_elems);
            }
            return img;
        }

        RHI::RHITexture *createGpuTextureFromGtex(RHI::RHIDevice *device,
                                                  const GtexContainer &c,
                                                  const std::string &debug_name)
        {
            if (!device || !c.valid()) return nullptr;

            const bool use_srgb = (!c.is_hdr) && (c.color_space != 0);

            RHI::TextureDesc desc;
            desc.width = c.width;
            desc.height = c.height;
            desc.depth = 1;
            desc.array_layers = 1;
            desc.format = c.is_hdr ? RHI::PixelFormat::RGBA16_SFLOAT
                                   : (use_srgb ? RHI::PixelFormat::RGBA8_SRGB : RHI::PixelFormat::RGBA8_UNORM);

            if (c.resource_type == ImportResourceType::Texture2DArray)
            {
                desc.type = RHI::TextureType::Tex2D;
                desc.array_layers = std::max(1u, c.layers);
            }
            else if (c.resource_type == ImportResourceType::Texture3D)
            {
                desc.type = RHI::TextureType::Tex3D;
                desc.depth = std::max(1u, c.layers);
            }
            else if (c.resource_type == ImportResourceType::Cubemap && c.layers >= 6)
            {
                desc.type = RHI::TextureType::TexCube;
                desc.array_layers = 1;
            }
            else
            {
                desc.type = RHI::TextureType::Tex2D;
                desc.array_layers = 1;
            }

            // Mipmap generation on GPU render passes is universally supported on 2D single-layer LDR/HDR;
            // for multi-layer array / 3D textures keep mip_levels = 1 unless single-layer 2D.
            const bool can_hw_mips = c.generate_mipmaps &&
                                     desc.type == RHI::TextureType::Tex2D &&
                                     desc.array_layers == 1 &&
                                     !c.is_hdr;
            desc.mip_levels = can_hw_mips ? calcMipLevels(c.width, c.height, 1) : 1;
            desc.generate_mipmaps = can_hw_mips && desc.mip_levels > 1;
            desc.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled |
                         (uint32_t)RHI::TextureUsageFlagBits::TransferDst |
                         (uint32_t)RHI::TextureUsageFlagBits::TransferSrc;
            desc.name = debug_name;

            // Convert HDR float32 to RGBA8 if RGBA16F upload path is not used here, or quantize cleanly:
            std::vector<uint8_t> upload_bytes;
            const void *upload_ptr = nullptr;
            size_t upload_size = 0;

            uint32_t upload_layers = 1;
            if (desc.type == RHI::TextureType::Tex3D) upload_layers = desc.depth;
            else if (desc.type == RHI::TextureType::TexCube) upload_layers = 6;
            else upload_layers = desc.array_layers;

            if (c.is_hdr)
            {
                // Re-target as RGBA8_UNORM tone-mapped if needed so writeTexture bpp matches 4 bytes
                desc.format = RHI::PixelFormat::RGBA8_UNORM;
                const size_t total = (size_t)upload_layers * c.width * c.height * 4;
                upload_bytes.resize(total);
                for (size_t i = 0; i < total; ++i)
                {
                    const float v = i < c.hdr_slices.size() ? c.hdr_slices[i] : 0.0f;
                    const float mapped = (i % 4 == 3) ? std::clamp(v, 0.0f, 1.0f)
                                                      : std::clamp(v / (1.0f + std::max(0.0f, v)), 0.0f, 1.0f);
                    upload_bytes[i] = (uint8_t)std::lround(mapped * 255.0f);
                }
                upload_ptr = upload_bytes.data();
                upload_size = upload_bytes.size();
            }
            else
            {
                upload_size = (size_t)upload_layers * c.width * c.height * 4;
                upload_ptr = c.rgba8_slices.data();
            }

            RHI::RHITexture *tex = device->createTexture(desc);
            if (!tex) return nullptr;

            device->writeTexture(tex, upload_ptr, upload_size, c.width, c.height, 0, 0, upload_layers);
            if (desc.generate_mipmaps)
            {
                ImmediateMipReq req{tex};
                device->submitImmediate(recordGenerateMips, &req);
            }
            return tex;
        }

        bool readbackGpuTextureSlice(RHI::RHIDevice *device,
                                     RHI::RHITexture *texture,
                                     uint32_t slice_index,
                                     std::vector<uint8_t> &rgba_out)
        {
            if (!device || !texture) return false;
            const uint32_t w = texture->width();
            const uint32_t h = texture->height();
            const uint32_t bpp = RHI::pixelFormatBytesPerPixel(texture->format());
            if (w == 0 || h == 0 || bpp == 0) return false;

            rgba_out.resize((size_t)w * h * bpp);
            RHI::RHICommandBuffer *cmd = device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
            if (!cmd) return false;
            const bool ok = cmd->readImagePixels(texture, 0, slice_index, rgba_out.data(), (uint32_t)rgba_out.size());
            device->destroyCommandBuffer(cmd);
            return ok;
        }

        bool writePcm16WavFile(const std::string &path,
                               const int16_t *interleaved_samples,
                               size_t frame_count,
                               uint32_t channels,
                               uint32_t sample_rate,
                               std::string *error)
        {
            if (channels == 0 || channels > 2 || sample_rate == 0)
            {
                if (error) *error = "Invalid WAV channel count or sample rate";
                return false;
            }
            const uint32_t bytes_per_sample = 2;
            const uint32_t block_align = channels * bytes_per_sample;
            const uint32_t byte_rate = sample_rate * block_align;
            const uint64_t data_bytes64 = (uint64_t)frame_count * block_align;
            if (data_bytes64 > 0x7FFFFFFFull)
            {
                if (error) *error = "WAV payload exceeds 2 GiB limit";
                return false;
            }
            const uint32_t data_bytes = (uint32_t)data_bytes64;
            const uint32_t riff_size = 36u + data_bytes;

            std::vector<uint8_t> out;
            out.reserve(44u + data_bytes);
            appendBytes(out, "RIFF", 4);
            appendU32LE(out, riff_size);
            appendBytes(out, "WAVE", 4);

            appendBytes(out, "fmt ", 4);
            appendU32LE(out, 16u);
            appendU16LE(out, 1u); // PCM
            appendU16LE(out, (uint16_t)channels);
            appendU32LE(out, sample_rate);
            appendU32LE(out, byte_rate);
            appendU16LE(out, (uint16_t)block_align);
            appendU16LE(out, 16u);

            appendBytes(out, "data", 4);
            appendU32LE(out, data_bytes);
            if (data_bytes > 0 && interleaved_samples)
                appendBytes(out, interleaved_samples, data_bytes);

            if (!ResourceIO::writeFile(path, out.data(), out.size()))
            {
                if (error) *error = "Cannot write WAV file: " + path;
                return false;
            }
            return true;
        }

    } // namespace Assets
} // namespace Genesis
