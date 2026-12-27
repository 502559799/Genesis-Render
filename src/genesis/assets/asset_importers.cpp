/*
 * Genesis Render - Asset Pipeline importers implementation
 */
#include "assets/asset_importers.hpp"

#include "audio/audio_stream.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "media/media_player.hpp"
#include "resource/asset_package.hpp"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imgui/imstb_truetype.h"
#undef STB_TRUETYPE_IMPLEMENTATION
#undef STBTT_STATIC

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <unordered_set>

namespace Genesis
{
    namespace Assets
    {
        namespace
        {
            constexpr float kPi = 3.14159265358979323846f;

            bool paramBool(const nlohmann::json &p, const char *key, bool def)
            {
                if (p.is_object() && p.contains(key))
                {
                    if (p[key].is_boolean()) return p[key].get<bool>();
                    if (p[key].is_number_integer()) return p[key].get<int>() != 0;
                }
                return def;
            }

            int paramInt(const nlohmann::json &p, const char *key, int def)
            {
                if (p.is_object() && p.contains(key) && p[key].is_number())
                    return (int)p[key].get<double>();
                return def;
            }

            double paramFloat(const nlohmann::json &p, const char *key, double def)
            {
                if (p.is_object() && p.contains(key) && p[key].is_number())
                    return p[key].get<double>();
                return def;
            }

            bool isDataUri(const std::string &uri)
            {
                return uri.rfind("data:", 0) == 0;
            }

            std::string trimWhitespace(const std::string &s)
            {
                size_t a = 0;
                while (a < s.size() && std::isspace((unsigned char)s[a])) ++a;
                size_t b = s.size();
                while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
                return s.substr(a, b - a);
            }

            void addDepIfValid(const std::string &candidate,
                               std::vector<std::string> &out,
                               std::unordered_set<std::string> &seen)
            {
                if (candidate.empty()) return;
                const std::string canon = ResourceIO::canonicalPathIdentity(candidate);
                if (canon.empty()) return;
                if (seen.insert(canon).second)
                    out.push_back(canon);
            }

            void collectJsonAssetPaths(const nlohmann::json &node,
                                       const std::string &base_dir,
                                       const std::string &asset_root,
                                       std::vector<std::string> &out,
                                       std::unordered_set<std::string> &seen)
            {
                if (node.is_string())
                {
                    const std::string val = node.get<std::string>();
                    if (val.empty() || val.size() > 512 || isDataUri(val) || val.rfind("rt:", 0) == 0) return;
                    const std::string ext = ResourceIO::pathExtension(val);
                    if (ext.empty()) return;

                    std::string stripped = val;
                    if (stripped.rfind("res://", 0) == 0) stripped = stripped.substr(6);

                    const std::string rel_base = ResourceIO::joinPath(base_dir, stripped);
                    if (ResourceIO::fileExists(rel_base))
                    {
                        addDepIfValid(rel_base, out, seen);
                        return;
                    }
                    if (!asset_root.empty())
                    {
                        const std::string rel_root = ResourceIO::joinPath(asset_root, stripped);
                        if (ResourceIO::fileExists(rel_root))
                        {
                            addDepIfValid(rel_root, out, seen);
                            return;
                        }
                    }
                    if (ResourceIO::fileExists(stripped))
                        addDepIfValid(stripped, out, seen);
                }
                else if (node.is_object())
                {
                    for (auto it = node.begin(); it != node.end(); ++it)
                        collectJsonAssetPaths(it.value(), base_dir, asset_root, out, seen);
                }
                else if (node.is_array())
                {
                    for (const auto &el : node)
                        collectJsonAssetPaths(el, base_dir, asset_root, out, seen);
                }
            }

            void resizeRgba8Bilinear(const uint8_t *src, uint32_t sw, uint32_t sh,
                                     std::vector<uint8_t> &dst, uint32_t dw, uint32_t dh)
            {
                dst.resize((size_t)dw * dh * 4);
                if (sw == dw && sh == dh)
                {
                    std::memcpy(dst.data(), src, dst.size());
                    return;
                }
                for (uint32_t y = 0; y < dh; ++y)
                {
                    const float fy = ((y + 0.5f) * (float)sh / (float)dh) - 0.5f;
                    const int y0 = std::clamp((int)std::floor(fy), 0, (int)sh - 1);
                    const int y1 = std::clamp(y0 + 1, 0, (int)sh - 1);
                    const float wy = fy - std::floor(fy);

                    for (uint32_t x = 0; x < dw; ++x)
                    {
                        const float fx = ((x + 0.5f) * (float)sw / (float)dw) - 0.5f;
                        const int x0 = std::clamp((int)std::floor(fx), 0, (int)sw - 1);
                        const int x1 = std::clamp(x0 + 1, 0, (int)sw - 1);
                        const float wx = fx - std::floor(fx);

                        const uint8_t *p00 = src + ((size_t)y0 * sw + x0) * 4;
                        const uint8_t *p10 = src + ((size_t)y0 * sw + x1) * 4;
                        const uint8_t *p01 = src + ((size_t)y1 * sw + x0) * 4;
                        const uint8_t *p11 = src + ((size_t)y1 * sw + x1) * 4;

                        uint8_t *out = dst.data() + ((size_t)y * dw + x) * 4;
                        for (int c = 0; c < 4; ++c)
                        {
                            const float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                            const float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                            const float val = top * (1.0f - wy) + bot * wy;
                            out[c] = (uint8_t)std::clamp((int)std::lround(val), 0, 255);
                        }
                    }
                }
            }

            void resizeHdrBilinear(const float *src, uint32_t sw, uint32_t sh,
                                   std::vector<float> &dst, uint32_t dw, uint32_t dh)
            {
                dst.resize((size_t)dw * dh * 4);
                if (sw == dw && sh == dh)
                {
                    std::memcpy(dst.data(), src, dst.size() * sizeof(float));
                    return;
                }
                for (uint32_t y = 0; y < dh; ++y)
                {
                    const float fy = ((y + 0.5f) * (float)sh / (float)dh) - 0.5f;
                    const int y0 = std::clamp((int)std::floor(fy), 0, (int)sh - 1);
                    const int y1 = std::clamp(y0 + 1, 0, (int)sh - 1);
                    const float wy = fy - std::floor(fy);

                    for (uint32_t x = 0; x < dw; ++x)
                    {
                        const float fx = ((x + 0.5f) * (float)sw / (float)dw) - 0.5f;
                        const int x0 = std::clamp((int)std::floor(fx), 0, (int)sw - 1);
                        const int x1 = std::clamp(x0 + 1, 0, (int)sw - 1);
                        const float wx = fx - std::floor(fx);

                        const float *p00 = src + ((size_t)y0 * sw + x0) * 4;
                        const float *p10 = src + ((size_t)y0 * sw + x1) * 4;
                        const float *p01 = src + ((size_t)y1 * sw + x0) * 4;
                        const float *p11 = src + ((size_t)y1 * sw + x1) * 4;

                        float *out = dst.data() + ((size_t)y * dw + x) * 4;
                        for (int c = 0; c < 4; ++c)
                        {
                            const float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                            const float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                            out[c] = top * (1.0f - wy) + bot * wy;
                        }
                    }
                }
            }

            void flipRgba8Y(uint8_t *rgba, uint32_t w, uint32_t h)
            {
                const size_t row_bytes = (size_t)w * 4;
                std::vector<uint8_t> tmp(row_bytes);
                for (uint32_t y = 0; y < h / 2; ++y)
                {
                    uint8_t *r0 = rgba + (size_t)y * row_bytes;
                    uint8_t *r1 = rgba + (size_t)(h - 1 - y) * row_bytes;
                    std::memcpy(tmp.data(), r0, row_bytes);
                    std::memcpy(r0, r1, row_bytes);
                    std::memcpy(r1, tmp.data(), row_bytes);
                }
            }

