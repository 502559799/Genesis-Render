/*
 * Genesis Render Editor - GENPKG01 Runtime Asset Package (.gpkg) Exporter & Importer
 */
#include "editor/bridge/package_exporter.hpp"

#include "assets/asset_pipeline.hpp"
#include "assets/resource_closure.hpp"
#include "game/project_manifest.hpp"
#include "json.hpp"
#include "scene/scene_loader.hpp"
#include "resource/asset_package.hpp"
#include "script/js_system.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            namespace fs = std::filesystem;
            using Json = nlohmann::json;

            void writeU32LE(std::vector<uint8_t> &buf, uint32_t v)
            {
                buf.push_back((uint8_t)(v & 0xFFu));
                buf.push_back((uint8_t)((v >> 8) & 0xFFu));
                buf.push_back((uint8_t)((v >> 16) & 0xFFu));
                buf.push_back((uint8_t)((v >> 24) & 0xFFu));
            }

            std::string sanitizeSlug(std::string s)
            {
                for (char &c : s)
                {
                    if (!(std::isalnum((unsigned char)c) || c == '-' || c == '_'))
                        c = '_';
                }
                if (s.empty()) s = "genesis_scene_pkg";
                return s;
            }

            std::string toLower(std::string s)
            {
                std::transform(s.begin(), s.end(), s.begin(),
                               [](unsigned char c) { return (char)std::tolower(c); });
                return s;
            }

            bool isAlreadyCompressedExt(const std::string &path)
            {
                const std::string ext = toLower(fs::path(path).extension().string());
                return ext == ".gvt" || ext == ".png" || ext == ".ktx2" || ext == ".jpg" || ext == ".jpeg" || ext == ".mp3" || ext == ".ogg" ||
                       ext == ".spz" || ext == ".mp4" || ext == ".webm" || ext == ".mov" || ext == ".mkv";
            }

            // Resolves a texture/model/script/audio path via AssetPipeline or `asset_root`,
            // copies it into `staging_dir/<pkg_rel>` and returns `<pkg_rel>`.
            std::string stageAssetFile(const Engine &engine,
                                       const std::string &raw_ref,
                                       const std::string &asset_root,
                                       const fs::path &staging_dir,
                                       const std::string &default_subdir,
                                       std::set<std::string> &copied_rel_paths)
            {
                if (raw_ref.empty() || raw_ref.rfind("builtin:", 0) == 0 || raw_ref.rfind("rt:", 0) == 0)
                    return raw_ref;

                std::error_code ec;
                std::string phys = raw_ref;
                if (raw_ref.rfind("res://", 0) == 0)
                    phys = (fs::path(asset_root) / raw_ref.substr(6)).string();
                else if (raw_ref.rfind("ext://", 0) == 0)
                    phys = raw_ref.substr(6);
                else if (!asset_root.empty() && !fs::path(raw_ref).is_absolute())
                {
                    const fs::path cand = fs::path(asset_root) / raw_ref;
                    if (fs::is_regular_file(cand, ec)) phys = cand.string();
                    else if (engine.hasAssets()) phys = engine.assets().resolvePhysicalPath(raw_ref);
                }
                if (!fs::is_regular_file(phys, ec)) return {};

                std::string pkg_rel;
                if (!asset_root.empty())
                {
                    fs::path rel = fs::relative(fs::path(phys), fs::path(asset_root), ec);
                    if (!ec && !rel.empty() && rel.generic_string().rfind("..", 0) != 0 &&
                        rel.generic_string().rfind(".genesis/", 0) != 0)
                        pkg_rel = rel.generic_string();
                }
                if (pkg_rel.empty())
                {
                    // Keep siblings together, but never alias equally named files from two external folders.
                    const auto parent = fs::path(ResourceIO::canonicalPathIdentity(phys)).parent_path();
                    const auto id = Assets::hexUid64(Assets::fnv1a64String(parent.generic_string()));
                    pkg_rel = default_subdir + "/" + id + "/" + fs::path(phys).filename().string();
                }

                if (!copied_rel_paths.count(pkg_rel))
                {
                    const fs::path dst = staging_dir / pkg_rel;
                    fs::create_directories(dst.parent_path(), ec);
                    if (!fs::copy_file(phys, dst, fs::copy_options::overwrite_existing, ec)) return {};
                    copied_rel_paths.insert(pkg_rel);

                    // If this is a multi-file `.gltf`, also copy sibling `.bin` and texture files in its folder
                    if (toLower(fs::path(phys).extension().string()) == ".gltf")
                    {
                        const fs::path src_parent = fs::path(phys).parent_path();
                        const fs::path dst_parent = dst.parent_path();
                        // Preserve relative paths of referenced KTX2 maps, including
                        // textures/ subfolders. Never copy unreferenced texture archives.
                        for (const auto &ref : Assets::scanAssetDirectRefs(phys, asset_root))
                        {
                            if (!ref.exists || ResourceIO::pathExtension(ref.raw_ref) != "ktx2") continue;
                            const auto rel = (fs::path(pkg_rel).parent_path() / ref.raw_ref).lexically_normal();
                            if (rel.empty() || rel.is_absolute() || *rel.begin() == "..") return {};
                            auto src_rel = fs::relative(ref.canonical_path, asset_root.empty() ? src_parent : fs::path(asset_root), ec);
                            if (ec || src_rel.empty() || *src_rel.begin() == "..")
                            {
                                src_rel = fs::relative(ref.canonical_path, src_parent, ec);
                                if (ec || src_rel.empty() || *src_rel.begin() == "..") return {};
                            }
                            if (copied_rel_paths.count(rel.generic_string())) continue;
                            fs::create_directories((staging_dir / rel).parent_path(), ec);
                            if (ec || !fs::copy_file(ref.canonical_path, staging_dir / rel, fs::copy_options::none, ec)) return {};
                            copied_rel_paths.insert(rel.generic_string());
                        }
                        for (const auto &sib : fs::directory_iterator(src_parent, ec))
                        {
                            if (ec || !sib.is_regular_file()) continue;
                            const std::string sext = toLower(sib.path().extension().string());
                            if (sext == ".bin" || sext == ".png" || sext == ".jpg" || sext == ".jpeg")
                            {
                                const fs::path sdst = dst_parent / sib.path().filename();
                                fs::copy_file(sib.path(), sdst, fs::copy_options::overwrite_existing, ec);
                            }
                        }
                    }
                }
                return pkg_rel;
            }

            // Read literal dependencies without running project code. In particular,
            // comments and strings containing examples of require() are not calls.
            struct ScriptTokens
            {
                struct Token
                {
                    std::string_view text;
                    bool literal = false;
                };

                std::string_view source;
                bool js;
                bool unterminated = false;

                Token next()
                {
                    while (!source.empty())
                    {
                        const auto prefix = source.substr(0, 2);
                        const bool comment = prefix == (js ? "//" : "--");
                        if (comment) source.remove_prefix(2);
                        if (!js && !source.empty() && source.front() == '[')
                        {
                            // Lua long strings and block comments: [[...]], [=[...]=], ...
                            const auto end = source.find_first_not_of('=', 1);
                            if (end < source.size() && source[end] == '[')
                            {
                                const auto close = "]" + std::string(end - 1, '=') + "]";
                                source.remove_prefix(end + 1);
                                const auto pos = source.find(close);
                                if (pos == std::string_view::npos)
                                {
                                    unterminated = true;
                                    return {};
                                }
                                const auto value = source.substr(0, pos);
                                source.remove_prefix(pos + close.size());
                                if (comment) continue;
                                return {value, true};
                            }
                        }
                        if (comment || (js && prefix == "/*"))
                        {
                            const auto end = comment ? source.find_first_of("\r\n") : source.find("*/", 2);
                            if (end == std::string_view::npos)
                            {
                                unterminated = !comment;
                                return {};
                            }
                            source.remove_prefix(end + (comment ? 1 : 2));
                            continue;
                        }
                        const char c = source.front();
                        if (std::isspace((unsigned char)c))
                        {
                            source.remove_prefix(1);
                            continue;
                        }
                        if (c == '\'' || c == '"' || (js && c == '`'))
                        {
                            size_t i = 1;
                            for (; i < source.size() && source[i] != c; ++i)
                                if (source[i] == '\\') ++i;
                            if (i >= source.size())
                            {
                                unterminated = true;
                                return {};
                            }
                            const auto value = source.substr(1, i - 1);
                            source.remove_prefix(i + 1);
                            return {value, true};
                        }
                        size_t n = 0;
                        while (n < source.size() && (std::isalnum((unsigned char)source[n]) ||
                               source[n] == '_' || (js && source[n] == '$'))) ++n;
                        if (!n) n = 1;
                        const auto token = source.substr(0, n);
                        source.remove_prefix(n);
                        return {token};
                    }
                    return {};
                }
            };

            bool modulePath(std::string name, bool js, std::string &rel)
            {
                if (js)
                {
                    std::string key;
                    return name.find("${") == std::string::npos &&
                           Script::JSSystem::normalizeSafeModuleKey(name, rel, key);
                }
                // Match lua_reflection.cpp's private normalizeSafeModuleKey. Unlike
                // CommonJS, Lua does not strip a leading "./".
                if (name.empty() || name.size() > 200 || name.find_first_of(":\\") != std::string::npos)
                    return false;
                if (name.size() > 4 && name.compare(name.size() - 4, 4, ".lua") == 0)
                    name.resize(name.size() - 4);
                for (char &c : name)
                {
                    if ((unsigned char)c < 0x20) return false;
                    if (c == '.') c = '/';
                }
                if (name.front() == '/' || name.back() == '/' || name.find("//") != std::string::npos)
                    return false;
                rel = name + ".lua";
                return true;
            }

            // Resolve media before writing scene JSON. A package must not depend on
            // the editor's .genesis cache, even when exported before the first tick.
            struct MediaStager
            {
                Engine &engine;
                const fs::path &stage;
                const std::string &root;
                std::set<std::string> &copies;
                std::string &error;
                std::map<std::string, std::string> paths;
                std::map<std::string, std::string> sequences;
                std::set<std::string> scanned_scripts;
                std::set<std::string> checked_splats;

                // Keep the exact path the sandbox will request. Don't let a missing
                // dependency fall through to the editor's mounted assets or cwd.
                bool scriptDependency(const std::string &rel)
                {
                    std::error_code ec;
                    fs::path file(root);
                    for (const auto &part : fs::path(rel))
                    {
                        const auto name = part.string();
                        if (name.empty() || name.front() == '.' || name == "__pycache__" ||
                            name.find_first_of(":\\") != std::string::npos || name.find('\0') != std::string::npos)
                        {
                            error = "Unsafe script dependency: " + rel;
                            return false;
                        }
                        file /= part;
                        if (fs::is_symlink(fs::symlink_status(file, ec)) || ec)
                        {
                            error = "Missing or linked script dependency: " + rel;
                            return false;
                        }
                    }
                    if (!fs::is_regular_file(file, ec) || fs::hard_link_count(file, ec) != 1 ||
                        (!copies.count(rel) && fs::exists(stage / rel, ec)) ||
                        stageAssetFile(engine, "res://" + rel, root, stage, "scripts", copies) != rel)
                    {
                        error = "Cannot stage script dependency: " + rel;
                        return false;
                    }
                    return true;
                }

                bool script(Json &component)
                {
                    const bool js = component.value("language", "lua") == "js";
                    const auto ref = component.value("path", "");
                    std::vector<std::string> pending;
                    if (ref.empty())
                        pending.emplace_back(); // inline component
                    else
                    {
                        fs::path path = ref.rfind("res://", 0) == 0 || ref.rfind("ext://", 0) == 0
                                            ? ref.substr(6) : ref;
                        std::error_code ec;
                        if (path.is_absolute()) path = path.lexically_relative(fs::absolute(root, ec));
                        auto rel = path.generic_string();
                        while (rel.rfind("./", 0) == 0) rel.erase(0, 2);
                        if (ec || rel.rfind("scripts/", 0) != 0 ||
                            toLower(path.extension().string()) != (js ? ".js" : ".lua"))
                        {
                            error = "Expected a project script under scripts/: " + ref;
                            return false;
                        }
                        component["path"] = rel;
                        pending.push_back(rel);
                    }

                    // Follow only the reachable module graph; shared imports and
                    // cycles need no additional copies or recursive stack frames.
                    while (!pending.empty())
                    {
                        const auto rel = std::move(pending.back());
                        pending.pop_back();
                        std::string source;
                        if (rel.empty()) source = component.value("code", "");
                        else
                        {
                            if (!scanned_scripts.insert(rel).second) continue;
                            if (!scriptDependency(rel)) return false;
                            if (!ResourceIO::readFileTextDirect((stage / rel).string(), source))
                            {
                                error = "Cannot read staged script: " + rel;
                                return false;
                            }
                        }
                        const std::string location = rel.empty() ? "inline script" : rel;
                        ScriptTokens tokens{source, js};
                        for (;;)
                        {
                            const auto token = tokens.next();
                            if (!token.literal && token.text.empty()) break;
                            if (token.literal)
                            {
                                // The platformer passes these paths through Lua data
                                // tables as well as drawTexture/playFile calls.
                                const bool texture = token.text.substr(0, 9) == "textures/";
                                const bool audio = token.text.substr(0, 6) == "audio/";
                                const bool is_prefab = token.text.size() > 12 &&
                                                       token.text.substr(0, 8) == "prefabs/" &&
                                                       token.text.substr(token.text.size() - 12) == ".prefab.json";
                                const bool is_vfx = token.text.size() > 9 &&
                                                    token.text.substr(0, 4) == "vfx/" &&
                                                    token.text.substr(token.text.size() - 9) == ".vfx.json";
                                const bool is_anim = token.text.size() > 15 &&
                                                     token.text.substr(0, 11) == "animations/" &&
                                                     (token.text.substr(token.text.size() - 15) == ".animgraph.json" ||
                                                      (token.text.size() > 10 && token.text.substr(token.text.size() - 10) == ".anim.json"));
                                const bool is_bt = token.text.size() > 11 &&
                                                   token.text.substr(0, 3) == "ai/" &&
                                                   token.text.substr(token.text.size() - 8) == ".bt.json";
                                const bool is_nav = token.text.size() > 17 &&
                                                    token.text.substr(0, 4) == "nav/" &&
                                                    token.text.substr(token.text.size() - 13) == ".navmesh.json";
                                if (!texture && !audio && !is_prefab && !is_vfx && !is_anim && !is_bt && !is_nav) continue;
                                const std::string asset(token.text);
                                if (is_prefab)
                                {
                                    Json pref_ref = asset;
                                    if (!prefab(pref_ref)) return false;
                                    continue;
                                }
                                if (is_vfx)
                                {
                                    Json vfx_ref = asset;
                                    if (!vfxAsset(vfx_ref)) return false;
                                    continue;
                                }
                                if (is_anim)
                                {
                                    Json anim_ref = asset;
                                    if (!animGraphAsset(anim_ref)) return false;
                                    continue;
                                }
                                if (is_bt)
                                {
                                    Json bt_ref = asset;
                                    if (!jsonAsset(bt_ref, "ai/")) return false;
                                    continue;
                                }
                                if (is_nav)
                                {
                                    Json nav_ref = asset;
                                    if (!jsonAsset(nav_ref, "nav/")) return false;
                                    continue;
                                }
                                const auto ext = ResourceIO::pathExtension(asset);
                                const bool supported = texture ? (ext == "png" || ext == "ktx2" || ext == "jpg" || ext == "jpeg" || ext == "hdr")
                                                               : (ext == "wav" || ext == "mp3" || ext == "ogg");
                                if (supported && !scriptDependency(asset)) return false;
                                continue;
                            }
                            if (token.text != "require") continue;
                            auto arg = tokens.next();
                            const bool parens = !arg.literal && arg.text == "(";
                            if (parens) arg = tokens.next();
                            std::string module;
                            if (!arg.literal || (js && !parens) || (parens && tokens.next().text != ")") ||
                                !modulePath(std::string(arg.text), js, module))
                            {
                                error = "Expected a safe literal require in " + location + ": " + std::string(arg.text);
                                return false;
                            }
                            // The runtime tries scripts/<module>, then <module>.
                            // Only allow the latter if it is still inside scripts/.
                            auto dep = "scripts/" + module;
                            std::error_code ec;
                            if (module.rfind("scripts/", 0) == 0 &&
                                fs::symlink_status(fs::path(root) / dep, ec).type() == fs::file_type::not_found)
                                dep = module;
                            pending.push_back(std::move(dep));
                        }
                        if (tokens.unterminated)
                        {
                            error = "Unterminated string or comment in " + location;
                            return false;
                        }
                    }
                    return true;
                }

                std::string resolve(const std::string &ref, const fs::path &parent) const
                {
                    if (ref.empty() || fs::path(ref).is_absolute() || ref.rfind("builtin:", 0) == 0 ||
                        ref.rfind("rt:", 0) == 0) return ref;
                    if (ref.rfind("res://", 0) == 0) return (fs::path(root) / ref.substr(6)).string();
                    if (ref.rfind("ext://", 0) == 0) return ref.substr(6);
                    return (parent / ref).lexically_normal().string();
                }

                std::string copy(const std::string &file)
                {
                    if (file.empty() || file.rfind("builtin:", 0) == 0 || file.rfind("rt:", 0) == 0) return file;
                    const auto key = ResourceIO::canonicalPathIdentity(file);
                    auto it = paths.find(key);
                    if (it != paths.end()) return it->second;
                    const auto rel = "media/" + std::to_string(paths.size()) + "_" + fs::path(file).filename().string();
                    std::error_code ec;
                    fs::create_directories(stage / "media", ec);
                    if (!fs::copy_file(file, stage / rel, fs::copy_options::none, ec))
                    {
                        error = "Cannot stage media: " + file + " (" + ec.message() + ")";
                        return {};
                    }
                    copies.insert(rel);
                    return paths[key] = rel;
                }

                bool resource(Json &value, const std::string &folder = "textures")
                {
                    const auto ref = value.get<std::string>();
                    if (ref.empty() || ref.rfind("builtin:", 0) == 0 || ref.rfind("rt:", 0) == 0) return true;
                    // A sequence can also be assigned directly to an image slot. Stage the
                    // generated texture, not a manifest with missing loose source images.
                    if (folder == "textures" && engine.hasAssets())
                    {
                        const auto file = resolve(ref, root);
                        if (engine.assets().getAssetImportType(file) == Assets::ImportResourceType::SpriteSequence)
                        {
                            if (!engine.assets().reimport(file, &error)) return false;
                            const auto *rec = engine.assets().findAsset(file);
                            if (!rec || rec->artifact_path.empty())
                            {
                                error = "Missing sequence atlas: " + file;
                                return false;
                            }
                            value = copy(rec->artifact_path);
                            return error.empty();
                        }
                    }
                    const auto rel = stageAssetFile(engine, ref, root, stage, folder, copies);
                    if (rel.empty())
                    {
                        error = "Cannot stage " + folder + " asset: " + ref;
                        return false;
                    }
                    value = rel;
                    return true;
                }

                Json descriptor(const std::string &file)
                {
                    std::string text;
                    ResourceIO::readFileTextDirect(file, text);
                    Json doc = Json::parse(text, nullptr, false);
                    if (doc.is_object()) return doc;
                    error = "Invalid media descriptor: " + file;
                    return {};
                }

                bool sprite(Json &sp)
                {
                    if (sp.contains("texture") && !resource(sp["texture"])) return false;
                    std::string seq = resolve(sp.value("sequence", ""), root);
                    if (seq.empty()) return true;
                    const auto source = ResourceIO::canonicalPathIdentity(seq);
                    if (sequences.count(source))
                    {
                        sp["sequence"] = sequences.at(source);
                        return true;
                    }
                    // getAssetImportType also classifies new or external manifests not yet indexed.
                    if (engine.hasAssets() &&
                        engine.assets().getAssetImportType(seq) == Assets::ImportResourceType::SpriteSequence)
                    {
                        if (!engine.assets().reimport(seq, &error)) return false;
                        const auto *rec = engine.assets().findAsset(seq);
                        if (!rec || rec->secondary_artifact.empty())
                        {
                            error = "Missing sequence descriptor: " + seq;
                            return false;
                        }
                        seq = rec->secondary_artifact;
                    }
                    const auto descriptor_key = ResourceIO::canonicalPathIdentity(seq);
                    if (sequences.count(descriptor_key))
                    {
                        sp["sequence"] = sequences[source] = sequences.at(descriptor_key);
                        return true;
                    }
                    auto doc = descriptor(seq);
                    if (!error.empty()) return false;
                    if (!doc.contains("atlas") && doc.contains("sheet")) doc["atlas"] = doc["sheet"];
                    if (!doc.contains("atlas") && doc.contains("texture")) doc["atlas"] = doc["texture"];
                    if (!doc["atlas"].is_string() || doc["atlas"].get<std::string>().empty())
                    {
                        error = "Missing atlas in sequence: " + seq;
                        return false;
                    }
                    const auto atlas = copy(resolve(doc["atlas"].get<std::string>(), fs::path(seq).parent_path()));
                    if (!error.empty()) return false;
                    const Json packed = Assets::spriteSequenceDescriptor(doc, fs::path(atlas).filename().string());
                    const auto rel = "media/" + std::to_string(sequences.size()) + ".gseq.json";
                    const auto text = packed.dump();
                    if (copies.count(rel) || !ResourceIO::writeFile((stage / rel).string(), text.data(), text.size()))
                    {
                        error = "Cannot write packaged sequence: " + rel;
                        return false;
                    }
                    copies.insert(rel);
                    sequences[source] = sequences[descriptor_key] = rel;
                    sp["sequence"] = rel;
                    return true;
                }

                bool video(Json &v)
                {
                    auto file = resolve(v.value("path", ""), root);
                    auto poster = resolve(v.value("poster", ""), root);
                    if (file.size() >= 10 && file.compare(file.size()-10, 10, ".gvid.json") == 0)
                    {
                        auto doc = descriptor(file);
                        const auto parent = fs::path(file).parent_path();
                        if (!doc.is_object() || !doc["source"].is_string() || doc["source"] == "")
                        {
                            error = "Missing video source: " + file;
                            return false;
                        }
                        file = resolve(doc["source"].get<std::string>(), parent);
                        if (poster.empty() && doc["poster"].is_string())
                            poster = resolve(doc["poster"].get<std::string>(), parent);
                    }
                    if (!file.empty() && poster.empty() && engine.hasAssets())
                    {
                        auto *rec = engine.assets().findAsset(file);
                        if (rec && rec->import_type == Assets::ImportResourceType::VideoStream)
                        {
                            if (rec->state != Assets::ImportState::UpToDate || rec->secondary_artifact.empty())
                            {
                                if (!engine.assets().reimport(file, &error)) return false;
                                rec = engine.assets().findAsset(file);
                            }
                            if (rec) poster = rec->secondary_artifact;
                        }
                    }
                    v["path"] = copy(file);
                    v["poster"] = copy(poster);
                    return error.empty();
                }

                bool splat(Json &path)
                {
                    if (!path.is_string() || path.get_ref<const std::string &>().empty())
                    {
                        error = "Missing Gaussian splat asset path";
                        return false;
                    }
                    // Validate the actual staged bytes, never a possibly stale live renderer cache.
                    const auto file = resolve(path.get<std::string>(), root);
                    if (Assets::defaultImportTypeForPath(file) != Assets::ImportResourceType::GaussianSplat)
                    {
                        error = "Invalid Gaussian splat asset: " + file;
                        return false;
                    }
                    path = fs::absolute(file).lexically_normal().string();
                    if (!resource(path, "splats")) return false;
                    const auto rel = path.get<std::string>();
                    if (!checked_splats.insert(rel).second) return true;
                    Gaussian::GaussianSplatCloud check;
                    return check.load((stage / rel).string(), &error);
                }

                bool stageSplatComponent(Json &comps)
                {
                    if (!comps.contains("gaussian_splat") && !comps.contains("gaussian")) return true;
                    auto &gs = comps[comps.contains("gaussian_splat") ? "gaussian_splat" : "gaussian"];
                    if (!gs.is_object()) { error = "Invalid Gaussian splat component"; return false; }
                    return splat(gs[gs.contains("path") ? "path" : "source_path"]);
                }

                bool stageEntityAssets(Json &ej)
                {
                    if (ej.contains("prefab") && ej["prefab"].is_object() && ej["prefab"].contains("source") &&
                        ej["prefab"]["source"].is_string())
                    {
                        if (!prefab(ej["prefab"]["source"])) return false;
                        if (ej["prefab"].contains("overrides") && ej["prefab"]["overrides"].is_object())
                        {
                            for (auto it = ej["prefab"]["overrides"].begin(); it != ej["prefab"]["overrides"].end(); ++it)
                                if (it.value().is_object() && !stageEntityAssets(it.value())) return false;
                        }
                    }
                    if (ej.contains("mesh") && ej["mesh"].is_object() && ej["mesh"].contains("model"))
                    {
                        const auto ref = ej["mesh"]["model"].get<std::string>();
                        auto model = stageAssetFile(engine, ref, root, stage, "models", copies);
                        if (!copies.count(model) && ej["mesh"].contains("fallback_model"))
                            model = stageAssetFile(engine, ej["mesh"]["fallback_model"].get<std::string>(), root, stage, "models", copies);
                        ej["mesh"].erase("fallback_model");
                        std::error_code ec;
                        if (!copies.count(model) || !fs::is_regular_file(stage / model, ec))
                        {
                            error = "Cannot stage model: " + ref;
                            return false;
                        }
                        ej["mesh"]["model"] = model;
                    }
                    if (!ej.contains("components") || !ej["components"].is_object()) return true;
                    Json &comps = ej["components"];
                    if (!stageSplatComponent(comps)) return false;
                    if (comps.contains("prefab") && comps["prefab"].is_object() && comps["prefab"].contains("source") &&
                        comps["prefab"]["source"].is_string())
                    {
                        if (!prefab(comps["prefab"]["source"])) return false;
                    }
                    if (comps.contains("environment") && comps["environment"].contains("hdr") &&
                        !resource(comps["environment"]["hdr"])) return false;
                    if (comps.contains("particle_emitter") && comps["particle_emitter"].contains("texture") &&
                        !resource(comps["particle_emitter"]["texture"])) return false;
                    if (comps.contains("particle_emitter") && comps["particle_emitter"].contains("vfx_asset") &&
                        comps["particle_emitter"]["vfx_asset"].is_string() &&
                        !comps["particle_emitter"]["vfx_asset"].get<std::string>().empty() &&
                        !vfxAsset(comps["particle_emitter"]["vfx_asset"])) return false;
                    if (comps.contains("trail_renderer") && comps["trail_renderer"].contains("texture") &&
                        !resource(comps["trail_renderer"]["texture"])) return false;
                    if (comps.contains("animation_tree") && comps["animation_tree"].is_object() &&
                        comps["animation_tree"].contains("graph") && comps["animation_tree"]["graph"].is_string() &&
                        !comps["animation_tree"]["graph"].get<std::string>().empty() &&
                        !animGraphAsset(comps["animation_tree"]["graph"])) return false;
                    if (comps.contains("animation_player") && comps["animation_player"].is_object() &&
                        comps["animation_player"].contains("clips") && comps["animation_player"]["clips"].is_array())
                    {
                        for (Json &cj : comps["animation_player"]["clips"])
                            if (cj.is_string() && !cj.get<std::string>().empty() && !jsonAsset(cj, "animations/"))
                                return false;
                    }
                    if (comps.contains("behavior_tree") && comps["behavior_tree"].is_object() &&
                        comps["behavior_tree"].contains("tree") && comps["behavior_tree"]["tree"].is_string() &&
                        !comps["behavior_tree"]["tree"].get<std::string>().empty() &&
                        !jsonAsset(comps["behavior_tree"]["tree"], "ai/")) return false;
                    if (comps.contains("nav_mesh") && comps["nav_mesh"].is_object() &&
                        comps["nav_mesh"].contains("navmesh_asset") && comps["nav_mesh"]["navmesh_asset"].is_string() &&
                        !comps["nav_mesh"]["navmesh_asset"].get<std::string>().empty() &&
                        !jsonAsset(comps["nav_mesh"]["navmesh_asset"], "nav/")) return false;
                    for (const auto *key : {"tilemap", "physics2d", "ui_widget"})
                        if (comps.contains(key) && comps[key].contains("texture") && !resource(comps[key]["texture"])) return false;
                    if (comps.contains("sprite") && !sprite(comps["sprite"])) return false;
                    if (comps.contains("video") && !video(comps["video"])) return false;
                    if (comps.contains("script") && !script(comps["script"])) return false;
                    for (const char *akey : {"audio_player", "audio_player_2d", "audio_player_3d"})
                    {
                        if (comps.contains(akey) && comps[akey].contains("stream") &&
                            !resource(comps[akey]["stream"], "audio")) return false;
                    }
                    return true;
                }

                bool prefab(Json &source_val)
                {
                    if (!source_val.is_string()) return true;
                    std::string ref = source_val.get<std::string>();
                    if (ref.empty()) return true;
                    const std::string file = resolve(ref, root);
                    std::error_code ec;
                    if (!fs::is_regular_file(file, ec))
                    {
                        error = "Missing prefab asset: " + ref;
                        return false;
                    }
                    const auto key = ResourceIO::canonicalPathIdentity(file);
                    if (auto it = paths.find(key); it != paths.end())
                    {
                        source_val = it->second;
                        return true;
                    }
                    std::string rel = ref;
                    if (rel.rfind("res://", 0) == 0) rel = rel.substr(6);
                    if (fs::path(rel).is_absolute() || rel.find("..") != std::string::npos)
                        rel = "prefabs/" + fs::path(file).filename().string();
                    // Reserve path before recursing to guard against cyclic prefabs.
                    paths[key] = rel;
                    Json doc = descriptor(file);
                    if (!doc.is_object()) return false;
                    if (doc.contains("materials") && doc["materials"].is_array())
                    {
                        for (Json &mj : doc["materials"])
                        {
                            if (!mj.contains("textures") || !mj["textures"].is_object()) continue;
                            for (auto it = mj["textures"].begin(); it != mj["textures"].end(); ++it)
                                if (it.value().is_string() && !resource(it.value())) return false;
                        }
                    }
                    if (doc.contains("entities") && doc["entities"].is_array())
                    {
                        for (Json &ej : doc["entities"])
                            if (ej.is_object() && !stageEntityAssets(ej)) return false;
                    }
                    const fs::path dst = stage / rel;
                    fs::create_directories(dst.parent_path(), ec);
                    const std::string out_text = doc.dump(2) + "\n";
                    if (!ResourceIO::writeFile(dst.string(), out_text.data(), out_text.size()))
                    {
                        error = "Cannot stage prefab: " + rel;
                        return false;
                    }
                    copies.insert(rel);
                    source_val = rel;
                    return true;
                }

                bool vfxAsset(Json &source_val)
                {
                    if (!source_val.is_string()) return true;
                    const std::string ref = source_val.get<std::string>();
                    if (ref.empty()) return true;
                    const std::string file = resolve(ref, root);
                    std::error_code ec;
                    if (!fs::is_regular_file(file, ec))
                    {
                        error = "Missing VFX asset: " + ref;
                        return false;
                    }
                    const auto key = ResourceIO::canonicalPathIdentity(file);
                    if (auto it = paths.find(key); it != paths.end())
                    {
                        source_val = it->second;
                        return true;
                    }
                    std::string rel = ref;
                    if (rel.rfind("res://", 0) == 0) rel = rel.substr(6);
                    if (fs::path(rel).is_absolute() || rel.find("..") != std::string::npos)
                        rel = "vfx/" + fs::path(file).filename().string();
                    paths[key] = rel;
                    Json doc = descriptor(file);
                    if (!doc.is_object()) return false;
                    if (doc.contains("layers") && doc["layers"].is_array())
                    {
                        for (Json &layer : doc["layers"])
                        {
                            if (!layer.is_object()) continue;
                            if (layer.contains("particle_emitter") && layer["particle_emitter"].is_object() &&
                                layer["particle_emitter"].contains("texture") &&
                                !resource(layer["particle_emitter"]["texture"])) return false;
                            if (layer.contains("trail_renderer") && layer["trail_renderer"].is_object() &&
                                layer["trail_renderer"].contains("texture") &&
                                !resource(layer["trail_renderer"]["texture"])) return false;
                        }
                    }
                    else if (doc.contains("texture") && !resource(doc["texture"]))
                    {
                        return false;
                    }
                    const fs::path dst = stage / rel;
                    fs::create_directories(dst.parent_path(), ec);
                    const std::string out_text = doc.dump(2) + "\n";
                    if (!ResourceIO::writeFile(dst.string(), out_text.data(), out_text.size()))
                    {
                        error = "Cannot stage VFX asset: " + rel;
                        return false;
                    }
                    copies.insert(rel);
                    source_val = rel;
                    return true;
                }

                bool animGraphAsset(Json &source_val)
                {
                    if (!source_val.is_string()) return true;
                    const std::string ref = source_val.get<std::string>();
                    if (ref.empty()) return true;
                    const std::string file = resolve(ref, root);
                    std::error_code ec;
                    if (!fs::is_regular_file(file, ec))
                    {
                        error = "Missing animation graph asset: " + ref;
                        return false;
                    }
                    const auto key = ResourceIO::canonicalPathIdentity(file);
                    if (auto it = paths.find(key); it != paths.end())
                    {
                        source_val = it->second;
                        return true;
                    }
                    std::string rel = ref;
                    if (rel.rfind("res://", 0) == 0) rel = rel.substr(6);
                    if (fs::path(rel).is_absolute() || rel.find("..") != std::string::npos)
                        rel = "animations/" + fs::path(file).filename().string();
                    paths[key] = rel;
                    Json doc = descriptor(file);
                    if (!doc.is_object()) return false;
                    const fs::path dst = stage / rel;
                    fs::create_directories(dst.parent_path(), ec);
                    const std::string out_text = doc.dump(2) + "\n";
                    if (!ResourceIO::writeFile(dst.string(), out_text.data(), out_text.size()))
                    {
                        error = "Cannot stage animation graph asset: " + rel;
                        return false;
                    }
                    copies.insert(rel);
                    source_val = rel;
                    return true;
                }

                bool jsonAsset(Json &source_val, const std::string &default_dir)
                {
                    if (!source_val.is_string()) return true;
                    const std::string ref = source_val.get<std::string>();
                    if (ref.empty()) return true;
                    const std::string file = resolve(ref, root);
                    std::error_code ec;
                    if (!fs::is_regular_file(file, ec))
                    {
                        error = "Missing JSON asset: " + ref;
                        return false;
                    }
                    const auto key = ResourceIO::canonicalPathIdentity(file);
                    if (auto it = paths.find(key); it != paths.end())
                    {
                        source_val = it->second;
                        return true;
                    }
                    std::string rel = ref;
                    if (rel.rfind("res://", 0) == 0) rel = rel.substr(6);
                    if (fs::path(rel).is_absolute() || rel.find("..") != std::string::npos)
                        rel = default_dir + fs::path(file).filename().string();
                    paths[key] = rel;
                    Json doc = descriptor(file);
                    if (!doc.is_object()) return false;
                    const fs::path dst = stage / rel;
                    fs::create_directories(dst.parent_path(), ec);
                    const std::string out_text = doc.dump(2) + "\n";
                    if (!ResourceIO::writeFile(dst.string(), out_text.data(), out_text.size()))
                    {
                        error = "Cannot stage JSON asset: " + rel;
                        return false;
                    }
                    copies.insert(rel);
                    source_val = rel;
                    return true;
                }
            };
        } // namespace

        bool PackageExporter::buildGpkgFromDirectory(const std::string &source_dir,
                                                     const std::string &output_gpkg_path,
                                                     size_t *out_file_count,
                                                     uint64_t *out_bytes,
                                                     std::string *error)
        {
            std::error_code ec;
            const fs::path root(source_dir);
            const fs::path manifest_path = root / "package.json";
            if (!fs::is_regular_file(fs::symlink_status(manifest_path, ec)))
            {
                if (error) *error = "Missing package.json in staging directory: " + source_dir;
                return false;
            }

            std::string manifest_text;
            if (!ResourceIO::readFileTextDirect(manifest_path.string(), manifest_text))
            {
                if (error) *error = "Cannot read package.json";
                return false;
            }

            std::vector<std::string> rel_files;
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            {
                const auto name = it->path().filename().string();
                if (!name.empty() && name.front() == '.')
                {
                    it.disable_recursion_pending();
                    continue;
                }
                const auto status = it->symlink_status(ec);
                if (ec) break;
                if (fs::is_symlink(status))
                {
                    if (error) *error = "Unexpected link in staging directory: " + it->path().string();
                    return false;
                }
                if (fs::is_regular_file(status))
                    rel_files.push_back(it->path().lexically_relative(root).generic_string());
            }
            if (ec)
            {
                if (error) *error = "Cannot enumerate staging directory: " + ec.message();
                return false;
            }
            std::sort(rel_files.begin(), rel_files.end());

            struct StagedEntry
            {
                std::string path;
                uint32_t offset = 0;
                uint32_t stored_size = 0;
                uint32_t raw_size = 0;
                uint32_t crc = 0;
                uint8_t compression = 0;
            };

            std::vector<StagedEntry> records;
            std::vector<uint8_t> data_blob;
            records.reserve(rel_files.size());

            for (const std::string &rel : rel_files)
            {
                std::vector<uint8_t> raw;
                if (!ResourceIO::readFileDirect((root / rel).string(), raw))
                {
                    if (error) *error = "Failed reading staged file: " + rel;
                    return false;
                }

                StagedEntry rec;
                rec.path = rel;
                rec.offset = (uint32_t)data_blob.size();
                rec.raw_size = (uint32_t)raw.size();
                rec.crc = (uint32_t)::crc32(0L, raw.empty() ? nullptr : raw.data(), (uInt)raw.size());

                bool stored_compressed = false;
                if (raw.size() >= 64 && !isAlreadyCompressedExt(rel))
                {
                    uLongf bound = ::compressBound((uLong)raw.size());
                    std::vector<uint8_t> zbuf(bound);
                    if (::compress2(zbuf.data(), &bound, raw.data(), (uLong)raw.size(), Z_BEST_COMPRESSION) == Z_OK &&
                        bound < raw.size())
                    {
                        rec.compression = 1;
                        rec.stored_size = (uint32_t)bound;
                        data_blob.insert(data_blob.end(), zbuf.begin(), zbuf.begin() + bound);
                        stored_compressed = true;
                    }
                }
                if (!stored_compressed)
                {
                    rec.compression = 0;
                    rec.stored_size = (uint32_t)raw.size();
                    data_blob.insert(data_blob.end(), raw.begin(), raw.end());
                }
                records.push_back(std::move(rec));
            }

            std::vector<uint8_t> archive;
            archive.reserve(64 + manifest_text.size() + records.size() * 48 + data_blob.size());
            const char magic[8] = {'G', 'E', 'N', 'P', 'K', 'G', '0', '1'};
            archive.insert(archive.end(), magic, magic + 8);
            writeU32LE(archive, 1u); // version
            writeU32LE(archive, (uint32_t)records.size());
            writeU32LE(archive, (uint32_t)manifest_text.size());
            archive.insert(archive.end(), manifest_text.begin(), manifest_text.end());

            for (const auto &rec : records)
            {
                writeU32LE(archive, (uint32_t)rec.path.size());
                archive.insert(archive.end(), rec.path.begin(), rec.path.end());
                writeU32LE(archive, rec.offset);
                writeU32LE(archive, rec.stored_size);
                writeU32LE(archive, rec.raw_size);
                writeU32LE(archive, rec.crc);
                archive.push_back(rec.compression);
                archive.push_back(0);
                archive.push_back(0);
                archive.push_back(0);
            }

            writeU32LE(archive, (uint32_t)data_blob.size());
            archive.insert(archive.end(), data_blob.begin(), data_blob.end());

            const fs::path out_path(output_gpkg_path);
            if (out_path.has_parent_path())
                fs::create_directories(out_path.parent_path(), ec);
            if (!ResourceIO::writeFile(out_path.string(), archive.data(), archive.size()))
            {
                if (error) *error = "Cannot write output .gpkg: " + output_gpkg_path;
                return false;
            }

            // Self-verify roundtrip readability with engine's native AssetPackage
            AssetPackage verify;
            std::string verify_err;
            if (!verify.loadFromFile(out_path.string(), &verify_err))
            {
                if (error) *error = "Exported .gpkg failed AssetPackage verification: " + verify_err;
                return false;
            }

            if (out_file_count) *out_file_count = records.size();
            if (out_bytes) *out_bytes = archive.size();
            return true;
        }

        PackageExportResult PackageExporter::exportSceneToGpkg(Engine &engine, const PackageExportOptions &opts)
        {
            PackageExportResult res;
            if (opts.package_path.empty())
            {
                res.error = "Output .gpkg path is empty";
                return res;
            }

            if (!Scene::validatePipelineForSave(engine, &res.error)) return res;
            fs::path gpkg_path(opts.package_path);
            if (toLower(gpkg_path.extension().string()) != ".gpkg")
                gpkg_path += ".gpkg";
            res.package_path = gpkg_path.string();

            const std::string slug = sanitizeSlug(opts.package_name.empty() ? gpkg_path.stem().string() : opts.package_name);
            const std::string asset_root = opts.asset_root.empty() ? engine.config().asset_dir : opts.asset_root;

            std::error_code ec;
            fs::path stage_dir = opts.staging_dir.empty()
                                     ? (fs::temp_directory_path(ec) / ("genesis_pkg_stage_" + slug))
                                     : fs::path(opts.staging_dir);
            if (!ec) fs::remove_all(stage_dir, ec);
            struct StageCleanup
            {
                const fs::path &dir;
                bool temporary;
                ~StageCleanup()
                {
                    std::error_code ignored;
                    if (temporary) fs::remove_all(dir, ignored);
                }
            } cleanup{stage_dir, !ec && !opts.keep_staging_dir && opts.staging_dir.empty()};
            for (const char *dir : {"scenes", "materials", "textures", "media", "scripts", "config"})
            {
                if (!ec) fs::create_directories(stage_dir / dir, ec);
                if (ec)
                {
                    res.error = "Cannot prepare staging directory: " + ec.message();
                    return res;
                }
            }

            auto writeStaged = [&](const std::string &rel, const std::string &text) {
                if (ResourceIO::writeFile((stage_dir / rel).string(), text.data(), text.size())) return true;
                res.error = "Cannot write staged file: " + rel;
                return false;
            };
            std::string motion_script_rel;
            if (SceneIoBridge::hasParametricMotionNodes(engine.world()))
            {
                motion_script_rel = "scripts/editor_motion.lua";
                if (!writeStaged(motion_script_rel, SceneIoBridge::buildParametricMotionLua(engine.world()))) return res;
            }

            const std::string raw_scene_text = SceneIoBridge::serializeSceneToText(
                engine, slug, asset_root, &opts.view_state, /*bake_runtime_fallbacks=*/true, motion_script_rel);
            Json scene_doc = Json::parse(raw_scene_text, nullptr, false);
            if (scene_doc.is_discarded())
            {
                res.error = "Failed to serialize scene document";
                return res;
            }

            std::set<std::string> copied_rel_paths;
            MediaStager media{engine, stage_dir, asset_root, copied_rel_paths, res.error, {}, {}, {}, {}};

            if (scene_doc.contains("render") && scene_doc["render"].contains("pipeline_graph"))
            {
                for (auto &node : scene_doc["render"]["pipeline_graph"]["nodes"])
                {
                    if (!node.contains("asset")) continue;
                    const bool lut = node.value("type", "") == "color_lut";
                    if (node.value("type", "") == "gaussian_splats")
                    {
                        if (!media.splat(node["asset"])) return res;
                    }
                    else if (!media.resource(node["asset"], lut ? "textures" : "splats")) return res;
                }
            }

            // Rewrite & stage all material textures + emit standalone materials JSON
            if (scene_doc.contains("materials") && scene_doc["materials"].is_array())
            {
                for (Json &mj : scene_doc["materials"])
                {
                    if (!mj.contains("textures") || !mj["textures"].is_object()) continue;
                    for (auto it = mj["textures"].begin(); it != mj["textures"].end(); ++it)
                    {
                        if (it.value().is_string() && !media.resource(it.value())) return res;
                    }
                }
                res.material_count = scene_doc["materials"].size();
                const std::string mat_file_rel = "materials/" + slug + ".materials.json";
                const std::string mat_text = Json{{"materials", scene_doc["materials"]}}.dump(2) + "\n";
                if (!writeStaged(mat_file_rel, mat_text)) return res;
                scene_doc["material_files"] = Json::array({mat_file_rel});
                scene_doc.erase("materials");
            }

            if (scene_doc.contains("environment") && scene_doc["environment"].is_object())
            {
                Json &env = scene_doc["environment"];
                if (env.contains("hdr") && env["hdr"].is_string() && !media.resource(env["hdr"])) return res;
            }

            // Stage entity models, particle textures, sprite textures, scripts & audio streams
            if (scene_doc.contains("entities") && scene_doc["entities"].is_array())
            {
                res.entity_count = scene_doc["entities"].size();
                for (Json &ej : scene_doc["entities"])
                {
                    if (ej.contains("prefab") && ej["prefab"].is_object() && ej["prefab"].contains("source") &&
                        ej["prefab"]["source"].is_string() && !media.prefab(ej["prefab"]["source"]))
                        return res;
                    if (ej.contains("prefab") && ej["prefab"].is_object() && ej["prefab"].contains("overrides") &&
                        ej["prefab"]["overrides"].is_object())
                    {
                        for (auto it = ej["prefab"]["overrides"].begin(); it != ej["prefab"]["overrides"].end(); ++it)
                            if (it.value().is_object() && !media.stageEntityAssets(it.value())) return res;
                    }
                    if (ej.contains("mesh") && ej["mesh"].is_object() && ej["mesh"].contains("model"))
                    {
                        auto stageModel = [&](const std::string &path) {
                            return stageAssetFile(engine, path, asset_root, stage_dir, "models", copied_rel_paths);
                        };
                        const auto ref = ej["mesh"]["model"].get<std::string>();
                        auto model = stageModel(ref);
                        if (!copied_rel_paths.count(model) && ej["mesh"].contains("fallback_model"))
                            model = stageModel(ej["mesh"]["fallback_model"].get<std::string>());
                        ej["mesh"].erase("fallback_model");
                        if (!copied_rel_paths.count(model) || !fs::is_regular_file(stage_dir / model, ec))
                        {
                            res.error = "Cannot stage model: " + ref;
                            return res;
                        }
                        ej["mesh"]["model"] = model;
                    }
                    if (!ej.contains("components") || !ej["components"].is_object()) continue;
                    Json &comps = ej["components"];
                    if (!media.stageSplatComponent(comps)) return res;
                    if (comps.contains("environment") && comps["environment"].contains("hdr") &&
                        !media.resource(comps["environment"]["hdr"])) return res;
                    if (comps.contains("particle_emitter") && comps["particle_emitter"].contains("texture") &&
                        !media.resource(comps["particle_emitter"]["texture"])) return res;
                    if (comps.contains("particle_emitter") && comps["particle_emitter"].contains("vfx_asset") &&
                        comps["particle_emitter"]["vfx_asset"].is_string() &&
                        !comps["particle_emitter"]["vfx_asset"].get<std::string>().empty() &&
                        !media.vfxAsset(comps["particle_emitter"]["vfx_asset"])) return res;
                    if (comps.contains("trail_renderer") && comps["trail_renderer"].contains("texture") &&
                        !media.resource(comps["trail_renderer"]["texture"])) return res;
                    if (comps.contains("animation_tree") && comps["animation_tree"].is_object() &&
                        comps["animation_tree"].contains("graph") && comps["animation_tree"]["graph"].is_string() &&
                        !comps["animation_tree"]["graph"].get<std::string>().empty() &&
                        !media.animGraphAsset(comps["animation_tree"]["graph"])) return res;
                    if (comps.contains("animation_player") && comps["animation_player"].is_object() &&
                        comps["animation_player"].contains("clips") && comps["animation_player"]["clips"].is_array())
                    {
                        for (Json &cj : comps["animation_player"]["clips"])
                            if (cj.is_string() && !cj.get<std::string>().empty() && !media.jsonAsset(cj, "animations/"))
                                return res;
                    }
                    if (comps.contains("behavior_tree") && comps["behavior_tree"].is_object() &&
                        comps["behavior_tree"].contains("tree") && comps["behavior_tree"]["tree"].is_string() &&
                        !comps["behavior_tree"]["tree"].get<std::string>().empty() &&
                        !media.jsonAsset(comps["behavior_tree"]["tree"], "ai/")) return res;
                    if (comps.contains("nav_mesh") && comps["nav_mesh"].is_object() &&
                        comps["nav_mesh"].contains("navmesh_asset") && comps["nav_mesh"]["navmesh_asset"].is_string() &&
                        !comps["nav_mesh"]["navmesh_asset"].get<std::string>().empty() &&
                        !media.jsonAsset(comps["nav_mesh"]["navmesh_asset"], "nav/")) return res;
                    for (const auto *key : {"tilemap", "physics2d", "ui_widget"})
                        if (comps.contains(key) && comps[key].contains("texture") && !media.resource(comps[key]["texture"])) return res;
                    if (comps.contains("prefab") && comps["prefab"].is_object() && comps["prefab"].contains("source") &&
                        comps["prefab"]["source"].is_string() && !media.prefab(comps["prefab"]["source"]))
                        return res;
                    if (comps.contains("sprite") && !media.sprite(comps["sprite"])) return res;
                    if (comps.contains("video") && !media.video(comps["video"])) return res;
                    if (comps.contains("script"))
                    {
                        const bool generated = !motion_script_rel.empty() && ej.value("name", "") == "__EditorMotionDriver" &&
                                               comps["script"].value("path", "") == motion_script_rel;
                        if (!generated && !media.script(comps["script"])) return res;
                    }
                    for (const char *akey : {"audio_player", "audio_player_2d", "audio_player_3d"})
                    {
                        if (comps.contains(akey) && comps[akey].contains("stream") &&
                            !media.resource(comps[akey]["stream"], "audio")) return res;
                    }
                }
            }

            // Also update 2D canvas textures inside the `"editor"` roundtrip metadata block
            if (scene_doc.contains("editor") && scene_doc["editor"].contains("nodes"))
            {
                for (auto it = scene_doc["editor"]["nodes"].begin(); it != scene_doc["editor"]["nodes"].end(); ++it)
                {
                    if (it.value().contains("canvas") && it.value()["canvas"].contains("texture") &&
                        !media.resource(it.value()["canvas"]["texture"])) return res;
                }
            }

            // Stage scene-level audio bus layout (.bus.json / default_bus_layout.json) if referenced
            if (scene_doc.contains("audio") && scene_doc["audio"].is_object() &&
                scene_doc["audio"].contains("bus_layout") && scene_doc["audio"]["bus_layout"].is_string() &&
                !scene_doc["audio"]["bus_layout"].get<std::string>().empty())
            {
                if (!media.jsonAsset(scene_doc["audio"]["bus_layout"], "audio/")) return res;
            }

            const std::string scene_rel = "scenes/" + slug + ".scene.json";
            if (!writeStaged(scene_rel, scene_doc.dump(2) + "\n")) return res;

            // Player reads actions (including Esc) and the save namespace from
            // the project manifest. This exporter stages just one scene: never
            // forward paths to other scenes or files outside the package.
            const fs::path project_file = fs::path(asset_root) / "genesis.project.json";
            std::error_code project_ec;
            if (!opts.source_scene.empty() && fs::is_regular_file(fs::symlink_status(project_file, project_ec)))
            {
                Game::ProjectManifest game;
                if (Game::ProjectManifest::loadFromFile(project_file.string(), game) &&
                    fs::equivalent(opts.source_scene, game.resolvedEntryScene(), project_ec))
                {
                    game.asset_root = ".";
                    game.entry_scene = scene_rel;
                    game.scenes = {{"main", scene_rel}};
                    game.audio_bus_layout.clear();
                    if (!game.saveToFile((stage_dir / "genesis.project.json").string(), &res.error)) return res;
                }
            }

            Json manifest = {
                // This profile uses the Player's baked shaders. Inventory the
                // actual dependencies instead of requiring placeholder files.
                {"format", "genesis.editor_scene"},
                {"required_assets", copied_rel_paths},
                {"name", slug},
                {"version", "1.0.0"},
                {"description", "Authored and exported by Genesis Editor 2.0 (Schema v2)"},
                {"scene", scene_rel},
                {"entry_scene", scene_rel},
                {"engine_version_min", "2.0.0"},
                {"backends", Json::array({"OpenGL", "Vulkan", "Metal", "WebGPU"})},
                {"created_utc", (int64_t)std::time(nullptr)},
            };
            if (!motion_script_rel.empty()) manifest["required_assets"].push_back(motion_script_rel);
            if (!writeStaged("package.json", manifest.dump(2) + "\n")) return res;

            Json pkg_info = {
                {"generator", "Genesis Editor 2.0"},
                {"entities", res.entity_count},
                {"materials", res.material_count},
                {"staged_assets", copied_rel_paths.size()},
            };
            if (!writeStaged("config/package_info.json", pkg_info.dump(2) + "\n")) return res;

            // P1-4: Compute and embed transitive dependency closure & footprint manifest.
            const Assets::DependencyClosureReport closure = Assets::computeLiveSceneClosure(engine, slug);
            res.closure_node_count = closure.nodes.size();
            res.closure_missing_count = closure.missing.size();
            res.closure_cycle_count = closure.cycles.size();
            res.estimated_cpu_bytes = closure.total_estimated_cpu_bytes;
            res.estimated_gpu_bytes = closure.total_estimated_gpu_bytes;
            if (opts.emit_closure_manifest)
            {
                if (!writeStaged("config/dependency_closure.json", closure.toJson().dump(2) + "\n")) return res;
            }

            if (!buildGpkgFromDirectory(stage_dir.string(), res.package_path,
                                        &res.file_count, &res.package_bytes, &res.error))
                return res;

            if (opts.max_package_bytes > 0 && res.package_bytes > opts.max_package_bytes)
            {
                std::error_code rm_ec;
                fs::remove(res.package_path, rm_ec);
                res.error = "Package size " + Assets::formatBytes(res.package_bytes) +
                            " exceeds configured budget " + Assets::formatBytes(opts.max_package_bytes);
                return res;
            }

            if (!cleanup.temporary) res.staging_dir = stage_dir.string();
            if (engine.hasAssets()) engine.assets().scan();
            res.ok = true;
            return res;
        }

        bool PackageExporter::importGpkgIntoEditor(Engine &engine,
                                                   const std::string &gpkg_path,
                                                   UidGenerator &uids,
                                                   std::string *out_scene_name,
                                                   EditorCameraPersistState *out_view_state,
                                                   std::string *error)
        {
            std::string load_err;
            AssetPackagePtr pkg = engine.loadAssetPackage(gpkg_path, &load_err);
            if (!pkg)
            {
                if (error) *error = "Cannot load .gpkg '" + gpkg_path + "': " + load_err;
                return false;
            }

            std::string scene_rel;
            Json manifest = Json::parse(pkg->manifestJson(), nullptr, false);
            if (!manifest.is_discarded() && manifest.is_object())
            {
                if (manifest.contains("scene") && manifest["scene"].is_string())
                    scene_rel = manifest["scene"].get<std::string>();
                else if (manifest.contains("entry_scene") && manifest["entry_scene"].is_string())
                    scene_rel = manifest["entry_scene"].get<std::string>();
            }
            if (scene_rel.empty())
            {
                for (const auto &entry : pkg->entries())
                {
                    if (entry.path.rfind("scenes/", 0) == 0 &&
                        entry.path.size() > 11 && entry.path.rfind(".scene.json") == entry.path.size() - 11)
                    {
                        scene_rel = entry.path;
                        break;
                    }
                }
            }
            if (scene_rel.empty())
            {
                if (error) *error = "Archive contains no scenes/*.scene.json entry (built-in mini-game packages use dedicated game runtime)";
                return false;
            }

            const std::string pkg_root = engine.packageRoot();
            const std::string full_scene = ResourceIO::joinPath(pkg_root, scene_rel);
            return SceneIoBridge::loadSceneFromFile(engine, full_scene, pkg_root, uids,
                                                    out_scene_name, out_view_state, error);
        }

    } // namespace Editor
} // namespace Genesis
