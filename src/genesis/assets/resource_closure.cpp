/*
 * Genesis Render - Unified Resource Dependency Closure & Impact Analysis (P1-4)
 */
#include "assets/resource_closure.hpp"
#include "assets/asset_pipeline.hpp"
#include "engine/engine.hpp"
#include "resource/resource_types.hpp"
#include "resource/virtual_texture_source.hpp"
#include "scene/scene_loader.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_set>

namespace Genesis
{
    namespace Assets
    {
        namespace
        {
            namespace fs = std::filesystem;
            using Json = nlohmann::json;

            std::string toLowerStr(std::string s)
            {
                for (char &c : s) c = (char)std::tolower((unsigned char)c);
                return s;
            }

            std::string trimWs(const std::string &s)
            {
                size_t a = 0;
                while (a < s.size() && std::isspace((unsigned char)s[a])) ++a;
                size_t b = s.size();
                while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
                return s.substr(a, b - a);
            }

            bool endsWith(const std::string &s, const char *suffix)
            {
                const size_t n = std::strlen(suffix);
                return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
            }

            bool isIgnoredRef(const std::string &val)
            {
                if (val.empty() || val.size() > 512) return true;
                if (val.rfind("builtin:", 0) == 0 || val.rfind("rt:", 0) == 0 ||
                    val.rfind("data:", 0) == 0 || val.rfind("http://", 0) == 0 ||
                    val.rfind("https://", 0) == 0)
                    return true;
                if (val.find('\n') != std::string::npos || val.find('\r') != std::string::npos)
                    return true;
                return false;
            }

            std::string roleForPath(const std::string &p, const std::string &hint_key = "")
            {
                const std::string lo = toLowerStr(p);
                const std::string ext = ResourceIO::pathExtension(lo);
                if (endsWith(lo, ".scene.json")) return "Scene";
                if (endsWith(lo, ".prefab.json")) return "Prefab";
                if (endsWith(lo, ".vfx.json")) return "VFX";
                if (endsWith(lo, ".animgraph.json") || endsWith(lo, ".anim.json")) return "Animation";
                if (endsWith(lo, ".bt.json")) return "BehaviorTree";
                if (endsWith(lo, ".navmesh.json")) return "NavMesh";
                if (endsWith(lo, ".material.json") || endsWith(lo, ".mat.json") || endsWith(lo, ".materials.json"))
                    return "Material";
                if (endsWith(lo, ".seq.json") || endsWith(lo, ".sprite.json") || endsWith(lo, ".gseq.json"))
                    return "Sequence";
                if (endsWith(lo, ".gvid.json")) return "Video";
                if (endsWith(lo, ".graph.json")) return "PipelineGraph";
                if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "tga" || ext == "bmp" ||
                    ext == "hdr" || ext == "ktx2" || ext == "gtex" || ext == "gvt")
                    return "Texture";
                if (ext == "glb" || ext == "gltf" || ext == "fbx" || ext == "obj") return "Model";
                if (ext == "bin") return "Buffer";
                if (ext == "mtl") return "Material";
                if (ext == "lua" || ext == "js") return "Script";
                if (ext == "wav" || ext == "mp3" || ext == "ogg") return "Audio";
                if (ext == "mp4" || ext == "mov" || ext == "webm" || ext == "mkv" || ext == "avi") return "Video";
                if (ext == "ttf" || ext == "otf") return "Font";
                if (ext == "ply" || ext == "splat" || ext == "spz") return "Splat";
                if (ext == "gpkg") return "Package";
                if (!hint_key.empty()) return hint_key;
                return "Asset";
            }

            bool hasKnownAssetExtension(const std::string &p)
            {
                const std::string lo = toLowerStr(p);
                if (endsWith(lo, ".scene.json") || endsWith(lo, ".prefab.json") ||
                    endsWith(lo, ".vfx.json") || endsWith(lo, ".animgraph.json") || endsWith(lo, ".anim.json") ||
                    endsWith(lo, ".bt.json") || endsWith(lo, ".navmesh.json") ||
                    endsWith(lo, ".material.json") || endsWith(lo, ".mat.json") || endsWith(lo, ".materials.json") ||
                    endsWith(lo, ".seq.json") || endsWith(lo, ".sprite.json") || endsWith(lo, ".gseq.json") ||
                    endsWith(lo, ".gvid.json") || endsWith(lo, ".graph.json") || endsWith(lo, ".bus.json"))
                    return true;
                const std::string ext = ResourceIO::pathExtension(lo);
                static const std::unordered_set<std::string> kExts = {
                    "png", "jpg", "jpeg", "tga", "bmp", "hdr", "gtex", "gvt", "ktx2",
                    "glb", "gltf", "fbx", "obj", "bin", "mtl",
                    "wav", "mp3", "ogg",
                    "mp4", "mov", "webm", "mkv", "avi",
                    "lua", "js",
                    "ttf", "otf",
                    "ply", "splat", "spz",
                    "gpkg"
                };
                return kExts.count(ext) > 0;
            }

