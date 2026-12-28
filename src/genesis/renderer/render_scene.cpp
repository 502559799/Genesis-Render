/*
 * Genesis Render - render scene implementation
 */
#include "resource/ktx2.hpp"
#include "renderer/render_scene.hpp"
#include "resource/procedural_mesh.hpp"
#include "renderer/virtual_texture.hpp"
#include "rhi/rhi_raytracing.hpp"
#include "renderer/frame_resources.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Render
    {
        //==================================================================
        // CameraState
        //==================================================================
        void CameraState::updateFromTransform(const Math::Mat4 &world_matrix)
        {
            Math::Transform t = Math::Transform::fromMatrix(world_matrix);
            position = t.position;
            rotation = t.rotation.normalized();
        }

        void CameraState::lookAt(const Math::Vec3 &eye, const Math::Vec3 &target, const Math::Vec3 &world_up)
        {
            position = eye;
            Math::Vec3 dir = target - eye;
            if (Math::lengthSquared(dir) < 1e-10f) dir = Math::Vec3(0, 0, -1);
            rotation = Math::Quat::lookRotation(Math::normalize(dir), world_up);
        }

        void CameraState::update()
        {
            Math::Mat4 cam_world = Math::Mat4::compose(position, rotation, Math::Vec3(1.0f));
            forward = Math::normalize(-cam_world.zAxis());
            up = Math::normalize(cam_world.yAxis());
            right = Math::normalize(cam_world.xAxis());
            view = cam_world.inversed();

            if (orthographic)
            {
                float h = ortho_size * 0.5f;
                float w = h * aspect;
                projection = Math::Mat4::ortho(-w, w, -h, h, near_plane, far_plane, depth_zero_to_one);
            }
            else
            {
                projection = Math::Mat4::perspective(Math::toRadians(fov_degrees), aspect, near_plane, far_plane,
                                                     depth_zero_to_one);
            }
            view_projection = projection * view;
            inv_view_projection = view_projection.inversed();
            inv_view = cam_world;
        }

        Math::Ray CameraState::screenRay(float pixel_x, float pixel_y, float viewport_w, float viewport_h) const
        {
            Math::Ray ray;
            if (viewport_w <= 0.0f || viewport_h <= 0.0f) return ray;
            float ndc_x = Math::clampf(2.0f * (pixel_x / viewport_w) - 1.0f, -1.0f, 1.0f);
            // Screen y grows downwards, NDC y upwards.
            float ndc_y = Math::clampf(1.0f - 2.0f * (pixel_y / viewport_h), -1.0f, 1.0f);
            float near_z = depth_zero_to_one ? 0.0f : -1.0f;

            Math::Vec4 p_near = inv_view_projection * Math::Vec4(ndc_x, ndc_y, near_z, 1.0f);
            Math::Vec4 p_far = inv_view_projection * Math::Vec4(ndc_x, ndc_y, 1.0f, 1.0f);
            if (std::fabs(p_near.w) < 1e-6f || std::fabs(p_far.w) < 1e-6f) return ray;

            Math::Vec3 a = p_near.xyz() / p_near.w;
            Math::Vec3 b = p_far.xyz() / p_far.w;
            ray.origin = a;
            ray.direction = Math::normalize(b - a);
            return ray;
        }

        //==================================================================
        // TextureCache
        //==================================================================
        namespace
        {
            struct MipRequest
            {
                RHI::RHITexture *texture;
            };

            void recordMipGeneration(RHI::RHICommandBuffer *cb, void *user)
            {
                MipRequest *req = reinterpret_cast<MipRequest *>(user);
                cb->generateMipmaps(req->texture);
            }

            uint32_t mipLevelsFor(uint32_t w, uint32_t h)
            {
                uint32_t levels = 1;
                while (w > 1 || h > 1)
                {
                    w = std::max(1u, w / 2);
                    h = std::max(1u, h / 2);
                    ++levels;
                }
                return levels;
            }
        } // namespace

        TextureCache::TextureCache(RHI::RHIDevice *device) : device_(device) {}

        TextureCache::~TextureCache()
        {
            clear();
            for (auto &kv : samplers_)
                if (kv.second) device_->destroySampler(kv.second);
            samplers_.clear();
        }

        void TextureCache::clear()
        {
            for (auto &kv : cache_)
                if (kv.second.texture) device_->destroyTexture(kv.second.texture);
            cache_.clear();
            bytes_by_key_.clear();
            resident_bytes_ = 0;
            last_used_by_key_.clear();
            path_lookup_.clear();
            embedded_sources_.clear();
            white_ = black_ = normal_ = grey_ = black_cube_ = GpuTexture();
        }

        std::vector<RHI::RHITexture *> TextureCache::invalidatePath(const std::string &path)
        {
            std::vector<RHI::RHITexture *> retired;
            if (path.empty()) return retired;

            const std::string canon = ResourceIO::canonicalPathIdentity(path);
            for (auto it = path_lookup_.begin(); it != path_lookup_.end();)
            {
                const size_t sep = it->first.rfind('|');
                const std::string entry_path = (sep == std::string::npos) ? it->first : it->first.substr(0, sep);
                if (entry_path == canon || ResourceIO::samePhysicalFile(entry_path, path))
                    it = path_lookup_.erase(it);
                else
                    ++it;
            }

            for (auto it = cache_.begin(); it != cache_.end();)
            {
                if (it->first.rfind("__default", 0) == 0)
                {
                    ++it;
                    continue;
                }
                const std::string &src = it->second.key;
                if (!src.empty() && src.rfind("embedded:", 0) != 0 && ResourceIO::samePhysicalFile(src, path))
                {
                    if (it->second.texture &&
                        std::find(retired.begin(), retired.end(), it->second.texture) == retired.end())
                    {
                        retired.push_back(it->second.texture);
                    }
                    forgetBytes(it->first);
                    last_used_by_key_.erase(it->first);
                    it = cache_.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            return retired;
        }

        std::vector<GpuTexture> TextureCache::list() const
        {
            std::vector<GpuTexture> out;
            for (const auto &kv : cache_)
                if (kv.first.rfind("__default", 0) != 0) out.push_back(kv.second);
            std::sort(out.begin(), out.end(), [](const GpuTexture &a, const GpuTexture &b) { return a.key < b.key; });
            return out;
        }

        RHI::RHISampler *TextureCache::samplerFor(bool mipmap, RHI::AddressMode address, RHI::FilterMode filter)
        {
            char key[64];
            std::snprintf(key, sizeof(key), "%d|%d|%d", (int)mipmap, (int)address, (int)filter);
            auto it = samplers_.find(key);
            if (it != samplers_.end()) return it->second;

            RHI::SamplerDesc desc;
            desc.min_filter = filter;
            desc.mag_filter = filter;
            desc.mipmap_mode = mipmap ? (filter == RHI::FilterMode::Nearest ? RHI::MipmapMode::Nearest : RHI::MipmapMode::Linear)
                                      : RHI::MipmapMode::Nearest;
            desc.address_u = desc.address_v = desc.address_w = address;
            desc.max_anisotropy = (mipmap && filter == RHI::FilterMode::Linear) ? 8.0f : 1.0f;
            desc.min_lod = 0.0f;
            desc.max_lod = mipmap ? 14.0f : 0.0f;
            desc.name = key;
            RHI::RHISampler *sampler = device_->createSampler(desc);
            samplers_[key] = sampler;
            return sampler;
        }

        GpuTexture TextureCache::createFromImage(const ImageData &image, const std::string &source_key, bool srgb, bool mipmap)
        {
            const bool eff_srgb = (!image.is_hdr && image.color_space_override >= 0) ? (image.color_space_override != 0) : srgb;
            const bool eff_mipmap = (image.mipmap_override >= 0) ? (image.mipmap_override != 0) : mipmap;
            const RHI::FilterMode eff_filter = (image.filter_mode == 1) ? RHI::FilterMode::Nearest : RHI::FilterMode::Linear;
            RHI::AddressMode eff_address = RHI::AddressMode::Repeat;
            if (image.wrap_mode == 1) eff_address = RHI::AddressMode::ClampToEdge;
            else if (image.wrap_mode == 2) eff_address = RHI::AddressMode::MirroredRepeat;

            char suffix[64];
            std::snprintf(suffix, sizeof(suffix), "%s%s:f%u:w%u",
                          eff_srgb ? ":srgb" : ":linear",
                          eff_mipmap ? ":mips" : ":single",
                          (unsigned)image.filter_mode,
                          (unsigned)image.wrap_mode);
            const std::string key = source_key + suffix;
            auto it = cache_.find(key);
            if (it != cache_.end())
            {
                last_used_by_key_[key] = current_frame_;
                GpuTexture ret = it->second;
                ret.key = source_key;
                return ret;
            }

            GpuTexture out;
            // Public source identity is used by Material::setTexture to detect
            // fallback textures; color space belongs only to the cache key.
            out.key = source_key;
            out.width = image.width;
            out.height = image.height;
            out.srgb = eff_srgb;

            RHI::TextureDesc desc;
            desc.type = RHI::TextureType::Tex2D;
            desc.format = eff_srgb ? RHI::PixelFormat::RGBA8_SRGB : RHI::PixelFormat::RGBA8_UNORM;
            desc.width = std::max(1u, image.width);
            desc.height = std::max(1u, image.height);
            desc.mip_levels = eff_mipmap ? mipLevelsFor(image.width, image.height) : 1;
            desc.generate_mipmaps = eff_mipmap && desc.mip_levels > 1;
            desc.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst |
                         (uint32_t)RHI::TextureUsageFlagBits::TransferSrc;
            desc.name = key;
            out.texture = device_->createTexture(desc);
            if (!out.texture)
            {
                GEN_LOG_ERROR("[TextureCache] failed to create texture '%s'", key.c_str());
                return white();
            }

            std::vector<uint8_t> rgba = image.asRGBA8();
            out.alpha_hull = TextureAlphaHull::analyzeRGBA8(rgba.data(), image.width, image.height);
            device_->writeTexture(out.texture, rgba.data(), rgba.size(), image.width, image.height, 0, 0, 1);
            if (desc.generate_mipmaps)
            {
                MipRequest req{out.texture};
                device_->submitImmediate(recordMipGeneration, &req);
            }
            out.sampler = samplerFor(eff_mipmap, eff_address, eff_filter);
            cache_[key] = out;
            trackBytes(key, RHI::textureMipBytes(desc.format, desc.width, desc.height, desc.mip_levels));
            last_used_by_key_[key] = current_frame_;
            return out;
        }

        GpuTexture TextureCache::acquireColorLut(const std::string &path)
        {
            if (path.empty()) return {};
            // LUT bytes are data. Never use an imported sRGB view or generate
            // mipmaps that would interpolate between adjacent blue slices.
            const std::string lookup = path + "|lut";
            auto found = path_lookup_.find(lookup);
            if (found != path_lookup_.end())
            {
                if (found->second.empty()) return {}; // retry on asset invalidation
                auto it = cache_.find(found->second);
                if (it != cache_.end())
                {
                    last_used_by_key_[it->first] = current_frame_;
                    return it->second;
                }
            }
            auto image = ResourceIO::loadImage(path);
            if (image && !image->is_hdr && image->height >= 2 && image->height <= 64 &&
                image->width == image->height * image->height)
            {
                auto data = *image;
                data.color_space_override = 0;
                data.mipmap_override = 0;
                const auto texture = createFromImage(data, path, false, false);
                if (texture.valid() && texture.key == path)
                {
                    for (const auto &entry : cache_)
                        if (entry.second.texture == texture.texture) { path_lookup_[lookup] = entry.first; break; }
                    return texture;
                }
            }
            path_lookup_[lookup] = {};
            return {};
        }

        GpuTexture TextureCache::acquirePath(const std::string &path, bool srgb)
        {
            TextureRef ref;
            ref.path = path;
            ref.srgb = srgb;
            ref.valid = !path.empty();
            return acquire(ref, srgb, "white");
        }

        GpuTexture TextureCache::acquire(const TextureRef &ref, bool srgb, const std::string &fallback_key)
        {
            auto fallback = [&]() -> GpuTexture
            {
                if (fallback_key == "black") return black();
                if (fallback_key == "normal") return flatNormal();
                if (fallback_key == "grey") return grey();
                return white();
            };
            if (!ref.valid) return fallback();

            std::string key;
            std::string lookup_key;
            std::shared_ptr<ImageData> image = ref.embedded;
            if (!ref.path.empty())
            {
                key = ref.path;
                const std::string canon = ResourceIO::canonicalPathIdentity(ref.path);
                lookup_key = canon + (srgb ? "|1" : "|0");
                auto lit = path_lookup_.find(lookup_key);
                if (lit != path_lookup_.end())
                {
                    auto cit = cache_.find(lit->second);
                    if (cit != cache_.end())
                    {
                        last_used_by_key_[lit->second] = current_frame_;
                        GpuTexture ret = cit->second;
                        ret.key = ref.path;
                        return ret;
                    }
                }
                if (!image && ResourceIO::pathExtension(ref.path) == "gvt")
                {
                    GpuTexture texture;
                    if (!srgb || !openVirtualTexture(ref.path, *device_, texture)) return fallback();
                    texture.sampler = samplerFor(false, RHI::AddressMode::ClampToEdge);
                    const auto id = lookup_key + "|gvt";
                    cache_[id] = texture;
                    path_lookup_[lookup_key] = id;
                    last_used_by_key_[id] = current_frame_;
                    trackBytes(id, uint64_t(texture.width) * texture.height * 4);
                    return texture;
                }
            }
            if (ref.ktx2 || (!image && ResourceIO::pathExtension(ref.path) == "ktx2"))
            {
                const bool embedded = bool(ref.ktx2);
                if (embedded)
                {
                    char buf[80];
                    std::snprintf(buf, sizeof(buf), "embedded:ktx2:%p:%s", (const void *)ref.ktx2.get(),
                                  srgb ? "srgb" : "linear");
                    key = buf;
                }
                const auto id = embedded ? key : lookup_key + "|ktx2";
                if (auto it = cache_.find(id); it != cache_.end())
                {
                    last_used_by_key_[id] = current_frame_;
                    return it->second;
                }
                Ktx2::Bytes file;
                Ktx2::Texture prepared;
                std::string error;
                GpuTexture texture;
                if (!embedded && !ResourceIO::readFile(ref.path, file)) error = "cannot read file";
                else if (Ktx2::prepare(embedded ? *ref.ktx2 : file, device_->info(), srgb, prepared, error))
                    texture.texture = Ktx2::upload(*device_, prepared, key);
                if (!texture.texture)
                {
                    GEN_LOG_WARN("[TextureCache] KTX2 '%s': %s", key.c_str(), error.empty() ? "GPU upload failed" : error.c_str());
                    return fallback();
                }
                texture.key = key;
                texture.width = texture.texture->width();
                texture.height = texture.texture->height();
                const auto levels = texture.texture->mipLevels();
                texture.srgb = srgb;
                texture.ktx_codec = prepared.codec;
                texture.sampler = samplerFor(levels > 1, RHI::AddressMode::Repeat);
                if (embedded) embedded_sources_[key] = ref.ktx2;
                else path_lookup_[lookup_key] = id;
                cache_[id] = texture;
                last_used_by_key_[id] = current_frame_;
                trackBytes(id, RHI::textureMipBytes(prepared.format, texture.width, texture.height, levels));
                return texture;
            }
            if (!ref.path.empty())
            {
                if (!image) image = ResourceIO::loadImage(ref.path);
            }
            else if (image)
            {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "embedded:%p", (void *)image.get());
                key = image->name.empty() ? buf : (image->name + ":" + buf);
                char suffix[64];
                std::snprintf(suffix, sizeof(suffix), "%s:mips:f0:w0", srgb ? ":srgb" : ":linear");
                auto it = cache_.find(key + suffix);
                if (it != cache_.end())
                {
                    last_used_by_key_[key + suffix] = current_frame_;
                    return it->second;
                }
            }
            if (!image)
            {
                GEN_LOG_WARN("[TextureCache] cannot resolve texture '%s' - using %s", ref.describe().c_str(), fallback_key.c_str());
                return fallback();
            }
            GpuTexture texture = createFromImage(*image, key, srgb, true);
            if (!lookup_key.empty() && texture.valid() && texture.key == key)
            {
                // Find the concrete cache key stored by createFromImage
                for (const auto &kv : cache_)
                {
                    if (kv.second.texture == texture.texture)
                    {
                        path_lookup_[lookup_key] = kv.first;
                        break;
                    }
                }
            }
            if (ref.embedded) embedded_sources_[texture.key] = ref.embedded;
            return texture;
        }

        static GpuTexture makeSolid(TextureCache &cache, const char *key, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
        {
            ImageData img;
            img.width = img.height = 4;
            img.channels = 4;
            img.pixels.resize(64);
            for (size_t i = 0; i < 16; ++i)
            {
                img.pixels[i * 4 + 0] = r;
                img.pixels[i * 4 + 1] = g;
                img.pixels[i * 4 + 2] = b;
                img.pixels[i * 4 + 3] = a;
            }
            return cache.createFromImage(img, key, false, false);
        }

        const GpuTexture &TextureCache::white()
        {
            if (!white_.texture) white_ = makeSolid(*this, "__default_white", 255, 255, 255, 255);
            return white_;
        }

        const GpuTexture &TextureCache::black()
        {
            if (!black_.texture) black_ = makeSolid(*this, "__default_black", 0, 0, 0, 255);
            return black_;
        }

        const GpuTexture &TextureCache::flatNormal()
        {
            if (!normal_.texture) normal_ = makeSolid(*this, "__default_normal", 128, 128, 255, 255);
            return normal_;
        }

        const GpuTexture &TextureCache::grey()
        {
            // glTF metallic-roughness convention: G = roughness, B = metallic.
            if (!grey_.texture) grey_ = makeSolid(*this, "__default_grey", 255, 255, 255, 255);
            return grey_;
        }

        const GpuTexture &TextureCache::blackCube()
        {
            if (black_cube_.texture) return black_cube_;
            RHI::TextureDesc desc;
            desc.type = RHI::TextureType::TexCube;
            desc.format = RHI::PixelFormat::RGBA8_UNORM;
            desc.width = desc.height = 1;
            desc.mip_levels = 1;
            desc.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled | (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
            desc.name = "__default_black_cube";
            black_cube_.texture = device_->createTexture(desc);
            if (black_cube_.texture)
            {
                const uint8_t faces[6 * 4] = {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
                device_->writeTexture(black_cube_.texture, faces, sizeof(faces), 1, 1, 0, 0, 6);
            }
            black_cube_.sampler = samplerFor(false, RHI::AddressMode::ClampToEdge);
            black_cube_.key = desc.name;
            black_cube_.width = black_cube_.height = 1;
            cache_[desc.name] = black_cube_;
            trackBytes(desc.name, 6ull * 4ull);
            last_used_by_key_[desc.name] = current_frame_;
            return black_cube_;
        }

        // The frame loop checks this budget on every submission. Charge at
        // mutation time, including replacements, instead of walking every key.
        void TextureCache::trackBytes(const std::string &key, uint64_t bytes)
        {
            auto &previous = bytes_by_key_[key];
            resident_bytes_ = resident_bytes_ - previous + bytes;
            previous = bytes;
            peak_bytes_ = std::max(peak_bytes_, resident_bytes_);
        }

        void TextureCache::forgetBytes(const std::string &key)
        {
            auto it = bytes_by_key_.find(key);
            if (it == bytes_by_key_.end()) return;
            resident_bytes_ -= it->second;
            bytes_by_key_.erase(it);
        }

        void TextureCache::collectMemoryStats(Assets::MemoryCategoryStats &out_stats,
                                              const std::unordered_set<RHI::RHITexture *> *pinned,
                                              std::vector<Assets::ResidentResourceInfo> *out_items) const
        {
            out_stats.name = "GPU Textures";
            out_stats.used_bytes = 0;
            out_stats.item_count = 0;
            out_stats.peak_bytes = peak_bytes_;
            out_stats.evicted_items = evicted_items_;
            out_stats.evicted_bytes = evicted_bytes_;

            for (const auto &kv : cache_)
            {
                if (kv.first.rfind("__default", 0) == 0) continue;
                auto bit = bytes_by_key_.find(kv.first);
                const uint64_t b = (bit != bytes_by_key_.end()) ? bit->second : ((uint64_t)kv.second.width * kv.second.height * 4ull);
                out_stats.used_bytes += b;
                out_stats.item_count += 1;
                if (out_items)
                {
                    Assets::ResidentResourceInfo info;
                    info.key = kv.second.key.empty() ? kv.first : kv.second.key;
                    info.category = "GPU Texture";
                    info.bytes = b;
                    auto lit = last_used_by_key_.find(kv.first);
                    info.last_used = (lit != last_used_by_key_.end()) ? lit->second : 0;
                    info.pinned = pinned && kv.second.texture && (pinned->count(kv.second.texture) > 0);
                    out_items->push_back(std::move(info));
                }
            }
            if (out_stats.used_bytes > out_stats.peak_bytes) out_stats.peak_bytes = out_stats.used_bytes;
        }

        std::vector<RHI::RHITexture *> TextureCache::evictUnusedToBudget(
            uint64_t max_bytes,
            const std::unordered_set<RHI::RHITexture *> &pinned,
            uint64_t min_age_frames,
            Assets::EvictionResult *out_result)
        {
            std::vector<RHI::RHITexture *> retired;
            Assets::EvictionResult res;
            struct Cand { std::string key; RHI::RHITexture *tex; uint64_t bytes; uint64_t lru; };
            std::vector<Cand> cands;
            uint64_t total = 0;
            for (const auto &kv : cache_)
            {
                if (kv.first.rfind("__default", 0) == 0) continue;
                auto bit = bytes_by_key_.find(kv.first);
                const uint64_t b = (bit != bytes_by_key_.end()) ? bit->second : ((uint64_t)kv.second.width * kv.second.height * 4ull);
                total += b;
                if (kv.second.texture && pinned.count(kv.second.texture) > 0) continue;
                auto lit = last_used_by_key_.find(kv.first);
                const uint64_t lru = (lit != last_used_by_key_.end()) ? lit->second : 0;
                if (min_age_frames > 0 && current_frame_ >= lru && (current_frame_ - lru) < min_age_frames) continue;
                cands.push_back({kv.first, kv.second.texture, b, lru});
            }
            if (total <= max_bytes)
            {
                if (out_result) *out_result = res;
                return retired;
            }
            std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.lru < b.lru; });
            for (const auto &c : cands)
            {
                if (total <= max_bytes) break;
                for (auto pit = path_lookup_.begin(); pit != path_lookup_.end();)
                {
                    if (pit->second == c.key) pit = path_lookup_.erase(pit);
                    else ++pit;
                }
                auto cit = cache_.find(c.key);
                if (cit != cache_.end())
                {
                    embedded_sources_.erase(cit->second.key);
                    cache_.erase(cit);
                }
                forgetBytes(c.key);
                last_used_by_key_.erase(c.key);
                if (c.tex && std::find(retired.begin(), retired.end(), c.tex) == retired.end())
                    retired.push_back(c.tex);
                total = (total > c.bytes) ? (total - c.bytes) : 0;
                res.evicted_items += 1;
                res.evicted_bytes += c.bytes;
                evicted_items_ += 1;
                evicted_bytes_ += c.bytes;
            }
            if (out_result) *out_result = res;
            return retired;
        }

        //==================================================================
        // RenderScene
        //==================================================================
        RenderScene::RenderScene(RHI::RHIDevice *device, RHI::RHIResourceLayout *mesh_layout, FrameAllocator *frames)
            : device_(device), mesh_layout_(mesh_layout), frames_(frames), texture_cache_(device)
        {
        }

        RenderScene::~RenderScene()
        {
            releaseAll();
        }

        void RenderScene::releaseAll()
        {
            for (auto &m : meshes_)
            {
                if (m->blas && m->blas_owner) m->blas_owner->DestroyAccelerationStructure(m->blas);
                m->blas = nullptr;
                m->blas_owner = nullptr;
            }
            for (auto &m : materials_)
            {
                if (m->descriptor_set) device_->destroyDescriptorSet(m->descriptor_set);
                m->descriptor_set = nullptr;
                m->owner = nullptr;
                m->bound_revision = 0;
            }
            materials_.clear();
            material_scope_begin_ = 0;
            for (auto &m : meshes_)
            {
                if (m->vertex_buffer) device_->destroyBuffer(m->vertex_buffer);
                if (m->animated_vertex_buffer && m->animated_vertex_buffer != m->vertex_buffer)
                    device_->destroyBuffer(m->animated_vertex_buffer);
                if (m->index_buffer) device_->destroyBuffer(m->index_buffer);
            }
            meshes_.clear();
            particle_cube_ = UINT32_MAX;
            default_material_index_ = -1;
            texture_cache_.clear();
        }

        GpuMesh *RenderScene::particleCube()
        {
            if (particle_cube_ == UINT32_MAX)
                particle_cube_ = uploadMesh(Procedural::makeBox(), "particles.cube");
            return mesh(particle_cube_);
        }

        uint32_t RenderScene::uploadMesh(const MeshData &mesh, const std::string &name)
        {
            auto gpu = std::make_unique<GpuMesh>();
            gpu->name = name.empty() ? mesh.name : name;
            gpu->vertex_count = (uint32_t)mesh.vertices.size();
            gpu->index_count = (uint32_t)mesh.indices.size();
            gpu->bounds = mesh.bounds;
            gpu->material_index = mesh.material_index;

            RHI::BufferDesc vbd;
            vbd.size = (uint64_t)mesh.vertices.size() * sizeof(Vertex);
            // Storage is required so compute kernels can animate the stream.
            vbd.usage = (uint32_t)RHI::BufferUsageFlagBits::Vertex |
                        (uint32_t)RHI::BufferUsageFlagBits::Storage |
                        (uint32_t)RHI::BufferUsageFlagBits::AccelerationStructureInput |
                        (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            vbd.memory_usage = RHI::MemoryUsage::GpuOnly;
            vbd.initial_data = mesh.vertices.data();
            vbd.initial_data_size = vbd.size;
            vbd.name = gpu->name + ".vb";
            gpu->vertex_buffer = device_->createBuffer(vbd);

            const bool use_32bit = gpu->vertex_count > 65535u;
            gpu->index_type = use_32bit ? RHI::IndexType::UInt32 : RHI::IndexType::UInt16;
            std::vector<uint16_t> indices16;
            const void *index_data = mesh.indices.data();
            uint64_t index_bytes = (uint64_t)mesh.indices.size() * 4;
            if (!use_32bit)
            {
                indices16.resize((mesh.indices.size() + 1) & ~size_t(1));
                for (size_t i = 0; i < mesh.indices.size(); ++i) indices16[i] = (uint16_t)mesh.indices[i];
                index_data = indices16.data();
                index_bytes = (uint64_t)indices16.size() * 2; // final word is readable by packed-index shaders
            }
            RHI::BufferDesc ibd;
            ibd.size = std::max<uint64_t>(index_bytes, 4);
            ibd.usage = (uint32_t)RHI::BufferUsageFlagBits::Index |
                        (uint32_t)RHI::BufferUsageFlagBits::Storage |
                        (uint32_t)RHI::BufferUsageFlagBits::AccelerationStructureInput |
                        (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
            ibd.memory_usage = RHI::MemoryUsage::GpuOnly;
            ibd.initial_data = index_data;
            ibd.initial_data_size = index_bytes;
            ibd.name = gpu->name + ".ib";
            gpu->index_buffer = device_->createBuffer(ibd);

            if (!gpu->vertex_buffer || !gpu->index_buffer)
            {
                if (gpu->vertex_buffer) device_->destroyBuffer(gpu->vertex_buffer);
                if (gpu->index_buffer) device_->destroyBuffer(gpu->index_buffer);
                GEN_LOG_ERROR("[RenderScene] failed to upload mesh '%s'", gpu->name.c_str());
                return 0xFFFFFFFFu;
            }
            meshes_.push_back(std::move(gpu));
            return (uint32_t)meshes_.size() - 1;
        }

        uint32_t RenderScene::uploadHybridMesh(const MeshData &mesh, const std::string &name)
        {
            if (mesh.vertices.empty() || mesh.indices.empty() || mesh.indices.size() % 3 ||
                std::any_of(mesh.indices.begin(), mesh.indices.end(), [&](auto i){ return i >= mesh.vertices.size(); }))
                return UINT32_MAX;
            const uint32_t index = uploadMesh(mesh, name);
            if (index == 0xFFFFFFFFu) return index;
            meshes_[index]->hybrid_cpu_mesh = std::make_shared<MeshData>(mesh);
            return index;
        }

        bool RenderScene::buildHybridBLAS(uint32_t mesh_index, bool portable)
        {
            RHI::IRHIRayTracing *rt = device_ ? (portable ? device_->portableRayTracing() : device_->rayTracing()) : nullptr;
            if (!rt || mesh_index >= meshes_.size()) return false;
            GpuMesh *mesh = meshes_[mesh_index].get();
            if (!mesh || !mesh->hybrid_cpu_mesh || !mesh->vertex_buffer || !mesh->index_buffer) return false;
            if (mesh->blas) return mesh->blas_owner == rt && mesh->blas->ready();

            RHI::AccelerationStructureDesc desc;
            desc.type = RHI::AccelerationStructureType::BottomLevel;
            desc.flags = (uint32_t)RHI::AccelerationStructureBuildFlagBits::AllowUpdate |
                         (uint32_t)RHI::AccelerationStructureBuildFlagBits::AllowCompaction |
                         (uint32_t)RHI::AccelerationStructureBuildFlagBits::PreferFastTrace;
            desc.name = mesh->name + ".blas";
            desc.vertex_buffer = mesh->vertex_buffer;
            desc.vertex_stride = sizeof(Vertex);
            desc.vertex_count = mesh->vertex_count;
            desc.index_buffer = mesh->index_buffer;
            desc.index_count = mesh->index_count;
            desc.index_type = mesh->index_type;
            desc.cpu_positions = mesh->hybrid_cpu_mesh->vertices.data();
            desc.cpu_indices = mesh->hybrid_cpu_mesh->indices.data();
            mesh->blas = rt->CreateAccelerationStructure(desc);
            if (!mesh->blas)
            {
                GEN_LOG_ERROR("[Hybrid] BLAS creation failed for '%s': %s", mesh->name.c_str(), rt->lastError());
                return false;
            }
            mesh->blas_owner = rt;
            if (!rt->BuildAccelStructure(nullptr, mesh->blas))
            {
                GEN_LOG_ERROR("[Hybrid] BLAS build failed for '%s': %s", mesh->name.c_str(), rt->lastError());
                rt->DestroyAccelerationStructure(mesh->blas);
                mesh->blas = nullptr;
                mesh->blas_owner = nullptr;
                return false;
            }
            return true;
        }

        int32_t RenderScene::addMaterial(const MaterialPtr &material)
        {
            if (!material) return -1;
            if (material->owner == this && material->index >= 0) return material->index;
            material->owner = this;
            material->index = (int32_t)materials_.size();
            materials_.push_back(material);
            return material->index;
        }

        MaterialPtr RenderScene::createMaterial(const std::string &name)
        {
            MaterialPtr m = std::make_shared<Material>(name);
            addMaterial(m);
            return m;
        }

        MaterialPtr RenderScene::cloneMaterial(const Material &source, const std::string &new_name)
        {
            MaterialPtr m = std::make_shared<Material>(new_name);
            addMaterial(m);
            m->copyFrom(source);
            return m;
        }

        MaterialPtr RenderScene::findMaterial(const std::string &name) const
        {
            for (size_t i = material_scope_begin_; i < materials_.size(); ++i)
                if (materials_[i]->name == name) return materials_[i];
            // Cached models may still refer to a material created before the scope.
            for (size_t i = material_scope_begin_; i > 0; --i)
                if (materials_[i - 1]->name == name) return materials_[i - 1];
            return nullptr;
        }

        int32_t RenderScene::createMaterial(const MaterialData &data)
        {
            MaterialPtr m = std::make_shared<Material>(data.name);
            addMaterial(m);
            // glTF stores base colour / emissive factors in linear space.
            m->base_color = data.base_color_factor;
            m->emissive = Math::Color(data.emissive_factor.r, data.emissive_factor.g, data.emissive_factor.b, 1.0f);
            m->emissive_strength = data.emissive_strength;
            if (data.unlit) m->shading = MaterialShading::Unlit;
            if (std::max({data.sheen_color.r, data.sheen_color.g, data.sheen_color.b}) > 0.f)
            {
                m->sheen_color = data.sheen_color;
                m->sheen_roughness = data.sheen_roughness;
                m->sheen = 1.f;
            }
            m->attenuation_color = data.attenuation_color;
            m->attenuation_distance = data.attenuation_distance;
            m->coat_normal_scale = data.coat_normal_scale;
            m->extension_uv1 = data.extension_uv1;
            m->metallic = data.metallic_factor;
            m->roughness = data.roughness_factor;
            m->clearcoat = data.clearcoat;
            m->clearcoat_roughness = data.clearcoat_roughness;
            m->transmission = data.transmission;
            m->ior = data.ior;
            m->anisotropy = data.anisotropy;
            m->anisotropy_rotation = data.anisotropy_rotation;
            m->transmission_thickness = data.transmission_thickness;
            m->normal_scale = data.normal_scale;
            m->occlusion_strength = data.occlusion_strength;
            m->alpha_cutoff = data.alpha_cutoff;
            m->double_sided = data.double_sided;
            m->blend = data.alpha_mode == MaterialData::AlphaMode::Blend  ? MaterialBlend::Transparent
                       : data.alpha_mode == MaterialData::AlphaMode::Mask ? MaterialBlend::Masked
                                                                          : MaterialBlend::Opaque;

            auto assign = [&](TextureSlot slot, const TextureRef &ref, bool srgb)
            {
                if (!ref.valid || (slot != TextureSlot::BaseColor && ResourceIO::pathExtension(ref.path) == "gvt")) return;
                GpuTexture tex = texture_cache_.acquire(ref, srgb, "white");
                Material::Slot &s = m->slots[(size_t)slot];
                s.texture = tex;
                s.source = ref.path.empty() ? tex.key : ref.path;
                s.enabled = true;
            };
            assign(TextureSlot::BaseColor, data.base_color, true);
            assign(TextureSlot::MetallicRoughness, data.metallic_roughness, false);
            assign(TextureSlot::Normal, data.normal, false);
            assign(TextureSlot::Occlusion, data.occlusion, false);
            assign(TextureSlot::Emissive, data.emissive, true);
            assign(TextureSlot::Surface, data.surface_map, false);
            assign(TextureSlot::Sheen, data.sheen_map, true);
            assign(TextureSlot::CoatNormal, data.coat_normal, false);
            assign(TextureSlot::Anisotropy, data.anisotropy_map, false);
            ++m->texture_revision;
            return m->index;
        }

        Material *RenderScene::defaultMaterial()
        {
            if (default_material_index_ >= 0) return materials_[(size_t)default_material_index_].get();
            MaterialPtr m = createMaterial("__default_material");
            m->base_color = Math::Color(0.8f, 0.8f, 0.8f, 1.0f);
            m->metallic = 0.0f;
            m->roughness = 0.6f;
            default_material_index_ = m->index;
            return m.get();
        }

        bool RenderScene::prepareMaterial(Material &m, const RenderTexturePtr &background,
                                          RHI::RHIResourceLayout *transmission_layout)
        {
            // Render textures may have been resized (new GPU objects).
            for (auto &slot : m.slots)
            {
                if (slot.render_texture && slot.render_texture->generation() != slot.rt_generation)
                {
                    slot.rt_generation = slot.render_texture->generation();
                    ++m.texture_revision;
                }
            }
            const bool physical = m.usesPhysicalLayout();
            const bool graph = m.usesGraph();
            if (m.descriptor_set && m.bound_revision == m.texture_revision && m.has_physical_binding == physical && m.has_graph_binding == graph &&
                m.has_background_binding == bool(background) &&
                (!background || (m.background_generation == background->generation() &&
                                 m.bound_background.lock() == background))) return true;
            if ((physical || background) && !transmission_layout) return false;
            if (!mesh_layout_ || !frames_ || !frames_->uniformBuffer()) return false;
            // Re-acquire any slot whose cached texture was previously evicted under budget pressure.
            for (size_t i = 0; i < (size_t)TextureSlot::Count; ++i)
            {
                Material::Slot &slot = m.slots[i];
                if (slot.enabled && !slot.render_texture && !slot.texture.valid() &&
                    !slot.source.empty() && slot.source.rfind("rt:", 0) != 0 && slot.source.rfind("embedded:", 0) != 0)
                {
                    const bool srgb = (i == (size_t)TextureSlot::BaseColor || i == (size_t)TextureSlot::Emissive || i == (size_t)TextureSlot::Sheen);
                    slot.texture = texture_cache_.acquirePath(slot.source, srgb);
                }
            }

            RHI::RHIDescriptorSet *set = device_->createDescriptorSet((physical || background) ? transmission_layout : mesh_layout_, 1);
            if (!set) return false;

            auto pick = [&](TextureSlot slot, const GpuTexture &fallback, RHI::RHITexture *&tex, RHI::RHISampler *&samp)
            {
                const Material::Slot &s = m.slots[(size_t)slot];
                tex = fallback.texture;
                samp = fallback.sampler;
                if (!s.enabled) return;
                if (s.render_texture && s.render_texture->valid())
                {
                    tex = s.render_texture->color();
                    samp = s.render_texture->sampler();
                }
                else if (s.texture.valid())
                {
                    tex = s.texture.texture;
                    samp = s.texture.sampler;
                }
            };

            RHI::DescriptorBufferInfo ubo{frames_->uniformBuffer(), 0,
                graph ? sizeof(GraphMaterialUBO) : physical ? sizeof(PhysicalMaterialUBO) : sizeof(MaterialUBO)};
            RHI::DescriptorImageInfo images[size_t(TextureSlot::Count)];
            const GpuTexture *fallbacks[5] = {&texture_cache_.white(), &texture_cache_.grey(), &texture_cache_.flatNormal(),
                                              &texture_cache_.white(), &texture_cache_.black()};
            for (uint32_t i = 0; i < 5; ++i)
            {
                RHI::RHITexture *tex = nullptr;
                RHI::RHISampler *samp = nullptr;
                pick((TextureSlot)i, *fallbacks[i], tex, samp);
                images[i] = RHI::DescriptorImageInfo{tex, samp, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
            }
            RHI::WriteDescriptorSet writes[2 + size_t(TextureSlot::Count)];
            writes[0] = RHI::WriteDescriptorSet{0, 0, 1, RHI::ResourceType::UniformBufferDynamic, &ubo, nullptr};
            for (uint32_t i = 0; i < 5; ++i)
                writes[i + 1] = RHI::WriteDescriptorSet{i + 1, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &images[i]};
            RHI::DescriptorImageInfo scene_color{};
            if (background || physical)
            {
                scene_color = {background ? background->color() : texture_cache_.black().texture,
                               background ? background->sampler() : texture_cache_.black().sampler,
                               RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
                writes[6] = {6, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &scene_color};
            }
            if (physical)
                for (uint32_t i = 5; i < uint32_t(TextureSlot::Count); ++i)
                {
                    RHI::RHITexture *tex = nullptr;
                    RHI::RHISampler *samp = nullptr;
                    pick(TextureSlot(i), texture_cache_.white(), tex, samp);
                    images[i] = {tex, samp, RHI::TextureLayout::ShaderReadOnlyOptimal, 0, 0, 1};
                    writes[i + 2] = {i + 2, 0, 1, RHI::ResourceType::CombinedImageSampler, nullptr, &images[i]};
                }
            set->write(writes, physical ? uint32_t(TextureSlot::Count) + 2 : background ? 7 : 6);
            if (m.has_graph_binding != graph || m.has_physical_binding != physical || (physical && bool(background) != m.has_background_binding))
                m.ubo_frame = ~0ull;
            m.has_graph_binding = graph;
            m.has_physical_binding = physical;
            m.bound_background = background;
            m.has_background_binding = bool(background);
            m.background_generation = background ? background->generation() : 0;

            if (m.descriptor_set) frames_->release(m.descriptor_set);
            m.descriptor_set = set;
            m.bound_revision = m.texture_revision;
            return true;
        }

        void RenderScene::setMaterialBaseColor(int32_t index, const Math::Color &color)
        {
            if (Material *m = material(index)) { m->base_color = color; m->touch(); }
        }

        void RenderScene::setMaterialPBR(int32_t index, float metallic, float roughness)
        {
            if (Material *m = material(index))
            {
                m->metallic = metallic;
                m->roughness = roughness;
                m->touch();
            }
        }

        void RenderScene::setMaterialEmissive(int32_t index, const Math::Color &color, float strength)
        {
            if (Material *m = material(index))
            {
                m->emissive = color;
                m->emissive_strength = strength;
                m->touch();
            }
        }

        size_t RenderScene::reloadImportedTexture(const std::string &path,
                                                  const std::function<void(RHI::RHITexture *)> &before_release)
        {
            if (path.empty()) return 0;
            std::vector<RHI::RHITexture *> retired = texture_cache_.invalidatePath(path);

            size_t updated_slots = 0;
            for (auto &m : materials_)
            {
                if (!m) continue;
                bool touched = false;
                for (uint32_t si = 0; si < (uint32_t)TextureSlot::Count; ++si)
                {
                    Material::Slot &slot = m->slots[si];
                    if (slot.render_texture || slot.source.empty() || slot.source.rfind("rt:", 0) == 0 ||
                        slot.source.rfind("embedded:", 0) == 0)
                    {
                        continue;
                    }
                    if (ResourceIO::samePhysicalFile(slot.source, path))
                    {
                        const bool is_colour = ((TextureSlot)si == TextureSlot::BaseColor ||
                                                (TextureSlot)si == TextureSlot::Emissive || (TextureSlot)si == TextureSlot::Sheen);
                        GpuTexture fresh = texture_cache_.acquirePath(slot.source, is_colour);
                        if (fresh.valid())
                        {
                            slot.texture = fresh;
                            touched = true;
                            ++updated_slots;
                        }
                    }
                }
                if (touched)
                {
                    ++m->texture_revision;
                    m->touch();
                }
            }

            for (RHI::RHITexture *tex : retired)
            {
                if (!tex) continue;
                if (before_release) before_release(tex);
                if (frames_)
                    frames_->release(tex);
                else if (device_)
                    device_->destroyTexture(tex);
            }
            return updated_slots;
        }

        std::vector<uint32_t> RenderScene::uploadModel(const ModelData &model, const std::string &name_hint)
        {
            std::vector<uint32_t> mesh_indices;
            std::vector<int32_t> material_map(model.materials.size(), -1);
            for (size_t i = 0; i < model.materials.size(); ++i) material_map[i] = createMaterial(model.materials[i]);

            for (size_t i = 0; i < model.meshes.size(); ++i)
            {
                std::string name = model.meshes[i].name.empty()
                                       ? (name_hint.empty() ? model.name : name_hint) + "_mesh" + std::to_string(i)
                                       : model.meshes[i].name;
                uint32_t idx = uploadMesh(model.meshes[i], name);
                if (idx != 0xFFFFFFFFu)
                {
                    int32_t mi = model.meshes[i].material_index;
                    if (mi >= 0 && (size_t)mi < material_map.size() && material_map[mi] >= 0)
                        meshes_[idx]->material_index = material_map[mi];
                    else
                        meshes_[idx]->material_index = defaultMaterial()->index;
                }
                mesh_indices.push_back(idx);
            }
            return mesh_indices;
        }

        void RenderScene::collectMeshMemoryStats(Assets::MemoryCategoryStats &out_stats,
                                                 std::vector<Assets::ResidentResourceInfo> *out_items) const
        {
            out_stats.name = "GPU Meshes";
            out_stats.used_bytes = 0;
            out_stats.item_count = 0;
            out_stats.peak_bytes = mesh_peak_bytes_;
            for (const auto &m : meshes_)
            {
                if (!m) continue;
                uint64_t bytes = (uint64_t)m->vertex_count * sizeof(Vertex);
                bytes += (uint64_t)m->index_count * (m->index_type == RHI::IndexType::UInt32 ? 4ull : 2ull);
                if (m->animated_vertex_buffer && m->animated_vertex_buffer != m->vertex_buffer)
                    bytes += (uint64_t)m->vertex_count * sizeof(Vertex);
                if (m->blas) bytes += (uint64_t)m->index_count * 16ull;
                out_stats.used_bytes += bytes;
                out_stats.item_count += 1;
                if (out_items)
                {
                    Assets::ResidentResourceInfo info;
                    info.key = m->name.empty() ? "mesh" : m->name;
                    info.category = "GPU Mesh";
                    info.bytes = bytes;
                    info.pinned = true;
                    out_items->push_back(std::move(info));
                }
            }
            if (out_stats.used_bytes > mesh_peak_bytes_) mesh_peak_bytes_ = out_stats.used_bytes;
            out_stats.peak_bytes = mesh_peak_bytes_;
        }

        std::unordered_set<RHI::RHITexture *> RenderScene::pinnedTextures(uint64_t current_exec_serial) const
        {
            std::unordered_set<RHI::RHITexture *> pinned;
            for (size_t i = 0; i < materials_.size(); ++i)
            {
                const auto &m = materials_[i];
                if (!m) continue;
                const bool active_scope = (i >= material_scope_begin_);
                const bool recently_drawn = (m->ubo_frame != ~0ull && m->ubo_frame + 2 >= current_exec_serial);
                if (!active_scope && !recently_drawn) continue;
                for (const auto &slot : m->slots)
                    if (slot.enabled && slot.texture.texture) pinned.insert(slot.texture.texture);
            }
            return pinned;
        }

        Assets::EvictionResult RenderScene::evictUnusedTextures(
            uint64_t max_bytes,
            uint64_t current_exec_serial,
            uint64_t min_age_frames,
            const std::function<void(RHI::RHITexture *)> &before_release)
        {
            Assets::EvictionResult res;
            const auto pinned = pinnedTextures(current_exec_serial);
            const auto retired = texture_cache_.evictUnusedToBudget(max_bytes, pinned, min_age_frames, &res);
            if (retired.empty()) return res;

            std::unordered_set<RHI::RHITexture *> retired_set(retired.begin(), retired.end());
            for (size_t i = 0; i < materials_.size(); ++i)
            {
                auto &m = materials_[i];
                if (!m) continue;
                bool touched = false;
                for (auto &slot : m->slots)
                {
                    if (slot.texture.texture && retired_set.count(slot.texture.texture) > 0)
                    {
                        slot.texture = GpuTexture{};
                        touched = true;
                    }
                }
                if (touched)
                {
                    if (m->descriptor_set)
                    {
                        if (frames_) frames_->release(m->descriptor_set);
                        else if (device_) device_->destroyDescriptorSet(m->descriptor_set);
                        m->descriptor_set = nullptr;
                    }
                    m->bound_revision = 0;
                    ++m->texture_revision;
                }
            }

            for (RHI::RHITexture *tex : retired)
            {
                if (!tex) continue;
                if (before_release) before_release(tex);
                if (frames_) frames_->release(tex);
                else if (device_) device_->destroyTexture(tex);
            }
            return res;
        }

    } // namespace Render
} // namespace Genesis