            void flipRgba8X(uint8_t *rgba, uint32_t w, uint32_t h)
            {
                for (uint32_t y = 0; y < h; ++y)
                {
                    uint8_t *row = rgba + (size_t)y * w * 4;
                    for (uint32_t x = 0; x < w / 2; ++x)
                    {
                        for (int c = 0; c < 4; ++c)
                            std::swap(row[x * 4 + c], row[(w - 1 - x) * 4 + c]);
                    }
                }
            }

            void computeScaledDimensions(uint32_t sw, uint32_t sh, int size_limit, uint32_t &dw, uint32_t &dh)
            {
                dw = sw;
                dh = sh;
                if (size_limit > 0)
                {
                    const uint32_t lim = (uint32_t)size_limit;
                    const uint32_t longest = std::max(sw, sh);
                    if (longest > lim)
                    {
                        const double scale = (double)lim / (double)longest;
                        dw = std::max(1u, (uint32_t)std::lround((double)sw * scale));
                        dh = std::max(1u, (uint32_t)std::lround((double)sh * scale));
                    }
                }
            }

            // Direction vector for OpenGL/Vulkan/Metal/WebGPU cubemap face `face` (0..5) and UV in [-1,1]
            Math::Vec3 cubemapDirection(uint32_t face, float u, float v)
            {
                switch (face)
                {
                case 0: return Math::normalize(Math::Vec3(1.0f, -v, -u));  // +X
                case 1: return Math::normalize(Math::Vec3(-1.0f, -v, u));  // -X
                case 2: return Math::normalize(Math::Vec3(u, 1.0f, v));    // +Y
                case 3: return Math::normalize(Math::Vec3(u, -1.0f, -v));  // -Y
                case 4: return Math::normalize(Math::Vec3(u, -v, 1.0f));   // +Z
                default: return Math::normalize(Math::Vec3(-u, -v, -1.0f));// -Z
                }
            }

            std::string artifactExtensionFor(ImportResourceType type)
            {
                if (isImageImportType(type)) return "gtex";
                if (isModelImportType(type)) return "gmdl.json";
                switch (type)
                {
                case ImportResourceType::AudioStream: return "gaud.wav";
                case ImportResourceType::VideoStream: return "gvid.json";
                case ImportResourceType::FontSDF: return "gfnt.json";
                case ImportResourceType::TextFile:
                case ImportResourceType::ScriptAsset:
                case ImportResourceType::ShaderSource: return "gtxt";
                case ImportResourceType::RawBytes: return "graw";
                case ImportResourceType::JsonScene:
                case ImportResourceType::MaterialAsset:
                case ImportResourceType::AudioBusLayout:
                case ImportResourceType::GaussianSplat:
                case ImportResourceType::AssetPackage: return "gmeta.json";
                case ImportResourceType::Keep:
                default: return "gkeep.json";
                }
            }
        } // namespace