            bool isExplicitAssetKey(const std::string &key)
            {
                static const std::unordered_set<std::string> kKeys = {
                    "path", "source", "model", "hdr", "texture", "base_color",
                    "metallic_roughness", "normal", "occlusion", "emissive",
                    "sequence", "atlas", "sheet", "poster", "stream", "asset",
                    "material_files", "audio_bus_layout", "bus_layout", "font", "scene", "prefab",
                    "frames", "vfx_asset", "graph", "tree", "navmesh_asset", "clips"
                };
                return kKeys.count(key) > 0;
            }

            bool isNonPathTextKey(const std::string &key)
            {
                static const std::unordered_set<std::string> kSkip = {
                    "name", "title", "text", "label", "code", "tooltip",
                    "description", "id", "uid", "error", "last_error",
                    "version", "language", "kind", "type", "shading", "tonemap",
                    "pipeline", "parent", "fallback_model"
                };
                return kSkip.count(key) > 0;
            }

            std::string resolveRefCandidate(const std::string &raw,
                                            const std::string &base_dir,
                                            const std::string &asset_root,
                                            bool &out_exists)
            {
                out_exists = false;
                if (raw.empty()) return {};
                if (raw.rfind("res://", 0) == 0)
                {
                    const std::string p = ResourceIO::joinPath(asset_root, raw.substr(6));
                    out_exists = ResourceIO::fileExists(p);
                    return p;
                }
                if (raw.rfind("ext://", 0) == 0)
                {
                    const std::string p = raw.substr(6);
                    out_exists = ResourceIO::fileExists(p);
                    return p;
                }
                if (fs::u8path(raw).is_absolute())
                {
                    out_exists = ResourceIO::fileExists(raw);
                    return raw;
                }
                if (!base_dir.empty())
                {
                    const std::string rel_base = ResourceIO::joinPath(base_dir, raw);
                    if (ResourceIO::fileExists(rel_base))
                    {
                        out_exists = true;
                        return rel_base;
                    }
                }
                if (!asset_root.empty())
                {
                    const std::string rel_root = ResourceIO::joinPath(asset_root, raw);
                    if (ResourceIO::fileExists(rel_root))
                    {
                        out_exists = true;
                        return rel_root;
                    }
                }
                if (ResourceIO::fileExists(raw))
                {
                    out_exists = true;
                    return raw;
                }
                // Return best expected target path for missing diagnostics.
                if (!asset_root.empty()) return ResourceIO::joinPath(asset_root, raw);
                if (!base_dir.empty()) return ResourceIO::joinPath(base_dir, raw);
                return raw;
            }

            void pushRef(std::vector<DirectAssetRef> &out,
                         std::unordered_set<std::string> &seen,
                         const std::string &raw,
                         const std::string &resolved,
                         const std::string &role,
                         bool exists)
            {
                const std::string canon = exists ? ResourceIO::canonicalPathIdentity(resolved) : resolved;
                const std::string dedup_key = (exists ? "E:" : "M:") + canon + "|" + raw;
                if (!seen.insert(dedup_key).second) return;
                DirectAssetRef r;
                r.raw_ref = raw;
                r.resolved_path = resolved;
                r.canonical_path = exists ? canon : "";
                r.role = role;
                r.exists = exists;
                out.push_back(std::move(r));
            }

            void collectJsonRefsRecursive(const Json &node,
                                          const std::string &parent_key,
                                          const std::string &base_dir,
                                          const std::string &asset_root,
                                          std::vector<DirectAssetRef> &out,
                                          std::unordered_set<std::string> &seen)
            {
                if (node.is_string())
                {
                    if (isNonPathTextKey(parent_key)) return;
                    const std::string val = node.get<std::string>();
                    if (isIgnoredRef(val)) return;
                    const bool explicit_key = isExplicitAssetKey(parent_key);
                    const bool known_ext = hasKnownAssetExtension(val);
                    if (!known_ext)
                    {
                        // Explicit path keys with no extension (e.g. "path": "") are ignored unless they contain a slash.
                        if (!explicit_key || val.find('/') == std::string::npos) return;
                    }
                    bool exists = false;
                    const std::string resolved = resolveRefCandidate(val, base_dir, asset_root, exists);
                    // For non-explicit keys, only record if the extension is unambiguously an asset path.
                    if (!explicit_key && !exists && val.find('/') == std::string::npos && val.rfind("res://", 0) != 0)
                        return;
                    pushRef(out, seen, val, resolved, roleForPath(val, parent_key), exists);
                    return;
                }
                if (node.is_object())
                {
                    // Sprite sequence pattern expansion: {"pattern": "frame_%02d.png", "count": 4, "start": 0}
                    if (node.contains("pattern") && node["pattern"].is_string() &&
                        node.contains("count") && node["count"].is_number_integer())
                    {
                        const std::string pat = node["pattern"].get<std::string>();
                        const int count = std::clamp(node["count"].get<int>(), 0, 1024);
                        const int start = node.contains("start") && node["start"].is_number_integer()
                                              ? node["start"].get<int>() : 0;
                        const size_t pct = pat.find('%');
                        if (pct != std::string::npos && pct + 1 < pat.size())
                        {
                            size_t end = pct + 1;
                            while (end < pat.size() && std::isdigit((unsigned char)pat[end])) ++end;
                            if (end < pat.size() && pat[end] == 'd')
                            {
                                const int width = (end > pct + 1) ? std::atoi(pat.substr(pct + 1, end - pct - 1).c_str()) : 0;
                                const std::string pre = pat.substr(0, pct);
                                const std::string suf = pat.substr(end + 1);
                                for (int idx = 0; idx < count; ++idx)
                                {
                                    char num[32];
                                    if (width > 0) std::snprintf(num, sizeof(num), "%0*d", width, start + idx);
                                    else std::snprintf(num, sizeof(num), "%d", start + idx);
                                    const std::string fname = pre + num + suf;
                                    bool exists = false;
                                    const std::string resolved = resolveRefCandidate(fname, base_dir, asset_root, exists);
                                    pushRef(out, seen, fname, resolved, "Texture", exists);
                                }
                            }
                        }
                    }
                    for (auto it = node.begin(); it != node.end(); ++it)
                    {
                        const std::string &k = it.key();
                        if (k == "pattern" || k == "pipeline_draft") continue;
                        collectJsonRefsRecursive(it.value(), k, base_dir, asset_root, out, seen);
                    }
                }
                else if (node.is_array())
                {
                    for (const auto &el : node)
                        collectJsonRefsRecursive(el, parent_key, base_dir, asset_root, out, seen);
                }
            }

