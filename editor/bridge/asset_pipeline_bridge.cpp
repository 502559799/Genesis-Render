/*
 * Genesis Render Editor - Single-Source AssetPipeline Bridge
 */
#include "editor/bridge/asset_pipeline_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <set>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            std::string toLower(std::string s)
            {
                std::transform(s.begin(), s.end(), s.begin(),
                               [](unsigned char c) { return (char)std::tolower(c); });
                return s;
            }

            std::string normalizeVirtualDir(std::string vdir)
            {
                if (vdir.empty() || vdir == "res://" || vdir == "res:/")
                    return "res://";
                if (vdir.rfind("res://", 0) != 0)
                {
                    if (!vdir.empty() && vdir[0] == '/') vdir.erase(0, 1);
                    vdir = "res://" + vdir;
                }
                while (vdir.size() > 6 && vdir.back() == '/')
                    vdir.pop_back();
                return vdir;
            }

            bool containsCaseInsensitive(const std::string &haystack, const std::string &needle)
            {
                if (needle.empty()) return true;
                return toLower(haystack).find(toLower(needle)) != std::string::npos;
            }

            std::string extOfPath(const std::string &p)
            {
                const size_t dot = p.find_last_of('.');
                if (dot == std::string::npos) return "";
                return toLower(p.substr(dot + 1));
            }
        } // namespace

        void AssetPipelineBridge::bind(Engine *engine)
        {
            unbind();
            engine_ = engine;
            if (auto *ap = pipeline())
            {
                if (ap->assetCount() == 0)
                    ap->scan();
                listener_id_ = ap->addReimportListener([this](const Assets::AssetRecord &rec) {
                    ++reimport_events_;
                    last_reimported_vpath_ = rec.virtual_path;
                });
            }
        }

        void AssetPipelineBridge::unbind()
        {
            if (listener_id_ != 0)
            {
                if (auto *ap = pipeline())
                    ap->removeReimportListener(listener_id_);
                listener_id_ = 0;
            }
            engine_ = nullptr;
        }

        Assets::AssetPipeline *AssetPipelineBridge::pipeline()
        {
            if (engine_ && engine_->hasAssets())
                return &engine_->assets();
            return Assets::AssetPipeline::active();
        }

        const Assets::AssetPipeline *AssetPipelineBridge::pipeline() const
        {
            if (engine_ && engine_->hasAssets())
                return &engine_->assets();
            return Assets::AssetPipeline::active();
        }

        std::vector<VfsBrowserEntry> AssetPipelineBridge::listDirectory(const std::string &virtual_dir,
                                                                        const std::string &search_filter) const
        {
            std::vector<VfsBrowserEntry> out;
            const auto *ap = pipeline();
            if (!ap) return out;

            const std::string dir = normalizeVirtualDir(virtual_dir);
            const std::string prefix = (dir == "res://") ? "res://" : (dir + "/");

            // Global search mode when `search_filter` is non-empty: search entire `res://`
            if (!search_filter.empty())
            {
                for (const auto &rec : ap->listAssets())
                {
                    if (!containsCaseInsensitive(rec.virtual_path, search_filter)) continue;
                    const size_t slash = rec.virtual_path.find_last_of('/');
                    VfsBrowserEntry e;
                    e.name = (slash == std::string::npos) ? rec.virtual_path : rec.virtual_path.substr(slash + 1);
                    e.virtual_path = rec.virtual_path;
                    e.physical_path = rec.source_path;
                    e.is_directory = false;
                    e.resource_type = rec.import_type;
                    e.status = rec.state;
                    e.file_size = rec.source_size;
                    out.push_back(std::move(e));
                }
                std::sort(out.begin(), out.end(), [](const VfsBrowserEntry &a, const VfsBrowserEntry &b) {
                    return toLower(a.virtual_path) < toLower(b.virtual_path);
                });
                return out;
            }

            std::set<std::string> immediate_subdirs;
            for (const std::string &rel_dir : ap->listDirectories(/*include_ignored=*/false))
            {
                if (rel_dir.empty() || rel_dir[0] == '.') continue;
                const std::string full_vdir = "res://" + rel_dir;
                if (full_vdir.size() <= prefix.size() || full_vdir.rfind(prefix, 0) != 0) continue;
                const std::string rest = full_vdir.substr(prefix.size());
                const size_t slash = rest.find('/');
                const std::string child_name = (slash == std::string::npos) ? rest : rest.substr(0, slash);
                if (!child_name.empty() && child_name[0] != '.')
                    immediate_subdirs.insert(child_name);
            }

            std::vector<VfsBrowserEntry> files;
            for (const auto &rec : ap->listAssets())
            {
                if (rec.virtual_path.rfind(prefix, 0) != 0) continue;
                const std::string rest = rec.virtual_path.substr(prefix.size());
                if (rest.empty()) continue;
                const size_t slash = rest.find('/');
                if (slash != std::string::npos)
                {
                    const std::string child_dir = rest.substr(0, slash);
                    if (!child_dir.empty() && child_dir[0] != '.')
                        immediate_subdirs.insert(child_dir);
                    continue;
                }
                if (rest[0] == '.') continue;
                // Hide `.import` sidecars in main file list (their settings show in Import Dock)
                if (rest.size() > 7 && rest.rfind(".import") == rest.size() - 7) continue;

                VfsBrowserEntry fe;
                fe.name = rest;
                fe.virtual_path = rec.virtual_path;
                fe.physical_path = rec.source_path;
                fe.is_directory = false;
                fe.resource_type = rec.import_type;
                fe.status = rec.state;
                fe.file_size = rec.source_size;
                files.push_back(std::move(fe));
            }

            for (const std::string &dname : immediate_subdirs)
            {
                VfsBrowserEntry de;
                de.name = dname;
                de.virtual_path = prefix + dname;
                de.physical_path = ap->resolvePhysicalPath(de.virtual_path);
                de.is_directory = true;
                out.push_back(std::move(de));
            }

            std::sort(files.begin(), files.end(), [](const VfsBrowserEntry &a, const VfsBrowserEntry &b) {
                return toLower(a.name) < toLower(b.name);
            });
            out.insert(out.end(), files.begin(), files.end());
            return out;
        }

        std::vector<Assets::AssetRecord> AssetPipelineBridge::queryTextures(bool include_hdr, bool include_virtual) const
        {
            std::vector<Assets::AssetRecord> out;
            const auto *ap = pipeline();
            if (!ap) return out;
            for (const auto &rec : ap->listAssets())
            {
                const std::string ext = extOfPath(rec.relative_path);
                if ((include_virtual && ext == "gvt") ||
                    rec.import_type == Assets::ImportResourceType::Texture2D ||
                    rec.import_type == Assets::ImportResourceType::Cubemap ||
                    rec.import_type == Assets::ImportResourceType::Image ||
                    rec.import_type == Assets::ImportResourceType::SpriteSequence ||
                    ext == "ktx2" || ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "tga" || ext == "bmp" ||
                    (include_hdr && ext == "hdr"))
                {
                    out.push_back(rec);
                }
            }
            return out;
        }

        std::vector<Assets::AssetRecord> AssetPipelineBridge::queryModels() const
        {
            std::vector<Assets::AssetRecord> out;
            const auto *ap = pipeline();
            if (!ap) return out;
            for (const auto &rec : ap->listAssets())
            {
                const std::string ext = extOfPath(rec.relative_path);
                if (rec.import_type == Assets::ImportResourceType::Scene3D ||
                    ext == "glb" || ext == "gltf" || ext == "obj")
                {
                    out.push_back(rec);
                }
            }
            return out;
        }

        std::vector<Assets::AssetRecord> AssetPipelineBridge::queryScripts() const
        {
            std::vector<Assets::AssetRecord> out;
            const auto *ap = pipeline();
            if (!ap) return out;
            for (const auto &rec : ap->listAssets())
            {
                const std::string ext = extOfPath(rec.relative_path);
                if (ext == "lua" || ext == "js")
                    out.push_back(rec);
            }
            return out;
        }

        std::vector<Assets::AssetRecord> AssetPipelineBridge::queryAudioStreams() const
        {
            std::vector<Assets::AssetRecord> out;
            const auto *ap = pipeline();
            if (!ap) return out;
            for (const auto &rec : ap->listAssets())
            {
                const std::string ext = extOfPath(rec.relative_path);
                if (rec.import_type == Assets::ImportResourceType::AudioStream ||
                    ext == "wav" || ext == "mp3" || ext == "ogg" || ext == "flac")
                {
                    out.push_back(rec);
                }
            }
            return out;
        }

        std::vector<Assets::AssetRecord> AssetPipelineBridge::querySceneFiles() const
        {
            std::vector<Assets::AssetRecord> out;
            const auto *ap = pipeline();
            if (!ap) return out;
            for (const auto &rec : ap->listAssets())
            {
                if (rec.virtual_path.size() > 11 &&
                    rec.virtual_path.rfind(".scene.json") == rec.virtual_path.size() - 11)
                {
                    out.push_back(rec);
                }
            }
            return out;
        }

        std::string AssetPipelineBridge::toPhysical(const std::string &path) const
        {
            if (path.empty() || path.rfind("builtin:", 0) == 0 || path.rfind("rt:", 0) == 0)
                return path;
            if (const auto *ap = pipeline())
                return ap->resolvePhysicalPath(path);
            return path;
        }

        std::string AssetPipelineBridge::toVirtual(const std::string &path) const
        {
            if (path.empty() || path.rfind("builtin:", 0) == 0 || path.rfind("rt:", 0) == 0)
                return path;
            if (const auto *ap = pipeline())
                return ap->toVirtualPath(path);
            return path;
        }

        std::string AssetPipelineBridge::importExternalFile(const std::string &os_path,
                                                            bool copy_into_project,
                                                            const std::string &dest_subdir,
                                                            std::string *error)
        {
            auto *ap = pipeline();
            if (!ap)
            {
                if (error) *error = "AssetPipeline is not initialized";
                return "";
            }
            std::string subdir = dest_subdir;
            if (subdir.empty())
            {
                const std::string ext = toLower(ResourceIO::pathExtension(os_path));
                if (ext == "glb" || ext == "gltf" || ext == "obj") subdir = "models";
                else if (Assets::defaultImportTypeForPath(os_path) == Assets::ImportResourceType::GaussianSplat) subdir = "splats";
                else if (ext == "ktx2" || ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "tga" || ext == "hdr") subdir = "textures";
                else if (ext == "wav" || ext == "mp3" || ext == "ogg") subdir = "audio";
                else if (ext == "lua" || ext == "js") subdir = "scripts";
                else if (ext == "json") subdir = "scenes";
            }
            return ap->registerExternalFile(os_path, copy_into_project, subdir, error);
        }

    } // namespace Editor
} // namespace Genesis