        //======================================================================
        // Dependency Scanner (tracks .gltf -> .bin/images, .obj -> .mtl, JSON scenes)
        //======================================================================
        std::vector<std::string> scanAssetDependencies(const std::string &source_path,
                                                       const std::string &asset_root)
        {
            std::vector<std::string> deps;
            std::unordered_set<std::string> seen;
            const std::string ext = ResourceIO::pathExtension(source_path);
            const std::string dir = ResourceIO::pathDirectory(source_path);

            if (ext == "gltf")
            {
                std::string text;
                if (ResourceIO::readFileTextDirect(source_path, text))
                {
                    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
                    if (j.is_object())
                    {
                        auto scanUriArray = [&](const char *field)
                        {
                            if (!j.contains(field) || !j[field].is_array()) return;
                            for (const auto &item : j[field])
                            {
                                if (!item.is_object() || !item.contains("uri") || !item["uri"].is_string()) continue;
                                const std::string uri = item["uri"].get<std::string>();
                                if (uri.empty() || isDataUri(uri)) continue;
                                addDepIfValid(ResourceIO::joinPath(dir, uri), deps, seen);
                            }
                        };
                        scanUriArray("buffers");
                        scanUriArray("images");
                    }
                }
            }
            else if (ext == "obj")
            {
                std::string text;
                if (ResourceIO::readFileTextDirect(source_path, text))
                {
                    std::istringstream ss(text);
                    std::string line;
                    while (std::getline(ss, line))
                    {
                        std::string t = trimWhitespace(line);
                        if (t.rfind("mtllib ", 0) == 0)
                        {
                            const std::string mtl_rel = trimWhitespace(t.substr(7));
                            const std::string mtl_path = ResourceIO::joinPath(dir, mtl_rel);
                            addDepIfValid(mtl_path, deps, seen);

                            std::string mtl_text;
                            if (ResourceIO::fileExists(mtl_path) && ResourceIO::readFileTextDirect(mtl_path, mtl_text))
                            {
                                const std::string mtl_dir = ResourceIO::pathDirectory(mtl_path);
                                std::istringstream mss(mtl_text);
                                std::string mline;
                                while (std::getline(mss, mline))
                                {
                                    std::string mt = trimWhitespace(mline);
                                    if (mt.rfind("map_", 0) == 0 || mt.rfind("bump ", 0) == 0 || mt.rfind("norm ", 0) == 0)
                                    {
                                        const size_t sp = mt.find_last_of(" \t");
                                        if (sp != std::string::npos && sp + 1 < mt.size())
                                            addDepIfValid(ResourceIO::joinPath(mtl_dir, mt.substr(sp + 1)), deps, seen);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            else if (ext == "json")
            {
                std::string text;
                if (ResourceIO::readFileTextDirect(source_path, text))
                {
                    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
                    if (!j.is_discarded())
                        collectJsonAssetPaths(j, dir, asset_root, deps, seen);
                }
            }

            // Never record self as dependency
            const std::string self_canon = ResourceIO::canonicalPathIdentity(source_path);
            deps.erase(std::remove(deps.begin(), deps.end(), self_canon), deps.end());
            return deps;
        }

        //======================================================================
        // Text & Script Sanitization
        //======================================================================
        std::string transformImportedText(const std::string &raw_text, const nlohmann::json &params)
        {
            const bool strip_bom = paramBool(params, "strip_utf8_bom", true);
            const bool norm_lf = paramBool(params, "normalize_lf", true);
            const bool trim_tail = paramBool(params, "trim_trailing_whitespace", false);

            size_t start = 0;
            if (strip_bom && raw_text.size() >= 3 &&
                (unsigned char)raw_text[0] == 0xEF &&
                (unsigned char)raw_text[1] == 0xBB &&
                (unsigned char)raw_text[2] == 0xBF)
            {
                start = 3;
            }

            std::string step1;
            step1.reserve(raw_text.size() - start);
            for (size_t i = start; i < raw_text.size(); ++i)
            {
                const char c = raw_text[i];
                if (norm_lf && c == '\r')
                {
                    if (i + 1 < raw_text.size() && raw_text[i + 1] == '\n') continue;
                    step1.push_back('\n');
                }
                else
                {
                    step1.push_back(c);
                }
            }

            if (!trim_tail) return step1;

            std::string out;
            out.reserve(step1.size());
            size_t line_start = 0;
            while (line_start <= step1.size())
            {
                size_t nl = step1.find('\n', line_start);
                const bool has_nl = (nl != std::string::npos);
                size_t end = has_nl ? nl : step1.size();
                while (end > line_start && (step1[end - 1] == ' ' || step1[end - 1] == '\t'))
                    --end;
                out.append(step1, line_start, end - line_start);
                if (has_nl)
                {
                    out.push_back('\n');
                    line_start = nl + 1;
                }
                else
                {
                    break;
                }
            }
            return out;
        }

        //======================================================================
        // Image / Texture Family Importers (7 Resource Types)
        //======================================================================
        bool buildImportedGtex(const std::string &source_path,
                               ImportResourceType type,
                               const nlohmann::json &params,
                               GtexContainer &out_gtex,
                               nlohmann::json &out_metadata,
                               std::string *error)
        {
            std::shared_ptr<ImageData> src = ResourceIO::loadImageSource(source_path, true);
            if (!src || src->width == 0 || src->height == 0)
            {
                if (error) *error = "Failed to decode source image: " + source_path;
                return false;
            }

            out_gtex = GtexContainer{};
            out_gtex.resource_type = type;
            out_gtex.channels = 4;

            out_metadata["source_width"] = src->width;
            out_metadata["source_height"] = src->height;
            out_metadata["source_hdr"] = src->is_hdr;

            // HDR path (preserved float32 for Texture2D / Image; tone-mapped for sliced/bitmap modes if needed)
            if (src->is_hdr && (type == ImportResourceType::Texture2D || type == ImportResourceType::Image))
            {
                const int size_limit = paramInt(params, "size_limit", 0);
                uint32_t dw = src->width, dh = src->height;
                computeScaledDimensions(src->width, src->height, size_limit, dw, dh);

                out_gtex.width = dw;
                out_gtex.height = dh;
                out_gtex.layers = 1;
                out_gtex.is_hdr = true;
                out_gtex.color_space = 0; // HDR is linear
                out_gtex.generate_mipmaps = paramBool(params, "mipmaps", false);
                out_gtex.filter_mode = (uint32_t)std::clamp(paramInt(params, "filter", 0), 0, 1);
                out_gtex.wrap_mode = (uint32_t)std::clamp(paramInt(params, "wrap", 1), 0, 2);
                resizeHdrBilinear(src->hdr.data(), src->width, src->height, out_gtex.hdr_slices, dw, dh);

                out_metadata["width"] = dw;
                out_metadata["height"] = dh;
                out_metadata["layers"] = 1;
                return true;
            }

            // Convert source to RGBA8 working buffer
            std::vector<uint8_t> base_rgba;
            if (src->is_hdr)
            {
                base_rgba.resize((size_t)src->width * src->height * 4);
                for (size_t i = 0; i < base_rgba.size(); ++i)
                {
                    const float v = i < src->hdr.size() ? src->hdr[i] : 0.0f;
                    const float mapped = (i % 4 == 3) ? std::clamp(v, 0.0f, 1.0f)
                                                      : std::clamp(v / (1.0f + std::max(0.0f, v)), 0.0f, 1.0f);
                    base_rgba[i] = (uint8_t)std::lround(mapped * 255.0f);
                }
            }
            else
            {
                base_rgba = src->asRGBA8();
            }

            const uint32_t sw = src->width;
            const uint32_t sh = src->height;

            // Color space resolution:
            //   Texture2D has `color_space` (0=Auto, 1=sRGB, 2=Linear) + `srgb` bool.
            int32_t resolved_cs = -1;
            if (type == ImportResourceType::Image || type == ImportResourceType::BitMap)
            {
                resolved_cs = 0;
            }
            else if (type == ImportResourceType::Texture2D)
            {
                const int cs_enum = paramInt(params, "color_space", 0);
                const bool srgb_flag = paramBool(params, "srgb", true);
                if (!srgb_flag || cs_enum == 2)
                    resolved_cs = 0; // Explicit Linear (RGBA8_UNORM)
                else if (cs_enum == 1)
                    resolved_cs = 1; // Explicit sRGB (RGBA8_SRGB)
                else
                    resolved_cs = -1; // Auto: follow material slot (BaseColor/Emissive=sRGB, Normal/MR/AO=Linear)
            }
            else
            {
                resolved_cs = paramBool(params, "srgb", true) ? 1 : 0;
            }

            out_gtex.color_space = resolved_cs;
            out_gtex.filter_mode = (uint32_t)std::clamp(paramInt(params, "filter", 0), 0, 1);
            out_gtex.wrap_mode = (uint32_t)std::clamp(paramInt(params, "wrap", 0), 0, 2);
            out_gtex.generate_mipmaps = paramBool(params, "mipmaps", type == ImportResourceType::Texture2D);

            if (type == ImportResourceType::Texture2D || type == ImportResourceType::Image)
            {
                const int size_limit = paramInt(params, "size_limit", 0);
                uint32_t dw = sw, dh = sh;
                computeScaledDimensions(sw, sh, size_limit, dw, dh);
                resizeRgba8Bilinear(base_rgba.data(), sw, sh, out_gtex.rgba8_slices, dw, dh);

                if (paramBool(params, "flip_x", false)) flipRgba8X(out_gtex.rgba8_slices.data(), dw, dh);
                if (paramBool(params, "flip_y", false)) flipRgba8Y(out_gtex.rgba8_slices.data(), dw, dh);

                const bool invert = paramBool(params, "invert_color", false);
                const bool premul = paramBool(params, "premultiply_alpha", false);
                const bool gray = paramBool(params, "force_grayscale", false);
                if (invert || premul || gray)
                {
                    for (size_t i = 0; i + 3 < out_gtex.rgba8_slices.size(); i += 4)
                    {
                        float r = out_gtex.rgba8_slices[i + 0];
                        float g = out_gtex.rgba8_slices[i + 1];
                        float b = out_gtex.rgba8_slices[i + 2];
                        const float a = out_gtex.rgba8_slices[i + 3] / 255.0f;
                        if (gray)
                        {
                            const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                            r = g = b = lum;
                        }
                        if (invert)
                        {
                            r = 255.0f - r;
                            g = 255.0f - g;
                            b = 255.0f - b;
                        }
                        if (premul)
                        {
                            r *= a;
                            g *= a;
                            b *= a;
                        }
                        out_gtex.rgba8_slices[i + 0] = (uint8_t)std::clamp((int)std::lround(r), 0, 255);
                        out_gtex.rgba8_slices[i + 1] = (uint8_t)std::clamp((int)std::lround(g), 0, 255);
                        out_gtex.rgba8_slices[i + 2] = (uint8_t)std::clamp((int)std::lround(b), 0, 255);
                    }
                }
                if (type == ImportResourceType::Image) out_gtex.generate_mipmaps = false;

                out_gtex.width = dw;
                out_gtex.height = dh;
                out_gtex.layers = 1;
            }
            else if (type == ImportResourceType::Texture2DArray || type == ImportResourceType::Texture3D)
            {
                const uint32_t h_slices = (uint32_t)std::clamp(paramInt(params, "h_slices", 2), 1, 64);
                const uint32_t v_slices = (uint32_t)std::clamp(paramInt(params, "v_slices", 2), 1, 64);
                const uint32_t raw_tile_w = std::max(1u, sw / h_slices);
                const uint32_t raw_tile_h = std::max(1u, sh / v_slices);
                const int size_limit = paramInt(params, "size_limit", 0);

                uint32_t tile_w = raw_tile_w, tile_h = raw_tile_h;
                computeScaledDimensions(raw_tile_w, raw_tile_h, size_limit, tile_w, tile_h);

                const uint32_t total_layers = h_slices * v_slices;
                const bool flip_y = paramBool(params, "flip_y", false);

                out_gtex.width = tile_w;
                out_gtex.height = tile_h;
                out_gtex.layers = total_layers;
                out_gtex.preview_layer = std::min((uint32_t)std::max(0, paramInt(params, "preview_layer", 0)),
                                                  total_layers - 1);
                out_gtex.rgba8_slices.resize((size_t)total_layers * tile_w * tile_h * 4);

                std::vector<uint8_t> tile_raw((size_t)raw_tile_w * raw_tile_h * 4);
                std::vector<uint8_t> tile_scaled;
                for (uint32_t vy = 0; vy < v_slices; ++vy)
                {
                    for (uint32_t hx = 0; hx < h_slices; ++hx)
                    {
                        const uint32_t layer_idx = vy * h_slices + hx;
                        for (uint32_t y = 0; y < raw_tile_h; ++y)
                        {
                            const uint32_t sy = std::min(sh - 1, vy * raw_tile_h + y);
                            for (uint32_t x = 0; x < raw_tile_w; ++x)
                            {
                                const uint32_t sx = std::min(sw - 1, hx * raw_tile_w + x);
                                std::memcpy(&tile_raw[((size_t)y * raw_tile_w + x) * 4],
                                            &base_rgba[((size_t)sy * sw + sx) * 4], 4);
                            }
                        }
                        resizeRgba8Bilinear(tile_raw.data(), raw_tile_w, raw_tile_h, tile_scaled, tile_w, tile_h);
                        if (flip_y) flipRgba8Y(tile_scaled.data(), tile_w, tile_h);
                        std::memcpy(out_gtex.rgba8_slices.data() + (size_t)layer_idx * tile_w * tile_h * 4,
                                    tile_scaled.data(), tile_scaled.size());
                    }
                }
                out_metadata["h_slices"] = h_slices;
                out_metadata["v_slices"] = v_slices;
            }
            else if (type == ImportResourceType::Cubemap)
            {
                const uint32_t face_size = (uint32_t)std::clamp(paramInt(params, "face_size", 128), 16, 2048);
                out_gtex.width = face_size;
                out_gtex.height = face_size;
                out_gtex.layers = 6;
                out_gtex.generate_mipmaps = false;
                out_gtex.wrap_mode = 1; // ClampToEdge
                out_gtex.preview_layer = (uint32_t)std::clamp(paramInt(params, "preview_face", 4), 0, 5);
                out_gtex.rgba8_slices.resize((size_t)6 * face_size * face_size * 4);

                // Sample source as equirectangular lat-long (works cleanly on any aspect ratio)
                for (uint32_t face = 0; face < 6; ++face)
                {
                    uint8_t *dst_face = out_gtex.rgba8_slices.data() + (size_t)face * face_size * face_size * 4;
                    for (uint32_t y = 0; y < face_size; ++y)
                    {
                        const float v = 2.0f * ((y + 0.5f) / (float)face_size) - 1.0f;
                        for (uint32_t x = 0; x < face_size; ++x)
                        {
                            const float u = 2.0f * ((x + 0.5f) / (float)face_size) - 1.0f;
                            const Math::Vec3 dir = cubemapDirection(face, u, v);
                            const float phi = std::atan2(dir.z, dir.x); // [-pi, pi]
                            const float theta = std::asin(std::clamp(dir.y, -1.0f, 1.0f)); // [-pi/2, pi/2]
                            const float eu = (phi / (2.0f * kPi)) + 0.5f;
                            const float ev = 0.5f - (theta / kPi);
                            const uint32_t sx = std::min(sw - 1, (uint32_t)std::clamp((int)(eu * sw), 0, (int)sw - 1));
                            const uint32_t sy = std::min(sh - 1, (uint32_t)std::clamp((int)(ev * sh), 0, (int)sh - 1));
                            std::memcpy(dst_face + ((size_t)y * face_size + x) * 4,
                                        base_rgba.data() + ((size_t)sy * sw + sx) * 4, 4);
                        }
                    }
                }
            }
            else if (type == ImportResourceType::AtlasTexture)
            {
                uint32_t rx = (uint32_t)std::clamp(paramInt(params, "region_x", 0), 0, (int)sw - 1);
                uint32_t ry = (uint32_t)std::clamp(paramInt(params, "region_y", 0), 0, (int)sh - 1);
                int rw_in = paramInt(params, "region_w", 0);
                int rh_in = paramInt(params, "region_h", 0);
                uint32_t rw = rw_in > 0 ? std::min((uint32_t)rw_in, sw - rx) : (sw - rx);
                uint32_t rh = rh_in > 0 ? std::min((uint32_t)rh_in, sh - ry) : (sh - ry);
                rw = std::max(1u, rw);
                rh = std::max(1u, rh);

                if (paramBool(params, "trim_alpha", false))
                {
                    uint32_t min_x = rw, min_y = rh, max_x = 0, max_y = 0;
                    for (uint32_t y = 0; y < rh; ++y)
                    {
                        for (uint32_t x = 0; x < rw; ++x)
                        {
                            const uint8_t a = base_rgba[((size_t)(ry + y) * sw + (rx + x)) * 4 + 3];
                            if (a > 0)
                            {
                                min_x = std::min(min_x, x);
                                min_y = std::min(min_y, y);
                                max_x = std::max(max_x, x + 1);
                                max_y = std::max(max_y, y + 1);
                            }
                        }
                    }
                    if (max_x > min_x && max_y > min_y)
                    {
                        rx += min_x;
                        ry += min_y;
                        rw = max_x - min_x;
                        rh = max_y - min_y;
                    }
                }

                const uint32_t margin = (uint32_t)std::clamp(paramInt(params, "margin", 0), 0, 256);
                const uint32_t out_w = rw + margin * 2;
                const uint32_t out_h = rh + margin * 2;

                out_gtex.width = out_w;
                out_gtex.height = out_h;
                out_gtex.layers = 1;
                out_gtex.wrap_mode = 1; // ClampToEdge for atlases
                out_gtex.rgba8_slices.assign((size_t)out_w * out_h * 4, 0u);

                for (uint32_t y = 0; y < rh; ++y)
                {
                    std::memcpy(&out_gtex.rgba8_slices[((size_t)(y + margin) * out_w + margin) * 4],
                                &base_rgba[((size_t)(ry + y) * sw + rx) * 4],
                                (size_t)rw * 4);
                }
                out_metadata["atlas_rect"] = {rx, ry, rw, rh};
                out_metadata["margin"] = margin;
            }
            else if (type == ImportResourceType::BitMap)
            {
                const int size_limit = paramInt(params, "size_limit", 0);
                uint32_t dw = sw, dh = sh;
                computeScaledDimensions(sw, sh, size_limit, dw, dh);

                std::vector<uint8_t> scaled;
                resizeRgba8Bilinear(base_rgba.data(), sw, sh, scaled, dw, dh);

                const float threshold = (float)std::clamp(paramFloat(params, "threshold", 0.5), 0.0, 1.0);
                const int channel_src = std::clamp(paramInt(params, "channel_source", 0), 0, 2);
                const bool invert_bits = paramBool(params, "invert_bits", false);

                // Auto-detect whether alpha varies when channel_src == 0 ("Alpha (Fallback Luminance)")
                bool alpha_varies = false;
                if (channel_src == 0)
                {
                    for (size_t i = 3; i < scaled.size(); i += 4)
                    {
                        if (scaled[i] < 250)
                        {
                            alpha_varies = true;
                            break;
                        }
                    }
                }

                out_gtex.width = dw;
                out_gtex.height = dh;
                out_gtex.layers = 1;
                out_gtex.generate_mipmaps = false;
                out_gtex.filter_mode = 1; // Nearest crisp visualization
                out_gtex.wrap_mode = 1;
                out_gtex.bitmap.width = dw;
                out_gtex.bitmap.height = dh;
                out_gtex.bitmap.bits.assign(((size_t)dw * dh + 7) / 8, 0u);
                out_gtex.rgba8_slices.resize((size_t)dw * dh * 4);

                for (uint32_t y = 0; y < dh; ++y)
                {
                    for (uint32_t x = 0; x < dw; ++x)
                    {
                        const uint8_t *px = &scaled[((size_t)y * dw + x) * 4];
                        float sig = 0.0f;
                        if (channel_src == 0 && alpha_varies)
                            sig = px[3] / 255.0f;
                        else if (channel_src == 2)
                            sig = px[0] / 255.0f;
                        else
                            sig = (0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2]) / 255.0f;

                        bool bit = (sig >= threshold);
                        if (invert_bits) bit = !bit;
                        out_gtex.bitmap.setBit(x, y, bit);

                        uint8_t *vis = &out_gtex.rgba8_slices[((size_t)y * dw + x) * 4];
                        vis[0] = bit ? 255u : 18u;
                        vis[1] = bit ? 255u : 22u;
                        vis[2] = bit ? 255u : 28u;
                        vis[3] = 255u;
                    }
                }
                const size_t set_bits = out_gtex.bitmap.trueBitCount();
                out_metadata["true_bits"] = set_bits;
                out_metadata["total_bits"] = (uint64_t)dw * dh;
                out_metadata["coverage_ratio"] = (dw * dh > 0) ? (double)set_bits / ((double)dw * dh) : 0.0;
            }

            out_metadata["width"] = out_gtex.width;
            out_metadata["height"] = out_gtex.height;
            out_metadata["layers"] = out_gtex.layers;
            out_metadata["color_space"] = out_gtex.color_space;
            out_metadata["mipmaps"] = out_gtex.generate_mipmaps;
            return out_gtex.valid();
        }

        //======================================================================
        // 3D Scene & Model Importer (Synthetic Root Scale preserving Skinning!)
        //======================================================================
        std::shared_ptr<ModelData> buildImportedModel(const std::string &source_path,
                                                      ImportResourceType type,
                                                      const nlohmann::json &params,
                                                      std::string *error)
        {
            std::shared_ptr<ModelData> raw = ResourceIO::loadModelSource(source_path);
            if (!raw)
            {
                if (error) *error = "Failed to load source 3D model: " + source_path;
                return nullptr;
            }

            auto model = std::make_shared<ModelData>(*raw);

            const float root_scale = (float)std::clamp(paramFloat(params, "root_scale", 1.0), 0.001, 1000.0);
            const bool import_anims = (type == ImportResourceType::MeshLibrary)
                                          ? false
                                          : paramBool(params, "import_animations", true);
            const bool import_skins = (type == ImportResourceType::MeshLibrary)
                                          ? false
                                          : paramBool(params, "import_skins", true);
            const bool import_materials = paramBool(params, "import_materials", true);
            const bool flip_uvs = paramBool(params, "flip_uvs", false);
            const bool gen_normals = paramBool(params, "generate_normals", false);
            const bool gen_tangents = paramBool(params, "generate_tangents", true);

            if (!import_anims)
                model->animations.clear();

            if (!import_skins)
            {
                model->skins.clear();
                for (auto &n : model->nodes) n.skin_index = -1;
                for (auto &m : model->meshes) m.has_skin = false;
            }

            if (!import_materials)
            {
                model->materials.clear();
                for (auto &m : model->meshes) m.material_index = -1;
            }

            if (flip_uvs || gen_normals || gen_tangents)
            {
                for (auto &m : model->meshes)
                {
                    if (flip_uvs)
                    {
                        for (auto &v : m.vertices)
                            v.uv0[1] = 1.0f - v.uv0[1];
                    }
                    if (gen_normals) m.computeNormals();
                    if (gen_tangents && !m.has_tangents) m.computeTangents();
                    m.computeBounds();
                }
            }

            // Apply uniform root_scale via a synthetic wrapper root node (`__import_root__`)
            // so all joint indices (0..N-1), animation clip targets, and inverse_bind_matrices
            // remain 100% consistent under both bind-pose and animated skeletal evaluation!
            if (std::fabs(root_scale - 1.0f) > 1e-6f)
            {
                if (!model->nodes.empty())
                {
                    std::vector<int32_t> old_roots = model->root_nodes;
                    if (old_roots.empty())
                    {
                        for (size_t i = 0; i < model->nodes.size(); ++i)
                        {
                            if (model->nodes[i].parent < 0)
                                old_roots.push_back((int32_t)i);
                        }
                        if (old_roots.empty()) old_roots.push_back(0);
                    }

                    const int32_t wrap_idx = (int32_t)model->nodes.size();
                    NodeData wrapper;
                    wrapper.name = "__import_root__";
                    wrapper.parent = -1;
                    wrapper.local_transform = Math::Mat4::scale(Math::Vec3(root_scale));
                    wrapper.local_pose = Math::Transform::fromMatrix(wrapper.local_transform);
                    wrapper.children = old_roots;
                    for (int32_t r : old_roots)
                    {
                        if (r >= 0 && (size_t)r < model->nodes.size())
                            model->nodes[(size_t)r].parent = wrap_idx;
                    }
                    model->nodes.push_back(std::move(wrapper));
                    model->root_nodes = {wrap_idx};
                }
                else
                {
                    for (auto &m : model->meshes)
                    {
                        for (auto &v : m.vertices)
                        {
                            v.position[0] *= root_scale;
                            v.position[1] *= root_scale;
                            v.position[2] *= root_scale;
                        }
                        m.computeBounds();
                    }
                }
            }

            // MeshLibrary mode: bake static world-placed meshes into flat standalone entries
            if (type == ImportResourceType::MeshLibrary && !model->nodes.empty())
            {
                auto placed = model->flattenNodes();
                std::vector<MeshData> baked;
                baked.reserve(placed.size());
                for (const auto &pm : placed)
                {
                    if (pm.mesh_index < 0 || (size_t)pm.mesh_index >= model->meshes.size()) continue;
                    MeshData copy = model->meshes[(size_t)pm.mesh_index];
                    const Math::Mat4 nmat = pm.transform.normalMatrix();
                    for (auto &v : copy.vertices)
                    {
                        const Math::Vec3 p = pm.transform.transformPoint(Math::Vec3(v.position));
                        const Math::Vec3 n = Math::normalize(nmat.transformDirection(Math::Vec3(v.normal)));
                        v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                        v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                    }
                    copy.has_skin = false;
                    copy.computeBounds();
                    if (!pm.node_name.empty()) copy.name = pm.node_name;
                    baked.push_back(std::move(copy));
                }
                if (!baked.empty())
                {
                    model->meshes = std::move(baked);
                    model->nodes.clear();
                    model->root_nodes.clear();
                    for (size_t i = 0; i < model->meshes.size(); ++i)
                    {
                        NodeData nd;
                        nd.name = model->meshes[i].name;
                        nd.local_transform = Math::Mat4::identity();
                        nd.local_pose = Math::Transform::fromMatrix(nd.local_transform);
                        nd.meshes.push_back((int32_t)i);
                        model->nodes.push_back(std::move(nd));
                        model->root_nodes.push_back((int32_t)i);
                    }
                }
            }

            model->computeBounds();
            return model;
        }

        //======================================================================
        // Unified Import Dispatcher
        //======================================================================
        ImportExecutionResult executeAssetImport(const AssetRecord &record,
                                                 const std::string &asset_root,
                                                 const std::string &imported_dir)
        {
            ImportExecutionResult res;
            if (!ResourceIO::fileExists(record.source_path))
            {
                res.error = "Source asset does not exist: " + record.source_path;
                return res;
            }

            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::u8path(imported_dir), ec);

            res.dependencies = scanAssetDependencies(record.source_path, asset_root);
            const ImportResourceType type = record.import_type;
            const nlohmann::json &params = record.params;
            const std::string out_path = ResourceIO::joinPath(
                imported_dir, record.uid + "." + artifactExtensionFor(type));

            //------------------------------------------------------------------
            // 1. Image / Texture Family
            //------------------------------------------------------------------
            if (isImageImportType(type))
            {
                auto gtex = std::make_shared<GtexContainer>();
                if (!buildImportedGtex(record.source_path, type, params, *gtex, res.metadata, &res.error))
                    return res;
                if (!writeGtexFile(out_path, *gtex, &res.error))
                    return res;
                res.ok = true;
                res.artifact_path = out_path;
                res.gtex = std::move(gtex);
                return res;
            }

            //------------------------------------------------------------------
            // 2. 3D Scene / MeshLibrary
            //------------------------------------------------------------------
            if (isModelImportType(type))
            {
                std::shared_ptr<ModelData> model = buildImportedModel(record.source_path, type, params, &res.error);
                if (!model) return res;

                size_t total_verts = 0;
                size_t total_tris = 0;
                for (const auto &m : model->meshes)
                {
                    total_verts += m.vertices.size();
                    total_tris += m.indices.empty() ? (m.vertices.size() / 3) : (m.indices.size() / 3);
                }

                size_t joint_count = 0;
                for (const auto &sk : model->skins) joint_count += sk.joints.size();

                res.metadata["mesh_count"] = model->meshes.size();
                res.metadata["vertex_count"] = total_verts;
                res.metadata["triangle_count"] = total_tris;
                res.metadata["material_count"] = model->materials.size();
                res.metadata["node_count"] = model->nodes.size();
                res.metadata["skin_count"] = model->skins.size();
                res.metadata["joint_count"] = joint_count;
                res.metadata["animation_count"] = model->animations.size();
                res.metadata["physics_trimesh"] = paramBool(params, "create_physics_trimesh", false);
                res.metadata["bounds_min"] = {model->bounds.minPoint.x, model->bounds.minPoint.y, model->bounds.minPoint.z};
                res.metadata["bounds_max"] = {model->bounds.maxPoint.x, model->bounds.maxPoint.y, model->bounds.maxPoint.z};
                const Math::Vec3 sz = model->bounds.size();
                res.metadata["bounds_size"] = {sz.x, sz.y, sz.z};

                nlohmann::json manifest = {
                    {"format", "genesis_imported_model_v1"},
                    {"uid", record.uid},
                    {"source", record.virtual_path},
                    {"import_type", importResourceTypeId(type)},
                    {"params", params},
                    {"summary", res.metadata},
                };
                const std::string dumped = manifest.dump(2);
                if (!ResourceIO::writeFile(out_path, dumped.data(), dumped.size()))
                {
                    res.error = "Failed writing model import manifest: " + out_path;
                    return res;
                }
                res.ok = true;
                res.artifact_path = out_path;
                res.model = std::move(model);
                return res;
            }

            //------------------------------------------------------------------
            // 3. AudioStream (WAV / MP3 via Audio v8 decoder -> DSP -> .gaud.wav)
            //------------------------------------------------------------------
            if (type == ImportResourceType::AudioStream)
            {
                std::string decode_err;
                Audio::AudioStreamPtr src_stream = Audio::loadAudioStream(record.source_path, &decode_err);
                auto sampled = std::dynamic_pointer_cast<Audio::AudioStreamSampleBuffer>(src_stream);
                if (!sampled || sampled->sampleRate() == 0)
                {
                    res.error = decode_err.empty() ? ("Cannot decode audio: " + record.source_path) : decode_err;
                    return res;
                }

                const uint32_t src_sr = sampled->sampleRate();
                const uint32_t src_ch = sampled->channels();
                const auto &src_frames = sampled->frames();
                const double src_dur = sampled->lengthSeconds();

                // Sub-millisecond double-precision trim!
                const double trim_begin = std::max(0.0, paramFloat(params, "trim_begin_sec", 0.0));
                const double trim_end = std::max(0.0, paramFloat(params, "trim_end_sec", 0.0));

                size_t i0 = (size_t)std::min<uint64_t>(
                    (uint64_t)src_frames.size(),
                    (uint64_t)std::llround(trim_begin * (double)src_sr));
                size_t i1 = src_frames.size();
                if (trim_end > 0.0 && trim_end > trim_begin)
                {
                    i1 = (size_t)std::min<uint64_t>(
                        (uint64_t)src_frames.size(),
                        (uint64_t)std::llround(trim_end * (double)src_sr));
                }
                if (i1 <= i0 && !src_frames.empty())
                    i1 = std::min(src_frames.size(), i0 + 1);

                std::vector<Audio::StereoFrame> work(src_frames.begin() + i0, src_frames.begin() + i1);

                // PingPong loop expansion (loop_mode == 2)
                const int loop_mode = std::clamp(paramInt(params, "loop_mode", 0), 0, 2);
                if (loop_mode == 2 && work.size() > 2)
                {
                    const size_t orig_n = work.size();
                    work.reserve(orig_n * 2 - 2);
                    for (size_t k = orig_n - 2; k >= 1; --k)
                        work.push_back(work[k]);
                }

                // Target sample rate linear resampling
                const int req_sr = paramInt(params, "sample_rate", 0);
                const uint32_t dst_sr = (req_sr >= 8000 && req_sr <= 96000) ? (uint32_t)req_sr : src_sr;
                if (dst_sr != src_sr && !work.empty())
                {
                    const double ratio = (double)src_sr / (double)dst_sr;
                    const size_t dst_count = std::max<size_t>(
                        1, (size_t)std::llround((double)work.size() * (double)dst_sr / (double)src_sr));
                    std::vector<Audio::StereoFrame> resampled(dst_count);
                    for (size_t di = 0; di < dst_count; ++di)
                    {
                        const double pos = (double)di * ratio;
                        const size_t s0 = std::min(work.size() - 1, (size_t)pos);
                        const size_t s1 = std::min(work.size() - 1, s0 + 1);
                        const float frac = (float)(pos - (double)s0);
                        resampled[di].left = work[s0].left + (work[s1].left - work[s0].left) * frac;
                        resampled[di].right = work[s0].right + (work[s1].right - work[s0].right) * frac;
                    }
                    work.swap(resampled);
                }

                const bool force_mono = paramBool(params, "force_mono", false);
                const uint32_t dst_ch = force_mono ? 1u : std::clamp(src_ch, 1u, 2u);
                if (dst_ch == 1)
                {
                    for (auto &f : work)
                    {
                        const float m = 0.5f * (f.left + f.right);
                        f.left = f.right = m;
                    }
                }

                // Peak normalize + gain_db
                if (paramBool(params, "normalize", false) && !work.empty())
                {
                    float peak = 0.0f;
                    for (const auto &f : work)
                        peak = std::max({peak, std::fabs(f.left), std::fabs(f.right)});
                    if (peak > 1e-6f)
                    {
                        const float scale = 0.98f / peak;
                        for (auto &f : work)
                        {
                            f.left *= scale;
                            f.right *= scale;
                        }
                    }
                }

                const double gain_db = paramFloat(params, "gain_db", 0.0);
                if (std::fabs(gain_db) > 1e-5)
                {
                    const float gain_lin = (float)std::pow(10.0, gain_db / 20.0);
                    for (auto &f : work)
                    {
                        f.left *= gain_lin;
                        f.right *= gain_lin;
                    }
                }

                // Compute waveform envelope & loudness metrics + quantize to PCM16
                float final_peak = 0.0f;
                double sum_sq = 0.0;
                std::vector<int16_t> pcm((size_t)work.size() * dst_ch);
                for (size_t i = 0; i < work.size(); ++i)
                {
                    const float l = std::clamp(work[i].left, -1.0f, 1.0f);
                    const float r = std::clamp(work[i].right, -1.0f, 1.0f);
                    final_peak = std::max({final_peak, std::fabs(l), std::fabs(r)});
                    sum_sq += 0.5 * ((double)l * l + (double)r * r);
                    if (dst_ch == 1)
                    {
                        pcm[i] = (int16_t)std::clamp((int)std::lround(l * 32767.0f), -32768, 32767);
                    }
                    else
                    {
                        pcm[i * 2 + 0] = (int16_t)std::clamp((int)std::lround(l * 32767.0f), -32768, 32767);
                        pcm[i * 2 + 1] = (int16_t)std::clamp((int)std::lround(r * 32767.0f), -32768, 32767);
                    }
                }

                if (!writePcm16WavFile(out_path, pcm.data(), work.size(), dst_ch, dst_sr, &res.error))
                    return res;

                // Build 64-bin waveform preview peaks for the FileSystem/Import UI!
                constexpr size_t kBins = 64;
                std::vector<float> bins(kBins, 0.0f);
                if (!work.empty())
                {
                    for (size_t b = 0; b < kBins; ++b)
                    {
                        const size_t s0 = (b * work.size()) / kBins;
                        const size_t s1 = std::max(s0 + 1, ((b + 1) * work.size()) / kBins);
                        float bp = 0.0f;
                        for (size_t i = s0; i < s1 && i < work.size(); ++i)
                            bp = std::max({bp, std::fabs(work[i].left), std::fabs(work[i].right)});
                        bins[b] = bp;
                    }
                }

                const double out_dur = dst_sr > 0 ? (double)work.size() / (double)dst_sr : 0.0;
                const double rms = !work.empty() ? std::sqrt(sum_sq / (double)work.size()) : 0.0;
                res.metadata["source_format"] = src_stream->formatName();
                res.metadata["source_sample_rate"] = src_sr;
                res.metadata["source_channels"] = src_ch;
                res.metadata["source_duration_sec"] = src_dur;
                res.metadata["sample_rate"] = dst_sr;
                res.metadata["channels"] = dst_ch;
                res.metadata["frame_count"] = work.size();
                res.metadata["duration_sec"] = out_dur;
                res.metadata["peak_linear"] = final_peak;
                res.metadata["rms_db"] = rms > 1e-6 ? 20.0 * std::log10(rms) : -120.0;
                res.metadata["loop_mode"] = loop_mode;
                res.metadata["waveform_peaks"] = bins;

                res.ok = true;
                res.artifact_path = out_path;
                return res;
            }

            //------------------------------------------------------------------
            // 4. VideoStream (MediaPlayer probe + optional poster frame .gtex)
            //------------------------------------------------------------------
            if (type == ImportResourceType::VideoStream)
            {
                Media::MediaPlayer player;
                std::string probe_err;
                const bool probed = player.open(record.source_path, false, &probe_err);
                if (probed)
                {
                    const Media::MediaInfo &mi = player.info();
                    res.metadata["width"] = mi.width;
                    res.metadata["height"] = mi.height;
                    res.metadata["fps"] = mi.fps;
                    res.metadata["duration_sec"] = mi.duration;
                    res.metadata["video_codec"] = mi.video_codec;
                    res.metadata["audio_codec"] = mi.audio_codec;
                    res.metadata["has_video"] = mi.has_video;
                    res.metadata["has_audio"] = mi.has_audio;
                    res.metadata["decoded_probe"] = true;

                    if (mi.has_video && paramBool(params, "extract_poster", true))
                    {
                        player.play();
                        for (int attempt = 0; attempt < 6 && !player.videoPixels(); ++attempt)
                            player.update(0.04);
                        if (const uint8_t *px = player.videoPixels())
                        {
                            const uint32_t vw = (uint32_t)std::max(1, player.videoWidth());
                            const uint32_t vh = (uint32_t)std::max(1, player.videoHeight());
                            uint32_t pw = vw, ph = vh;
                            computeScaledDimensions(vw, vh, paramInt(params, "poster_max_size", 256), pw, ph);

                            GtexContainer poster;
                            poster.resource_type = ImportResourceType::Texture2D;
                            poster.width = pw;
                            poster.height = ph;
                            poster.layers = 1;
                            poster.color_space = 1;
                            poster.generate_mipmaps = false;
                            resizeRgba8Bilinear(px, vw, vh, poster.rgba8_slices, pw, ph);

                            const std::string poster_path = ResourceIO::joinPath(
                                imported_dir, record.uid + ".poster.gtex");
                            if (writeGtexFile(poster_path, poster))
                            {
                                res.secondary_artifact = poster_path;
                                res.gtex = std::make_shared<GtexContainer>(std::move(poster));
                            }
                        }
                    }
                    player.close();
                }
                else
                {
                    res.metadata["decoded_probe"] = false;
                    res.metadata["probe_note"] = probe_err;
                }
                res.metadata["loop"] = paramBool(params, "loop", true);
                res.metadata["audio_track"] = paramBool(params, "audio_track", true);
                res.metadata["playback_speed"] = paramFloat(params, "playback_speed", 1.0);

                nlohmann::json doc = {
                    {"format", "genesis_imported_video_v1"},
                    {"uid", record.uid},
                    {"source", record.virtual_path},
                    {"poster", res.secondary_artifact},
                    {"params", params},
                    {"info", res.metadata},
                };
                const std::string dumped = doc.dump(2);
                if (!ResourceIO::writeFile(out_path, dumped.data(), dumped.size()))
                {
                    res.error = "Failed writing video import descriptor: " + out_path;
                    return res;
                }
                res.ok = true;
                res.artifact_path = out_path;
                return res;
            }

            //------------------------------------------------------------------
            // 5. FontSDF (stb_truetype header validation + SDF metrics)
            //------------------------------------------------------------------
            if (type == ImportResourceType::FontSDF)
            {
                std::vector<uint8_t> ttf_bytes;
                if (!ResourceIO::readFileDirect(record.source_path, ttf_bytes) || ttf_bytes.size() < 16)
                {
                    res.error = "Cannot read font file: " + record.source_path;
                    return res;
                }
                stbtt_fontinfo font_info{};
                const int offset = stbtt_GetFontOffsetForIndex(ttf_bytes.data(), 0);
                if (offset < 0 || !stbtt_InitFont(&font_info, ttf_bytes.data(), offset))
                {
                    res.error = "Invalid TrueType/OpenType font header: " + record.source_path;
                    return res;
                }

                int ascent = 0, descent = 0, line_gap = 0;
                stbtt_GetFontVMetrics(&font_info, &ascent, &descent, &line_gap);
                const int atlas_size = std::clamp(paramInt(params, "atlas_size", 1024), 256, 4096);
                const float glyph_px = (float)std::clamp(paramFloat(params, "glyph_pixels", 56.0), 16.0, 128.0);

                res.metadata["num_glyphs"] = font_info.numGlyphs;
                res.metadata["ascent"] = ascent;
                res.metadata["descent"] = descent;
                res.metadata["line_gap"] = line_gap;
                res.metadata["atlas_size"] = atlas_size;
                res.metadata["glyph_pixels"] = glyph_px;
                res.metadata["apply_to_renderer"] = paramBool(params, "apply_to_renderer", false);

                nlohmann::json doc = {
                    {"format", "genesis_imported_font_v1"},
                    {"uid", record.uid},
                    {"source", record.virtual_path},
                    {"source_path", record.source_path},
                    {"params", params},
                    {"metrics", res.metadata},
                };
                const std::string dumped = doc.dump(2);
                if (!ResourceIO::writeFile(out_path, dumped.data(), dumped.size()))
                {
                    res.error = "Failed writing font import descriptor: " + out_path;
                    return res;
                }
                res.ok = true;
                res.artifact_path = out_path;
                return res;
            }

            //------------------------------------------------------------------
            // 6. Text / Script / Shader
            //------------------------------------------------------------------
            if (type == ImportResourceType::TextFile ||
                type == ImportResourceType::ScriptAsset ||
                type == ImportResourceType::ShaderSource)
            {
                std::string raw_text;
                if (!ResourceIO::readFileTextDirect(record.source_path, raw_text))
                {
                    res.error = "Cannot read text asset: " + record.source_path;
                    return res;
                }
                const bool had_bom = raw_text.size() >= 3 &&
                                     (unsigned char)raw_text[0] == 0xEF &&
                                     (unsigned char)raw_text[1] == 0xBB &&
                                     (unsigned char)raw_text[2] == 0xBF;
                const bool had_crlf = (raw_text.find("\r\n") != std::string::npos);

                const std::string clean = transformImportedText(raw_text, params);
                if (!ResourceIO::writeFile(out_path, clean.data(), clean.size()))
                {
                    res.error = "Failed writing imported text: " + out_path;
                    return res;
                }

                size_t lines = clean.empty() ? 0 : 1;
                for (char c : clean)
                    if (c == '\n') ++lines;

                res.metadata["raw_bytes"] = raw_text.size();
                res.metadata["imported_bytes"] = clean.size();
                res.metadata["line_count"] = lines;
                res.metadata["had_utf8_bom"] = had_bom;
                res.metadata["had_crlf"] = had_crlf;
                res.ok = true;
                res.artifact_path = out_path;
                return res;
            }

            //------------------------------------------------------------------
            // 7. RawBytes (.graw)
            //------------------------------------------------------------------
            if (type == ImportResourceType::RawBytes)
            {
                std::vector<uint8_t> bytes;
                if (!ResourceIO::readFileDirect(record.source_path, bytes))
                {
                    res.error = "Cannot read raw binary asset: " + record.source_path;
                    return res;
                }
                const int max_bytes = paramInt(params, "max_bytes", 0);
                if (max_bytes > 0 && bytes.size() > (size_t)max_bytes)
                    bytes.resize((size_t)max_bytes);

                if (!ResourceIO::writeFile(out_path, bytes.data(), bytes.size()))
                {
                    res.error = "Cannot write .graw blob: " + out_path;
                    return res;
                }
                res.metadata["byte_size"] = bytes.size();
                res.metadata["fnv1a64"] = hexUid64(fnv1a64(bytes.data(), bytes.size()));
                res.ok = true;
                res.artifact_path = out_path;
                return res;
            }

            //------------------------------------------------------------------
            // 8. Declarative JSON / GaussianSplat / AssetPackage / Keep
            //------------------------------------------------------------------
            if (type == ImportResourceType::JsonScene ||
                type == ImportResourceType::MaterialAsset ||
                type == ImportResourceType::AudioBusLayout)
            {
                std::string text;
                if (!ResourceIO::readFileTextDirect(record.source_path, text))
                {
                    res.error = "Cannot read JSON asset: " + record.source_path;
                    return res;
                }
                nlohmann::json parsed = nlohmann::json::parse(text, nullptr, false);
                if (parsed.is_discarded())
                {
                    res.error = "Invalid JSON syntax in " + record.virtual_path;
                    return res;
                }
                res.metadata["dependency_count"] = res.dependencies.size();
                if (parsed.is_object() && parsed.contains("entities") && parsed["entities"].is_array())
                    res.metadata["entity_count"] = parsed["entities"].size();
                if (parsed.is_object() && parsed.contains("buses") && parsed["buses"].is_array())
                    res.metadata["bus_count"] = parsed["buses"].size();
            }
            else if (type == ImportResourceType::GaussianSplat)
            {
                std::vector<uint8_t> data;
                if (!ResourceIO::readFileDirect(record.source_path, data))
                {
                    res.error = "Cannot read Gaussian splat file: " + record.source_path;
                    return res;
                }
                res.metadata["byte_size"] = data.size();
                // Parse splat count metadata for .ply, .splat, and .spz
                if (data.size() >= 3 && data[0] == 'p' && data[1] == 'l' && data[2] == 'y')
                {
                    const size_t hdr_len = std::min<size_t>(data.size(), 4096);
                    std::string hdr(reinterpret_cast<const char *>(data.data()), hdr_len);
                    const size_t pos = hdr.find("element vertex ");
                    if (pos != std::string::npos)
                        res.metadata["splat_count"] = (uint64_t)std::strtoull(hdr.c_str() + pos + 15, nullptr, 10);
                    res.metadata["format"] = (hdr.find("element chunk ") != std::string::npos) ? "compressed_ply" : "ply";
                }
                else if (data.size() >= 4 && data[0] == 'N' && data[1] == 'G' && data[2] == 'S' && data[3] == 'P' &&
                         data.size() >= 16)
                {
                    uint32_t ver = 0, cnt = 0;
                    std::memcpy(&ver, data.data() + 4, 4);
                    std::memcpy(&cnt, data.data() + 8, 4);
                    res.metadata["format"] = "spz_v" + std::to_string(ver);
                    res.metadata["splat_count"] = (uint64_t)cnt;
                    res.metadata["sh_degree"] = (uint32_t)data[12];
                }
                else if (data.size() >= 2 && data[0] == 0x1Fu && data[1] == 0x8Bu)
                {
                    res.metadata["format"] = "spz";
                }
                else if (data.size() >= 32 && (data.size() % 32) == 0)
                {
                    res.metadata["format"] = "splat";
                    res.metadata["splat_count"] = (uint64_t)(data.size() / 32);
                }
            }
            else if (type == ImportResourceType::AssetPackage)
            {
                AssetPackage pkg;
                std::string pkg_err;
                if (!pkg.loadFromFile(record.source_path, &pkg_err))
                {
                    res.error = "Invalid .gpkg package: " + pkg_err;
                    return res;
                }
                res.metadata["package_name"] = pkg.name();
                res.metadata["entry_count"] = pkg.entries().size();
                res.metadata["total_raw_bytes"] = pkg.totalRawBytes();
            }
            else
            {
                // ImportResourceType::Keep (Passthrough AnyFile)
                std::vector<uint8_t> head;
                if (ResourceIO::readFileDirect(record.source_path, head))
                {
                    res.metadata["byte_size"] = head.size();
                    res.metadata["fnv1a64"] = hexUid64(fnv1a64(head.data(), head.size()));
                }
            }

            nlohmann::json meta_doc = {
                {"format", "genesis_imported_meta_v1"},
                {"uid", record.uid},
                {"source", record.virtual_path},
                {"major_class", assetMajorClassName(record.major_class)},
                {"import_type", importResourceTypeId(type)},
                {"params", params},
                {"metadata", res.metadata},
                {"dependencies", res.dependencies},
            };
            const std::string dumped = meta_doc.dump(2);
            if (!ResourceIO::writeFile(out_path, dumped.data(), dumped.size()))
            {
                res.error = "Failed writing metadata artifact: " + out_path;
                return res;
            }
            res.ok = true;
            res.artifact_path = out_path;
            return res;
        }

    } // namespace Assets
} // namespace Genesis