            // Lightweight comment- & string-aware Lua/JS tokenizer (read-only; never executes code).
            struct ScriptLexer
            {
                struct Tok
                {
                    std::string_view text;
                    bool is_string = false;
                };
                std::string_view src;
                bool js = false;

                Tok next()
                {
                    while (!src.empty())
                    {
                        const auto p2 = src.substr(0, 2);
                        const bool line_comment = (p2 == (js ? "//" : "--"));
                        if (line_comment) src.remove_prefix(2);
                        if (!js && !src.empty() && src.front() == '[')
                        {
                            const size_t eq_end = src.find_first_not_of('=', 1);
                            if (eq_end < src.size() && src[eq_end] == '[')
                            {
                                const std::string close = "]" + std::string(eq_end - 1, '=') + "]";
                                src.remove_prefix(eq_end + 1);
                                const size_t pos = src.find(close);
                                if (pos == std::string_view::npos) { src = {}; return {}; }
                                const auto val = src.substr(0, pos);
                                src.remove_prefix(pos + close.size());
                                if (line_comment) continue;
                                return {val, true};
                            }
                        }
                        if (line_comment || (js && p2 == "/*"))
                        {
                            const size_t end = line_comment ? src.find_first_of("\r\n") : src.find("*/", 2);
                            if (end == std::string_view::npos) { src = {}; return {}; }
                            src.remove_prefix(end + (line_comment ? 1 : 2));
                            continue;
                        }
                        const char c = src.front();
                        if (std::isspace((unsigned char)c)) { src.remove_prefix(1); continue; }
                        if (c == '\'' || c == '"' || (js && c == '`'))
                        {
                            size_t i = 1;
                            for (; i < src.size() && src[i] != c; ++i)
                                if (src[i] == '\\') ++i;
                            if (i >= src.size()) { src = {}; return {}; }
                            const auto val = src.substr(1, i - 1);
                            src.remove_prefix(i + 1);
                            return {val, true};
                        }
                        size_t n = 0;
                        while (n < src.size() && (std::isalnum((unsigned char)src[n]) || src[n] == '_' || (js && src[n] == '$')))
                            ++n;
                        if (!n) n = 1;
                        const auto tok = src.substr(0, n);
                        src.remove_prefix(n);
                        return {tok, false};
                    }
                    return {};
                }
            };

            bool normalizeModuleRef(std::string mod, bool js, std::string &out_rel)
            {
                if (mod.empty() || mod.size() > 200) return false;
                if (mod.find("${") != std::string::npos || mod.find('%') != std::string::npos) return false;
                if (mod.find_first_of(":\\") != std::string::npos) return false;
                const char *ext = js ? ".js" : ".lua";
                if (!js)
                {
                    if (endsWith(mod, ".lua")) mod.resize(mod.size() - 4);
                    for (char &c : mod)
                        if (c == '.') c = '/';
                }
                else
                {
                    while (mod.rfind("./", 0) == 0) mod.erase(0, 2);
                    if (endsWith(mod, ".js")) mod.resize(mod.size() - 3);
                }
                if (mod.empty() || mod.front() == '/' || mod.back() == '/' || mod.find("..") != std::string::npos)
                    return false;
                out_rel = mod + ext;
                return true;
            }

