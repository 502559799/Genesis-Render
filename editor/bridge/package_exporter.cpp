/*
 * Genesis Render Editor - GENPKG01 Runtime Asset Package (.gpkg) Exporter & Importer
 */
#include "editor/bridge/package_exporter.hpp"

#include "assets/asset_pipeline.hpp"
#include "json.hpp"
#include "scene/scene_loader.hpp"
#include "resource/asset_package.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <map>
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
                return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".mp3" || ext == ".ogg" ||
                       ext == ".mp4" || ext == ".webm" || ext == ".mov" || ext == ".mkv";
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
            if (!fs::is_regular_file(manifest_path, ec))
            {
                if (error) *error = "Missing package.json in staging directory: " + source_dir;
                return false;
            }

            std::string manifest_text;
            if (!ResourceIO::readFileText(manifest_path.string(), manifest_text))
            {
                if (error) *error = "Cannot read package.json";
                return false;
            }

            std::vector<std::string> rel_files;
            for (const auto &entry : fs::recursive_directory_iterator(root, ec))
            {
                if (ec) break;
                if (!entry.is_regular_file(ec)) continue;
                const std::string fname = entry.path().filename().string();
                if (!fname.empty() && fname[0] == '.') continue;
                const std::string rel = fs::relative(entry.path(), root, ec).generic_string();
                if (!rel.empty() && rel.rfind("..", 0) != 0)
                    rel_files.push_back(rel);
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
                if (!ResourceIO::readFile((root / rel).string(), raw))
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
            if (fs::exists(stage_dir, ec))
                fs::remove_all(stage_dir, ec);
            fs::create_directories(stage_dir / "scenes", ec);
            fs::create_directories(stage_dir / "materials", ec);
            fs::create_directories(stage_dir / "textures", ec);
            fs::create_directories(stage_dir / "media", ec);
            fs::create_directories(stage_dir / "scripts", ec);
            fs::create_directories(stage_dir / "config", ec);

            std::string motion_script_rel;
            if (SceneIoBridge::hasParametricMotionNodes(engine.world()))
            {
                motion_script_rel = "scripts/editor_motion.lua";
                const std::string lua_code = SceneIoBridge::buildParametricMotionLua(engine.world());
                ResourceIO::writeFile((stage_dir / motion_script_rel).string(), lua_code.data(), lua_code.size());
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
            MediaStager media{engine, stage_dir, asset_root, copied_rel_paths, res.error, {}, {}};

            if (scene_doc.contains("render") && scene_doc["render"].contains("pipeline_graph"))
            {
                for (auto &node : scene_doc["render"]["pipeline_graph"]["nodes"])
                {
                    if (!node.contains("asset")) continue;
                    if (!media.resource(node["asset"], "splats")) return res;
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
                ResourceIO::writeFile((stage_dir / mat_file_rel).string(), mat_text.data(), mat_text.size());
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
                    if (comps.contains("environment") && comps["environment"].contains("hdr") &&
                        !media.resource(comps["environment"]["hdr"])) return res;
                    if (comps.contains("particle_emitter") && comps["particle_emitter"].contains("texture") &&
                        !media.resource(comps["particle_emitter"]["texture"])) return res;
                    if (comps.contains("sprite") && !media.sprite(comps["sprite"])) return res;
                    if (comps.contains("video") && !media.video(comps["video"])) return res;
                    if (comps.contains("script") && comps["script"].contains("path"))
                    {
                        const std::string sp = comps["script"]["path"].get<std::string>();
                        if (sp != motion_script_rel && !media.resource(comps["script"]["path"], "scripts")) return res;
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

            const std::string scene_rel = "scenes/" + slug + ".scene.json";
            const std::string final_scene_text = scene_doc.dump(2) + "\n";
            if (!ResourceIO::writeFile((stage_dir / scene_rel).string(), final_scene_text.data(), final_scene_text.size()))
            {
                res.error = "Cannot write staged scene JSON";
                return res;
            }

            Json manifest = {
                {"name", slug},
                {"version", "1.0.0"},
                {"description", "Authored and exported by Genesis Editor 2.0 (Schema v2)"},
                {"scene", scene_rel},
                {"entry_scene", scene_rel},
                {"engine_version_min", "2.0.0"},
                {"backends", Json::array({"OpenGL", "Vulkan", "Metal", "WebGPU"})},
                {"created_utc", (int64_t)std::time(nullptr)},
            };
            const std::string manifest_str = manifest.dump(2) + "\n";
            ResourceIO::writeFile((stage_dir / "package.json").string(), manifest_str.data(), manifest_str.size());

            Json pkg_info = {
                {"generator", "Genesis Editor 2.0"},
                {"entities", res.entity_count},
                {"materials", res.material_count},
                {"staged_assets", copied_rel_paths.size()},
            };
            const std::string info_str = pkg_info.dump(2) + "\n";
            ResourceIO::writeFile((stage_dir / "config" / "package_info.json").string(), info_str.data(), info_str.size());

            if (!buildGpkgFromDirectory(stage_dir.string(), res.package_path,
                                        &res.file_count, &res.package_bytes, &res.error))
            {
                if (!opts.keep_staging_dir && opts.staging_dir.empty())
                    fs::remove_all(stage_dir, ec);
                return res;
            }

            res.staging_dir = stage_dir.string();
            if (!opts.keep_staging_dir && opts.staging_dir.empty())
            {
                fs::remove_all(stage_dir, ec);
                res.staging_dir.clear();
            }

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