            void scanScriptRefs(const std::string &source_path,
                                const std::string &base_dir,
                                const std::string &asset_root,
                                bool is_js,
                                std::vector<DirectAssetRef> &out,
                                std::unordered_set<std::string> &seen)
            {
                std::string text;
                if (!ResourceIO::readFileTextDirect(source_path, text)) return;
                ScriptLexer lex{text, is_js};
                for (;;)
                {
                    const auto tok = lex.next();
                    if (!tok.is_string && tok.text.empty()) break;
                    if (!tok.is_string && tok.text == "require")
                    {
                        auto arg = lex.next();
                        const bool parens = !arg.is_string && arg.text == "(";
                        if (parens) arg = lex.next();
                        if (!arg.is_string) continue;
                        std::string mod_rel;
                        if (!normalizeModuleRef(std::string(arg.text), is_js, mod_rel)) continue;

                        std::string resolved;
                        bool exists = false;
                        const std::string under_scripts = "scripts/" + mod_rel;
                        if (!asset_root.empty() && ResourceIO::fileExists(ResourceIO::joinPath(asset_root, under_scripts)))
                        {
                            resolved = ResourceIO::joinPath(asset_root, under_scripts);
                            exists = true;
                        }
                        else
                        {
                            resolved = resolveRefCandidate(mod_rel, base_dir, asset_root, exists);
                            if (!exists && !asset_root.empty())
                                resolved = ResourceIO::joinPath(asset_root, under_scripts);
                        }
                        pushRef(out, seen, std::string(arg.text), resolved, "Script", exists);
                        continue;
                    }
                    if (tok.is_string)
                    {
                        const std::string val(tok.text);
                        if (isIgnoredRef(val) || val.find('%') != std::string::npos || val.find("${") != std::string::npos)
                            continue;
                        if (!hasKnownAssetExtension(val)) continue;
                        static const char *kPrefixes[] = {
                            "res://", "textures/", "audio/", "prefabs/", "models/",
                            "scenes/", "media/", "splats/", "fonts/", "materials/", "scripts/", "vfx/", "animations/", "ai/", "nav/"
                        };
                        bool has_prefix = false;
                        for (const char *pf : kPrefixes)
                            if (val.rfind(pf, 0) == 0) { has_prefix = true; break; }
                        if (!has_prefix) continue;
                        bool exists = false;
                        const std::string resolved = resolveRefCandidate(val, base_dir, asset_root, exists);
                        pushRef(out, seen, val, resolved, roleForPath(val), exists);
                    }
                }
            }

            bool readPngDimensions(const std::string &path, uint32_t &w, uint32_t &h)
            {
                std::ifstream fp(path, std::ios::binary);
                if (!fp.is_open()) return false;
                uint8_t hdr[24] = {};
                fp.read(reinterpret_cast<char *>(hdr), 24);
                if (fp.gcount() < 24) return false;
                static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
                if (std::memcmp(hdr, kSig, 8) != 0) return false;
                w = (uint32_t(hdr[16]) << 24) | (uint32_t(hdr[17]) << 16) | (uint32_t(hdr[18]) << 8) | uint32_t(hdr[19]);
                h = (uint32_t(hdr[20]) << 24) | (uint32_t(hdr[21]) << 16) | (uint32_t(hdr[22]) << 8) | uint32_t(hdr[23]);
                return w > 0 && h > 0 && w <= 32768 && h <= 32768;
            }

            uint64_t safeFileSize(const std::string &path)
            {
                std::error_code ec;
                const auto sz = fs::file_size(fs::u8path(path), ec);
                return ec ? 0ull : (uint64_t)sz;
            }
        } // namespace

        const char *closureCategoryForType(ImportResourceType type)
        {
            if (isImageImportType(type) || type == ImportResourceType::Ktx2 || type == ImportResourceType::SpriteSequence) return "Textures";
            if (isModelImportType(type)) return "Models";
            switch (type)
            {
            case ImportResourceType::AudioStream:
            case ImportResourceType::AudioBusLayout: return "Audio";
            case ImportResourceType::VideoStream: return "Video";
            case ImportResourceType::ScriptAsset: return "Scripts";
            case ImportResourceType::JsonScene:
            case ImportResourceType::MaterialAsset: return "Scenes & Prefabs";
            case ImportResourceType::FontSDF: return "Fonts";
            case ImportResourceType::GaussianSplat: return "Splats";
            default: return "Other";
            }
        }

        void estimateAssetFootprint(const std::string &physical_path,
                                    ImportResourceType type,
                                    uint64_t disk_bytes,
                                    const Json &metadata,
                                    uint64_t &out_cpu_bytes,
                                    uint64_t &out_gpu_bytes)
        {
            out_cpu_bytes = disk_bytes;
            out_gpu_bytes = 0;

            if (ResourceIO::pathExtension(physical_path) == "gvt")
            {
                GVT::Source index;
                if (index.open(physical_path))
                {
                    out_cpu_bytes = index.entries.size() * (sizeof(GVT::Entry) + 1);
                    out_gpu_bytes = GVT::AtlasBytes;
                }
                return;
            }
            if (isImageImportType(type))
            {
                uint32_t w = 0, h = 0, layers = 1;
                bool is_hdr = (ResourceIO::pathExtension(physical_path) == "hdr");
                if (metadata.is_object())
                {
                    w = metadata.value("width", metadata.value("source_width", 0u));
                    h = metadata.value("height", metadata.value("source_height", 0u));
                    layers = std::max(1u, metadata.value("layers", 1u));
                    is_hdr = metadata.value("source_hdr", is_hdr);
                }
                if ((w == 0 || h == 0) && ResourceIO::pathExtension(physical_path) == "png")
                    readPngDimensions(physical_path, w, h);
                if (w > 0 && h > 0)
                {
                    const uint64_t bpp = is_hdr ? 16ull : 4ull;
                    const uint64_t raw = (uint64_t)w * h * layers * bpp;
                    out_cpu_bytes = raw;
                    out_gpu_bytes = (type == ImportResourceType::Image || type == ImportResourceType::BitMap)
                                        ? 0ull
                                        : (raw + raw / 3ull); // account for mipmap chain
                }
                else
                {
                    out_cpu_bytes = disk_bytes * 4ull;
                    out_gpu_bytes = disk_bytes * 5ull;
                }
                return;
            }
            if (isModelImportType(type))
            {
                out_cpu_bytes = disk_bytes * 2ull;
                out_gpu_bytes = (disk_bytes * 3ull) / 2ull;
                return;
            }
            if (type == ImportResourceType::AudioStream)
            {
                if (metadata.is_object() && metadata.contains("duration_sec") && metadata.contains("sample_rate"))
                {
                    const double dur = std::max(0.0, metadata.value("duration_sec", 0.0));
                    const double sr = std::max(8000.0, metadata.value("sample_rate", 48000.0));
                    out_cpu_bytes = (uint64_t)std::llround(dur * sr) * 8ull; // StereoFrame (2x float32)
                }
                else
                {
                    const std::string ext = ResourceIO::pathExtension(physical_path);
                    out_cpu_bytes = (ext == "wav") ? (disk_bytes * 2ull) : (disk_bytes * 10ull);
                }
                out_gpu_bytes = 0;
                return;
            }
            if (type == ImportResourceType::VideoStream)
            {
                uint32_t w = 640, h = 360;
                if (metadata.is_object())
                {
                    w = std::max(1u, metadata.value("width", 640u));
                    h = std::max(1u, metadata.value("height", 360u));
                }
                const uint64_t frame_bytes = (uint64_t)w * h * 4ull;
                out_cpu_bytes = frame_bytes * 4ull; // decode ring
                out_gpu_bytes = frame_bytes;        // active uploaded video texture
                return;
            }
            if (type == ImportResourceType::FontSDF)
            {
                out_cpu_bytes = disk_bytes;
                out_gpu_bytes = 1024ull * 1024ull * 4ull; // 1024x1024 RGBA8 SDF atlas
                return;
            }
            if (type == ImportResourceType::GaussianSplat)
            {
                out_cpu_bytes = disk_bytes;
                out_gpu_bytes = disk_bytes;
                return;
            }
        }

        std::vector<DirectAssetRef> scanJsonDocumentRefs(const Json &doc,
                                                         const std::string &base_dir,
                                                         const std::string &asset_root)
        {
            std::vector<DirectAssetRef> out;
            std::unordered_set<std::string> seen;
            collectJsonRefsRecursive(doc, "", base_dir, asset_root, out, seen);
            return out;
        }

        std::vector<DirectAssetRef> scanAssetDirectRefs(const std::string &source_path,
                                                        const std::string &asset_root)
        {
            std::vector<DirectAssetRef> out;
            std::unordered_set<std::string> seen;
            if (source_path.empty() || !ResourceIO::fileExists(source_path)) return out;

            const std::string ext = ResourceIO::pathExtension(source_path);
            const std::string dir = ResourceIO::pathDirectory(source_path);
            const std::string self_canon = ResourceIO::canonicalPathIdentity(source_path);

            if (ext == "gltf")
            {
                std::string text;
                if (ResourceIO::readFileTextDirect(source_path, text))
                {
                    Json j = Json::parse(text, nullptr, false);
                    if (j.is_object())
                    {
                        auto scanUriArr = [&](const char *field, const char *role)
                        {
                            if (!j.contains(field) || !j[field].is_array()) return;
                            for (const auto &item : j[field])
                            {
                                if (!item.is_object() || !item.contains("uri") || !item["uri"].is_string()) continue;
                                const std::string uri = item["uri"].get<std::string>();
                                if (isIgnoredRef(uri)) continue;
                                bool exists = false;
                                const std::string resolved = resolveRefCandidate(uri, dir, asset_root, exists);
                                pushRef(out, seen, uri, resolved, role, exists);
                            }
                        };
                        scanUriArr("buffers", "Buffer");
                        scanUriArr("images", "Texture");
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
                        const std::string t = trimWs(line);
                        if (t.rfind("mtllib ", 0) == 0)
                        {
                            const std::string mtl_rel = trimWs(t.substr(7));
                            bool exists = false;
                            const std::string mtl_path = resolveRefCandidate(mtl_rel, dir, asset_root, exists);
                            pushRef(out, seen, mtl_rel, mtl_path, "Material", exists);
                        }
                    }
                }
            }
            else if (ext == "mtl")
            {
                std::string text;
                if (ResourceIO::readFileTextDirect(source_path, text))
                {
                    std::istringstream ss(text);
                    std::string line;
                    while (std::getline(ss, line))
                    {
                        const std::string mt = trimWs(line);
                        if (mt.rfind("map_", 0) == 0 || mt.rfind("bump ", 0) == 0 || mt.rfind("norm ", 0) == 0)
                        {
                            const size_t sp = mt.find_last_of(" \t");
                            if (sp != std::string::npos && sp + 1 < mt.size())
                            {
                                const std::string tex = mt.substr(sp + 1);
                                bool exists = false;
                                const std::string tp = resolveRefCandidate(tex, dir, asset_root, exists);
                                pushRef(out, seen, tex, tp, "Texture", exists);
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
                    Json j = Json::parse(text, nullptr, false);
                    if (!j.is_discarded())
                        collectJsonRefsRecursive(j, "", dir, asset_root, out, seen);
                }
            }
            else if (ext == "lua" || ext == "js")
            {
                scanScriptRefs(source_path, dir, asset_root, ext == "js", out, seen);
            }

            out.erase(std::remove_if(out.begin(), out.end(), [&](const DirectAssetRef &r) {
                          return r.exists && !self_canon.empty() && r.canonical_path == self_canon;
                      }),
                      out.end());
            return out;
        }

        namespace
        {
            void finalizeClosureReport(DependencyClosureReport &report,
                                       const std::unordered_map<std::string, size_t> &canon_to_idx)
            {
                // Populate referenced_by from edges
                std::unordered_map<std::string, size_t> vpath_to_idx;
                for (size_t i = 0; i < report.nodes.size(); ++i)
                    vpath_to_idx[report.nodes[i].virtual_path] = i;
                for (const auto &e : report.edges)
                {
                    auto it = vpath_to_idx.find(e.to_path);
                    if (it != vpath_to_idx.end())
                    {
                        auto &rb = report.nodes[it->second].referenced_by;
                        if (std::find(rb.begin(), rb.end(), e.from_path) == rb.end())
                            rb.push_back(e.from_path);
                    }
                }

                // Detect cycles via 3-color DFS over closure nodes
                const size_t n = report.nodes.size();
                std::vector<std::vector<size_t>> adj(n);
                for (const auto &e : report.edges)
                {
                    auto it_u = vpath_to_idx.find(e.from_path);
                    auto it_v = vpath_to_idx.find(e.to_path);
                    if (it_u != vpath_to_idx.end() && it_v != vpath_to_idx.end())
                        adj[it_u->second].push_back(it_v->second);
                }
                std::vector<int> color(n, 0);
                std::vector<size_t> stack;
                std::set<std::string> seen_cycles;
                std::function<void(size_t)> dfs = [&](size_t u) {
                    color[u] = 1;
                    stack.push_back(u);
                    for (size_t v : adj[u])
                    {
                        if (color[v] == 1)
                        {
                            auto it = std::find(stack.begin(), stack.end(), v);
                            if (it != stack.end())
                            {
                                std::vector<std::string> cyc;
                                std::string key;
                                for (; it != stack.end(); ++it)
                                {
                                    cyc.push_back(report.nodes[*it].virtual_path);
                                    key += report.nodes[*it].virtual_path + "->";
                                }
                                cyc.push_back(report.nodes[v].virtual_path);
                                key += report.nodes[v].virtual_path;
                                if (seen_cycles.insert(key).second)
                                    report.cycles.push_back(std::move(cyc));
                            }
                        }
                        else if (color[v] == 0)
                        {
                            dfs(v);
                        }
                    }
                    stack.pop_back();
                    color[u] = 2;
                };
                for (size_t i = 0; i < n; ++i)
                    if (color[i] == 0) dfs(i);

                // Aggregate category footprints & totals
                std::map<std::string, CategoryFootprint> cat_map;
                report.total_disk_bytes = 0;
                report.total_estimated_cpu_bytes = 0;
                report.total_estimated_gpu_bytes = 0;
                for (const auto &node : report.nodes)
                {
                    report.total_disk_bytes += node.disk_bytes;
                    report.total_estimated_cpu_bytes += node.estimated_cpu_bytes;
                    report.total_estimated_gpu_bytes += node.estimated_gpu_bytes;
                    const std::string cat = closureCategoryForType(node.import_type);
                    auto &cf = cat_map[cat];
                    cf.category = cat;
                    cf.count += 1;
                    cf.disk_bytes += node.disk_bytes;
                    cf.estimated_cpu_bytes += node.estimated_cpu_bytes;
                    cf.estimated_gpu_bytes += node.estimated_gpu_bytes;
                }
                report.categories.clear();
                for (auto &kv : cat_map) report.categories.push_back(std::move(kv.second));
                std::sort(report.categories.begin(), report.categories.end(),
                          [](const CategoryFootprint &a, const CategoryFootprint &b) {
                              return (a.estimated_gpu_bytes + a.estimated_cpu_bytes) >
                                     (b.estimated_gpu_bytes + b.estimated_cpu_bytes);
                          });
                report.complete = report.complete && report.missing.empty();
                (void)canon_to_idx;
            }
        } // namespace

        DependencyClosureReport computeDependencyClosure(const AssetPipeline *pipeline,
                                                         const std::vector<std::string> &root_paths,
                                                         const std::string &asset_root_override)
        {
            DependencyClosureReport report;
            const std::string asset_root = !asset_root_override.empty()
                                               ? asset_root_override
                                               : (pipeline ? pipeline->assetRoot() : "");

            std::unordered_map<std::string, size_t> canon_to_idx;
            std::queue<size_t> bfs;

            auto ensureNode = [&](const std::string &phys, uint32_t depth) -> size_t {
                const std::string canon = ResourceIO::canonicalPathIdentity(phys);
                auto it = canon_to_idx.find(canon);
                if (it != canon_to_idx.end()) return it->second;

                ClosureNode node;
                node.canonical_path = canon;
                node.physical_path = phys;
                node.depth = depth;
                node.disk_bytes = safeFileSize(phys);

                const AssetRecord *rec = pipeline ? pipeline->findAsset(phys) : nullptr;
                if (rec)
                {
                    node.virtual_path = rec->virtual_path;
                    node.import_type = rec->import_type;
                    estimateAssetFootprint(phys, rec->import_type, node.disk_bytes, rec->metadata,
                                           node.estimated_cpu_bytes, node.estimated_gpu_bytes);
                }
                else
                {
                    node.virtual_path = pipeline ? pipeline->toVirtualPath(phys) : phys;
                    node.import_type = defaultImportTypeForPath(phys);
                    estimateAssetFootprint(phys, node.import_type, node.disk_bytes, Json::object(),
                                           node.estimated_cpu_bytes, node.estimated_gpu_bytes);
                }
                const size_t idx = report.nodes.size();
                report.nodes.push_back(std::move(node));
                canon_to_idx[canon] = idx;
                bfs.push(idx);
                return idx;
            };

            for (const std::string &root : root_paths)
            {
                if (root.empty()) continue;
                bool exists = false;
                std::string phys = pipeline ? pipeline->resolvePhysicalPath(root) : "";
                if (!phys.empty() && ResourceIO::fileExists(phys))
                    exists = true;
                else
                    phys = resolveRefCandidate(root, "", asset_root, exists);

                if (!exists)
                {
                    report.complete = false;
                    report.missing.push_back({"<root>", root, phys, roleForPath(root)});
                    report.roots.push_back(root);
                    continue;
                }
                const size_t idx = ensureNode(phys, 0);
                report.roots.push_back(report.nodes[idx].virtual_path);
            }

            while (!bfs.empty())
            {
                const size_t u = bfs.front();
                bfs.pop();
                const std::string u_phys = report.nodes[u].physical_path;
                const std::string u_vpath = report.nodes[u].virtual_path;
                const uint32_t u_depth = report.nodes[u].depth;

                const auto refs = scanAssetDirectRefs(u_phys, asset_root);
                for (const auto &ref : refs)
                {
                    if (!ref.exists)
                    {
                        report.missing.push_back({u_vpath, ref.raw_ref, ref.resolved_path, ref.role});
                        continue;
                    }
                    const size_t v = ensureNode(ref.resolved_path, u_depth + 1);
                    const std::string v_vpath = report.nodes[v].virtual_path;
                    auto &ddeps = report.nodes[u].direct_deps;
                    if (std::find(ddeps.begin(), ddeps.end(), v_vpath) == ddeps.end())
                        ddeps.push_back(v_vpath);
                    report.edges.push_back({u_vpath, v_vpath, ref.role});
                }
            }

            finalizeClosureReport(report, canon_to_idx);
            return report;
        }

        DependencyClosureReport computeLiveSceneClosure(Engine &engine, const std::string &scene_label)
        {
            const AssetPipeline *pipeline = engine.hasAssets() ? &engine.assets() : nullptr;
            const std::string asset_root = pipeline ? pipeline->assetRoot() : engine.config().asset_dir;
            const std::string scene_text = Scene::saveToText(engine, asset_root, scene_label, 0);
            const Json doc = Json::parse(scene_text, nullptr, false);
            if (doc.is_discarded())
            {
                DependencyClosureReport empty;
                empty.complete = false;
                return empty;
            }

            const auto direct_refs = scanJsonDocumentRefs(doc, asset_root, asset_root);
            std::vector<std::string> roots;
            std::vector<MissingReference> root_missing;
            for (const auto &ref : direct_refs)
            {
                if (ref.exists)
                    roots.push_back(ref.resolved_path);
                else
                    root_missing.push_back({scene_label, ref.raw_ref, ref.resolved_path, ref.role});
            }
            DependencyClosureReport report = computeDependencyClosure(pipeline, roots, asset_root);
            for (auto &m : root_missing) report.missing.push_back(std::move(m));
            report.complete = report.missing.empty();
            return report;
        }

        std::vector<std::string> computeReverseDependents(const AssetPipeline &pipeline,
                                                          const std::string &target_path)
        {
            std::vector<std::string> out;
            const std::string target_phys = pipeline.resolvePhysicalPath(target_path);
            const std::string target_canon = ResourceIO::canonicalPathIdentity(target_phys.empty() ? target_path : target_phys);
            if (target_canon.empty()) return out;

            const auto all = pipeline.listAssets();
            std::unordered_map<std::string, std::string> canon_to_vpath;
            std::unordered_map<std::string, std::vector<std::string>> rev;
            for (const auto &rec : all)
            {
                canon_to_vpath[rec.canonical_path] = rec.virtual_path;
                for (const auto &dep : rec.dependencies)
                    rev[dep].push_back(rec.canonical_path);
            }

            std::unordered_set<std::string> visited;
            std::queue<std::string> q;
            visited.insert(target_canon);
            q.push(target_canon);
            while (!q.empty())
            {
                const std::string cur = q.front();
                q.pop();
                auto it = rev.find(cur);
                if (it == rev.end()) continue;
                for (const std::string &parent : it->second)
                {
                    if (!visited.insert(parent).second) continue;
                    auto vit = canon_to_vpath.find(parent);
                    if (vit != canon_to_vpath.end()) out.push_back(vit->second);
                    q.push(parent);
                }
            }
            std::sort(out.begin(), out.end());
            return out;
        }

        UnusedAssetReport findUnusedAssets(const AssetPipeline &pipeline,
                                           const std::vector<std::string> &root_scenes)
        {
            UnusedAssetReport report;
            const auto all = pipeline.listAssets();
            report.total_indexed_assets = all.size();

            std::vector<std::string> roots = root_scenes;
            if (roots.empty())
            {
                for (const auto &rec : all)
                {
                    if (rec.import_type == ImportResourceType::JsonScene || endsWith(toLowerStr(rec.virtual_path), ".scene.json"))
                        roots.push_back(rec.virtual_path);
                }
            }
            report.root_scenes = roots;

            const DependencyClosureReport closure = computeDependencyClosure(&pipeline, roots);
            std::unordered_set<std::string> used_canon;
            for (const auto &n : closure.nodes) used_canon.insert(n.canonical_path);
            report.referenced_assets = used_canon.size();

            for (const auto &rec : all)
            {
                if (used_canon.count(rec.canonical_path) == 0)
                {
                    report.unused_virtual_paths.push_back(rec.virtual_path);
                    report.reclaimable_disk_bytes += rec.source_size;
                }
            }
            std::sort(report.unused_virtual_paths.begin(), report.unused_virtual_paths.end());
            return report;
        }

        Json DependencyClosureReport::toJson() const
        {
            Json j;
            j["complete"] = complete;
            j["roots"] = roots;
            j["node_count"] = nodes.size();
            j["edge_count"] = edges.size();
            j["missing_count"] = missing.size();
            j["cycle_count"] = cycles.size();
            j["total_disk_bytes"] = total_disk_bytes;
            j["total_estimated_cpu_bytes"] = total_estimated_cpu_bytes;
            j["total_estimated_gpu_bytes"] = total_estimated_gpu_bytes;

            Json jcats = Json::array();
            for (const auto &c : categories)
            {
                jcats.push_back({
                    {"category", c.category},
                    {"count", c.count},
                    {"disk_bytes", c.disk_bytes},
                    {"estimated_cpu_bytes", c.estimated_cpu_bytes},
                    {"estimated_gpu_bytes", c.estimated_gpu_bytes},
                });
            }
            j["categories"] = std::move(jcats);

            Json jnodes = Json::array();
            for (const auto &n : nodes)
            {
                jnodes.push_back({
                    {"virtual_path", n.virtual_path},
                    {"import_type", importResourceTypeId(n.import_type)},
                    {"depth", n.depth},
                    {"disk_bytes", n.disk_bytes},
                    {"estimated_cpu_bytes", n.estimated_cpu_bytes},
                    {"estimated_gpu_bytes", n.estimated_gpu_bytes},
                    {"direct_deps", n.direct_deps},
                    {"referenced_by", n.referenced_by},
                });
            }
            j["nodes"] = std::move(jnodes);

            Json jmissing = Json::array();
            for (const auto &m : missing)
            {
                jmissing.push_back({
                    {"from", m.from_path},
                    {"raw_ref", m.raw_ref},
                    {"resolved_path", m.resolved_path},
                    {"role", m.role},
                });
            }
            j["missing"] = std::move(jmissing);
            j["cycles"] = cycles;
            return j;
        }

        Json UnusedAssetReport::toJson() const
        {
            return Json{
                {"root_scenes", root_scenes},
                {"total_indexed_assets", total_indexed_assets},
                {"referenced_assets", referenced_assets},
                {"unused_count", unused_virtual_paths.size()},
                {"reclaimable_disk_bytes", reclaimable_disk_bytes},
                {"unused_virtual_paths", unused_virtual_paths},
            };
        }
    } // namespace Assets
} // namespace Genesis
