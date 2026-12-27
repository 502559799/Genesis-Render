/*
 * Genesis Render - Engine Asset Pipeline implementation
 */
#include "resource/ktx2.hpp"
#include "debug/frame_profile.hpp"
#include "assets/asset_pipeline.hpp"

#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "renderer/render_scene.hpp"
#include "renderer/render_system.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#if !defined(__EMSCRIPTEN__)
#include <future>
#endif
#include <set>
#include <sys/stat.h>

namespace Genesis
{
    namespace Assets
    {
        namespace fs = std::filesystem;

        namespace
        {
            std::mutex g_active_mutex;
            AssetPipeline *g_active_pipeline = nullptr;

            std::string normalizeSlashes(std::string s)
            {
                for (char &c : s)
                    if (c == '\\') c = '/';
                while (s.size() > 1 && s.back() == '/') s.pop_back();
                return s;
            }

            std::string trimRelPath(std::string rel)
            {
                rel = normalizeSlashes(std::move(rel));
                while (rel.rfind("./", 0) == 0) rel.erase(0, 2);
                while (!rel.empty() && rel.front() == '/') rel.erase(0, 1);
                while (!rel.empty() && rel.back() == '/') rel.pop_back();
                if (rel == ".") rel.clear();
                return rel;
            }

            bool statFileFast(const std::string &path, uint64_t &size_out, int64_t &mtime_ns_out, int64_t *ctime = nullptr)
            {
                struct stat st{};
                if (::stat(path.c_str(), &st) != 0 || (st.st_mode & S_IFDIR) != 0)
                {
                    size_out = 0;
                    mtime_ns_out = 0;
                    return false;
                }
                size_out = (uint64_t)st.st_size;
#if defined(__APPLE__)
                if (ctime) *ctime = int64_t(st.st_ctimespec.tv_sec) * 1000000000ll + st.st_ctimespec.tv_nsec;
                mtime_ns_out = (int64_t)st.st_mtimespec.tv_sec * 1000000000ll + (int64_t)st.st_mtimespec.tv_nsec;
#elif defined(__linux__) || defined(__EMSCRIPTEN__)
                if (ctime) *ctime = int64_t(st.st_ctim.tv_sec) * 1000000000ll + st.st_ctim.tv_nsec;
                mtime_ns_out = (int64_t)st.st_mtim.tv_sec * 1000000000ll + (int64_t)st.st_mtim.tv_nsec;
#else
                mtime_ns_out = (int64_t)st.st_mtime * 1000000000ll;
#endif
                return true;
            }

            // Fast content hash for files <= 8 MiB (catches sub-millisecond in-place edits
            // where file size and filesystem mtime granularity stay identical).
            uint64_t computeFastContentHash(const std::string &path, uint64_t size_bytes, int64_t mtime_ns)
            {
                constexpr uint64_t kHashSizeCap = 8ull * 1024ull * 1024ull;
                if (size_bytes <= kHashSizeCap)
                {
                    std::vector<uint8_t> buf;
                    if (ResourceIO::readFileDirect(path, buf))
                        return fnv1a64(buf.data(), buf.size());
                }
                uint64_t h = 14695981039346656037ull;
                h = fnv1a64(&size_bytes, sizeof(size_bytes), h);
                h = fnv1a64(&mtime_ns, sizeof(mtime_ns), h);
                return h;
            }

            bool isInternalPipelineFile(const std::string &filename)
            {
                if (filename.empty()) return true;
                if (filename == ".DS_Store" || filename == ".gdignore" || filename == ".genesisignore")
                    return true;
                if (filename.size() > 7 && filename.compare(filename.size() - 7, 7, ".import") == 0)
                    return true;
                return false;
            }

            bool isInternalPipelineDirName(const std::string &dir_name)
            {
                return dir_name == ".genesis" || dir_name == ".git" || dir_name == ".package_cache" ||
                       dir_name == ".genesis_save";
            }

            // Source paths include expanded patterns, numbered siblings or one prepacked sheet.
            // Old cache files without a source hash predate variable frame durations.
            bool restoreSequenceCache(AssetRecord &rec)
            {
                std::string text;
                if (!ResourceIO::readFileTextDirect(rec.secondary_artifact, text)) return false;
                auto seq = nlohmann::json::parse(text, nullptr, false);
                if (!seq.is_object() || seq["source_hash"] != hexUid64(rec.content_hash) ||
                    seq["params"] != rec.params || !seq["fps"].is_number()) return false;
                const auto &frames = seq["frames"];
                const auto &rects = seq["frame_rects"];
                if (!frames.is_array() || frames.empty() || frames.size() > 4096 ||
                    !rects.is_array() || rects.empty() || rects.size() > 4096 ||
                    seq["frame_count"] != rects.size()) return false;
                if (seq.contains("durations") &&
                    (!seq["durations"].is_array() || seq["durations"].size() != rects.size())) return false;

                const auto dir = fs::u8path(rec.source_path).parent_path();
                std::set<std::string> deps;
                for (const auto &f : frames)
                {
                    if (!f.is_string() || f == "") return false;
                    deps.insert(ResourceIO::canonicalPathIdentity((dir / fs::u8path(f.get<std::string>())).u8string()));
                }
                deps.erase(rec.canonical_path);
                rec.dependencies.assign(deps.begin(), deps.end());
                uint64_t bytes = 0;
                int64_t written = 0, modified = 0;
                if (!statFileFast(rec.secondary_artifact, bytes, written)) return false;
                for (const auto &dep : rec.dependencies)
                    if (!statFileFast(dep, bytes, modified) || modified > written) return false;
                rec.metadata = std::move(seq);
                return true;
            }

            std::string roleForImportType(ImportResourceType t)
            {
                if (isImageImportType(t) || t == ImportResourceType::Ktx2) return "Texture / Image";
                if (isModelImportType(t)) return "3D Model / Scene";
                switch (t)
                {
                case ImportResourceType::AudioStream: return "Audio";
                case ImportResourceType::VideoStream: return "Video";
                case ImportResourceType::FontSDF: return "Font";
                case ImportResourceType::JsonScene: return "JSON Scene";
                case ImportResourceType::MaterialAsset: return "Material";
                case ImportResourceType::AudioBusLayout: return "Bus Layout";
                case ImportResourceType::ScriptAsset: return "Script";
                case ImportResourceType::ShaderSource: return "Shader";
                case ImportResourceType::GaussianSplat: return "Gaussian Splat";
                case ImportResourceType::AssetPackage: return "Package (.gpkg)";
                default: return "AnyFile / Raw";
                }
            }
        } // namespace

        //======================================================================
        // Lifecycle & Global Active Hook Management
        //======================================================================
        // Immutable scan input and private output. The worker never accesses the live
        // pipeline, its hooks, listeners, GPU resources or import artifacts.
        struct AssetPipeline::DiskSnapshot
        {
            struct Stamp
            {
                uint64_t size = 0, hash = 0;
                int64_t mtime = 0, ctime = 0, sidecar = 0;
                bool present = false, has_sidecar = false;
            };
            struct Entry { std::string path, canonical, vpath, uid; };
            uint64_t epoch = 0;
            std::string root, canonical_root;
            std::unordered_set<std::string> ignored;
            std::vector<std::string> visible{""}, all{""};
            std::vector<Entry> entries;
            std::unordered_map<std::string, Stamp> files;
            std::shared_ptr<const DiskSnapshot> previous;

            bool read()
            {
                // Reuse the synchronous scanner's path and ignore rules in isolation.
                AssetPipeline paths;
                paths.asset_root_ = root;
                paths.asset_root_canon_ = canonical_root;
                paths.ignored_folders_ = ignored;
                std::error_code ec;
                for (fs::recursive_directory_iterator it(fs::u8path(root), ec), end;
                     !ec && it != end; it.increment(ec))
                {
                    const auto name = it->path().filename().u8string();
                    const auto path = normalizeSlashes(it->path().u8string());
                    if (it->is_directory(ec))
                    {
                        if (isInternalPipelineDirName(name)) { it.disable_recursion_pending(); continue; }
                        const bool skip = paths.isFolderIgnored(path);
                        const auto vp = paths.toVirtualPath(path);
                        if (vp.rfind("res://", 0) == 0)
                        {
                            all.push_back(vp.substr(6));
                            if (!skip) visible.push_back(vp.substr(6));
                        }
                        if (skip) it.disable_recursion_pending();
                        continue;
                    }
                    if (!it->is_regular_file(ec) || isInternalPipelineFile(name) || paths.isPathIgnored(path)) continue;
                    const auto vp = paths.toVirtualPath(path);
                    entries.push_back({path, ResourceIO::canonicalPathIdentity(path), vp, hexUid64(fnv1a64String(vp))});
                    files.try_emplace(path);
                }
                if (ec)
                {
                    GEN_LOG_WARN("[Assets] skipped incomplete scan of '%s': %s", root.c_str(), ec.message().c_str());
                    return false;
                }
                for (auto *dirs : {&visible, &all})
                {
                    std::sort(dirs->begin(), dirs->end());
                    dirs->erase(std::unique(dirs->begin(), dirs->end()), dirs->end());
                }
                for (auto &[path, stamp] : files)
                {
                    stamp.present = statFileFast(path, stamp.size, stamp.mtime, &stamp.ctime);
                    if (!stamp.present) continue;
                    uint64_t unused = 0;
                    stamp.has_sidecar = statFileFast(path + ".import", unused, stamp.sidecar);
                    // POSIX ctime changes even if an editor restores the original mtime.
                    // Without a high resolution change stamp always check the contents.
                    if (previous && stamp.ctime)
                    {
                        auto old = previous->files.find(path);
                        if (old != previous->files.end() && old->second.present &&
                            old->second.size == stamp.size && old->second.mtime == stamp.mtime &&
                            old->second.ctime == stamp.ctime)
                        {
                            stamp.hash = old->second.hash;
                            continue;
                        }
                    }
                    stamp.hash = computeFastContentHash(path, stamp.size, stamp.mtime);
                }
                previous.reset();
                return true;
            }
        };

        struct AssetPipeline::PendingScan
        {
#if !defined(__EMSCRIPTEN__)
            std::future<std::shared_ptr<DiskSnapshot>> result;
#endif
        };

        std::shared_ptr<AssetPipeline::DiskSnapshot> AssetPipeline::prepareScanLocked(bool incremental) const
        {
            auto disk = std::make_shared<DiskSnapshot>();
            disk->epoch = scan_epoch_;
            disk->root = asset_root_;
            disk->canonical_root = asset_root_canon_;
            disk->ignored = ignored_folders_;
            if (incremental) disk->previous = snapshot_;
            for (const auto &kv : records_)
                if (kv.second.virtual_path.rfind("ext://", 0) == 0) disk->files.try_emplace(kv.second.source_path);
            for (const auto &kv : reverse_deps_) disk->files.try_emplace(kv.first);
            return disk;
        }

        AssetPipeline::AssetPipeline() = default;

        AssetPipeline::~AssetPipeline()
        {
            shutdown();
        }

        AssetPipeline *AssetPipeline::active()
        {
            std::lock_guard<std::mutex> lock(g_active_mutex);
            return g_active_pipeline;
        }

        void AssetPipeline::setActive(AssetPipeline *pipeline)
        {
            {
                std::lock_guard<std::mutex> lock(g_active_mutex);
                g_active_pipeline = pipeline;
            }
            if (pipeline)
            {
                ResourceIO::setImageLoadHook([pipeline](const std::string &path, bool force_rgba) {
                    return pipeline->onImageLoadHook(path, force_rgba);
                });
                ResourceIO::setModelLoadHook([pipeline](const std::string &path) {
                    return pipeline->onModelLoadHook(path);
                });
                ResourceIO::setBytesLoadHook([pipeline](const std::string &path, std::vector<uint8_t> &out) {
                    return pipeline->onBytesLoadHook(path, out);
                });
                ResourceIO::setTextLoadHook([pipeline](const std::string &path, std::string &out) {
                    return pipeline->onTextLoadHook(path, out);
                });
            }
            else
            {
                ResourceIO::setImageLoadHook(nullptr);
                ResourceIO::setModelLoadHook(nullptr);
                ResourceIO::setBytesLoadHook(nullptr);
                ResourceIO::setTextLoadHook(nullptr);
            }
        }

        bool AssetPipeline::initialize(const std::string &asset_root, bool install_io_hooks)
        {
            AssetPipelineConfig cfg;
            cfg.asset_root = asset_root;
            cfg.install_io_hooks = install_io_hooks;
            return initialize(cfg);
        }

        bool AssetPipeline::initialize(const AssetPipelineConfig &config)
        {
            shutdown();

            std::unique_lock<std::recursive_mutex> lock(mutex_);
            asset_root_ = normalizeSlashes(config.asset_root.empty() ? "assets" : config.asset_root);
            initial_asset_root_ = asset_root_;
            asset_root_canon_ = ResourceIO::canonicalPathIdentity(asset_root_);
            genesis_meta_dir_ = ResourceIO::joinPath(asset_root_, ".genesis");
            imported_dir_ = ResourceIO::joinPath(genesis_meta_dir_, "imported");
            defaults_file_path_ = ResourceIO::joinPath(genesis_meta_dir_, "import_defaults.json");
            ignored_file_path_ = ResourceIO::joinPath(genesis_meta_dir_, "ignored_folders.json");

            auto_reimport_ = config.auto_reimport;
            poll_interval_sec_ = std::max(0.05f, config.poll_interval_seconds);
            poll_accum_sec_ = 0.0f;

            loadProjectDefaultsLocked();
            loadIgnoredFoldersLocked();

            initialized_ = true;
            scan();

            if (config.install_io_hooks)
            {
                AssetPipeline *prev = active();
                if (prev != this) previous_active_ = prev;
                hooks_installed_ = true;
                lock.unlock();
                setActive(this);
            }

            GEN_LOG_INFO("[Assets] initialised pipeline at '%s' (%zu indexed assets, auto_reimport=%d)",
                         asset_root_.c_str(), assetCount(), (int)auto_reimport_);
            return true;
        }

        bool AssetPipeline::mountRoot(const std::string &new_asset_root)
        {
            if (new_asset_root.empty()) return false;
            const std::string cleaned = normalizeSlashes(new_asset_root);
            std::error_code ec;
            if (!fs::exists(fs::u8path(cleaned), ec) || !fs::is_directory(fs::u8path(cleaned), ec))
            {
                GEN_LOG_WARN("[Assets] mountRoot failed: '%s' is not an existing directory", cleaned.c_str());
                return false;
            }

            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                if (!initialized_)
                {
                    return initialize(cleaned, true);
                }

                ++scan_epoch_;
                snapshot_.reset();
                records_.clear();
                vpath_to_uid_.clear();
                canon_to_uid_.clear();
                reverse_deps_.clear();
                dep_stamps_.clear();
                type_defaults_.clear();
                ignored_folders_.clear();
                gtex_cache_.clear();
                model_cache_.clear();

                asset_root_ = cleaned;
                asset_root_canon_ = ResourceIO::canonicalPathIdentity(asset_root_);
                genesis_meta_dir_ = ResourceIO::joinPath(asset_root_, ".genesis");
                imported_dir_ = ResourceIO::joinPath(genesis_meta_dir_, "imported");
                defaults_file_path_ = ResourceIO::joinPath(genesis_meta_dir_, "import_defaults.json");
                ignored_file_path_ = ResourceIO::joinPath(genesis_meta_dir_, "ignored_folders.json");
                poll_accum_sec_ = 0.0f;

                loadProjectDefaultsLocked();
                loadIgnoredFoldersLocked();
                scan();
            }

            GEN_LOG_INFO("[Assets] remounted res:// -> '%s' (%zu indexed assets)",
                         asset_root_.c_str(), assetCount());
            return true;
        }

        std::string AssetPipeline::registerExternalFile(const std::string &file_path,
                                                        bool copy_into_root,
                                                        const std::string &dest_subdir,
                                                        std::string *error)
        {
            if (file_path.empty())
            {
                if (error) *error = "Empty file path.";
                return {};
            }

            const std::string phys = normalizeSlashes(file_path);
            std::error_code ec;
            if (!fs::exists(fs::u8path(phys), ec) || !fs::is_regular_file(fs::u8path(phys), ec))
            {
                if (error) *error = "File does not exist: " + phys;
                return {};
            }

            std::lock_guard<std::recursive_mutex> lock(mutex_);
            if (!initialized_)
            {
                if (error) *error = "AssetPipeline is not initialized.";
                return {};
            }

            // If user asked to copy into current res:// (and file isn't already inside res://)
            if (copy_into_root && !belongsToRoot(phys))
            {
                const std::string sub = trimRelPath(dest_subdir);
                const std::string target_dir = sub.empty() ? asset_root_ : ResourceIO::joinPath(asset_root_, sub);
                fs::create_directories(fs::u8path(target_dir), ec);
                const std::string fname = ResourceIO::pathFilename(phys);
                const std::string dst_phys = ResourceIO::joinPath(target_dir, fname);
                if (!ResourceIO::samePhysicalFile(phys, dst_phys))
                {
                    fs::copy_file(fs::u8path(phys), fs::u8path(dst_phys),
                                  fs::copy_options::overwrite_existing, ec);
                    if (ec)
                    {
                        if (error) *error = "Failed to copy file into res://: " + ec.message();
                        return {};
                    }
                }
                scan();
                if (const AssetRecord *copied = findRecordLocked(dst_phys))
                    return copied->virtual_path;
            }

            AssetRecord *rec = ensureExternalRecordLocked(phys);
            if (!rec)
            {
                if (error) *error = "Could not index file (path may be inside an ignored folder).";
                return {};
            }
            return rec->virtual_path;
        }

        void AssetPipeline::shutdown()
        {
            AssetPipeline *restore = nullptr;
            bool should_uninstall = false;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                if (!initialized_ && !hooks_installed_) return;
                if (hooks_installed_)
                {
                    should_uninstall = (active() == this);
                    restore = previous_active_;
                    previous_active_ = nullptr;
                    hooks_installed_ = false;
                }
                ++scan_epoch_;
                snapshot_.reset();
                records_.clear();
                vpath_to_uid_.clear();
                canon_to_uid_.clear();
                reverse_deps_.clear();
                dep_stamps_.clear();
                type_defaults_.clear();
                ignored_folders_.clear();
                gtex_cache_.clear();
                model_cache_.clear();
                pending_.reset();
                listeners_.clear();
                initialized_ = false;
            }
            if (should_uninstall)
                setActive(restore);
        }

        //======================================================================
        // Path Resolution
        //======================================================================
        std::string AssetPipeline::resolvePhysicalPath(const std::string &virtual_or_phys) const
        {
            if (virtual_or_phys.empty()) return {};
            if (virtual_or_phys.rfind("res://", 0) == 0)
            {
                const std::string rel = trimRelPath(virtual_or_phys.substr(6));
                return rel.empty() ? asset_root_ : ResourceIO::joinPath(asset_root_, rel);
            }
            if (virtual_or_phys.rfind("ext://", 0) == 0)
            {
                return virtual_or_phys.substr(6);
            }
            if (ResourceIO::fileExists(virtual_or_phys))
                return normalizeSlashes(virtual_or_phys);

            std::error_code ec;
            if (fs::is_directory(fs::u8path(virtual_or_phys), ec))
                return normalizeSlashes(virtual_or_phys);

            const std::string candidate = ResourceIO::joinPath(asset_root_, trimRelPath(virtual_or_phys));
            return normalizeSlashes(candidate);
        }

        bool AssetPipeline::belongsToRoot(const std::string &path) const
        {
            if (path.empty() || asset_root_canon_.empty()) return false;
            if (path.rfind("res://", 0) == 0) return true;
            const std::string phys = resolvePhysicalPath(path);
            const std::string canon = ResourceIO::canonicalPathIdentity(phys);
            if (canon == asset_root_canon_) return true;
            const std::string prefix = asset_root_canon_ + "/";
            return canon.rfind(prefix, 0) == 0;
        }

        std::string AssetPipeline::toVirtualPath(const std::string &path) const
        {
            if (path.empty()) return {};
            if (path.rfind("res://", 0) == 0)
            {
                const std::string rel = trimRelPath(path.substr(6));
                return "res://" + rel;
            }
            const std::string phys = resolvePhysicalPath(path);
            const std::string canon = ResourceIO::canonicalPathIdentity(phys);
            if (!asset_root_canon_.empty())
            {
                if (canon == asset_root_canon_) return "res://";
                const std::string prefix = asset_root_canon_ + "/";
                if (canon.rfind(prefix, 0) == 0)
                    return "res://" + canon.substr(prefix.size());
            }
            return "ext://" + canon;
        }

        //======================================================================
        // Folder Ignore Rules (`.gdignore` / `.genesisignore` + JSON list)
        //======================================================================
        void AssetPipeline::loadIgnoredFoldersLocked()
        {
            ignored_folders_.clear();
            if (!ResourceIO::fileExists(ignored_file_path_)) return;
            std::string txt;
            if (!ResourceIO::readFileTextDirect(ignored_file_path_, txt)) return;
            nlohmann::json j = nlohmann::json::parse(txt, nullptr, false);
            if (j.is_object() && j.contains("ignored_folders") && j["ignored_folders"].is_array())
            {
                for (const auto &el : j["ignored_folders"])
                {
                    if (el.is_string())
                    {
                        const std::string rel = trimRelPath(el.get<std::string>());
                        if (!rel.empty()) ignored_folders_.insert(rel);
                    }
                }
            }
        }

        bool AssetPipeline::saveIgnoredFoldersLocked() const
        {
            std::error_code ec;
            fs::create_directories(fs::u8path(genesis_meta_dir_), ec);
            std::vector<std::string> sorted(ignored_folders_.begin(), ignored_folders_.end());
            std::sort(sorted.begin(), sorted.end());
            nlohmann::json j = {{"ignored_folders", sorted}};
            const std::string dumped = j.dump(2);
            return ResourceIO::writeFile(ignored_file_path_, dumped.data(), dumped.size());
        }

        bool AssetPipeline::isFolderIgnored(const std::string &folder_path) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            const std::string vpath = toVirtualPath(folder_path);
            if (vpath.rfind("res://", 0) == 0)
            {
                const std::string rel = trimRelPath(vpath.substr(6));
                if (!rel.empty())
                {
                    for (const auto &ig : ignored_folders_)
                    {
                        if (rel == ig || rel.rfind(ig + "/", 0) == 0)
                            return true;
                    }
                }
            }

            const std::string phys = resolvePhysicalPath(folder_path);
            if (phys.empty()) return false;

            // Walk upward from `phys` up to `asset_root_` checking `.gdignore` / `.genesisignore`
            const std::string root_canon = asset_root_canon_;
            fs::path cur = fs::u8path(ResourceIO::canonicalPathIdentity(phys));
            for (int depth = 0; depth < 32 && !cur.empty(); ++depth)
            {
                const std::string cur_s = normalizeSlashes(cur.u8string());
                if (ResourceIO::fileExists(cur_s + "/.gdignore") ||
                    ResourceIO::fileExists(cur_s + "/.genesisignore"))
                {
                    return true;
                }
                if (cur_s == root_canon) break;
                const fs::path parent = cur.parent_path();
                if (parent == cur) break;
                cur = parent;
            }
            return false;
        }

        bool AssetPipeline::isPathIgnored(const std::string &path) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            const std::string phys = resolvePhysicalPath(path);
            std::error_code ec;
            if (fs::is_directory(fs::u8path(phys), ec))
                return isFolderIgnored(phys);
            return isFolderIgnored(ResourceIO::pathDirectory(phys));
        }

        std::vector<std::string> AssetPipeline::ignoredFolders() const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            std::set<std::string> out(ignored_folders_.begin(), ignored_folders_.end());

            std::error_code ec;
            if (fs::is_directory(fs::u8path(asset_root_), ec))
            {
                for (fs::recursive_directory_iterator it(fs::u8path(asset_root_), ec), end;
                     !ec && it != end; it.increment(ec))
                {
                    if (!it->is_directory(ec)) continue;
                    const std::string dname = it->path().filename().u8string();
                    if (isInternalPipelineDirName(dname))
                    {
                        it.disable_recursion_pending();
                        continue;
                    }
                    const std::string dpath = normalizeSlashes(it->path().u8string());
                    if (ResourceIO::fileExists(dpath + "/.gdignore") ||
                        ResourceIO::fileExists(dpath + "/.genesisignore"))
                    {
                        const std::string vp = toVirtualPath(dpath);
                        if (vp.rfind("res://", 0) == 0 && vp.size() > 6)
                            out.insert(vp.substr(6));
                        it.disable_recursion_pending();
                    }
                }
            }
            return std::vector<std::string>(out.begin(), out.end());
        }

        bool AssetPipeline::setFolderIgnored(const std::string &folder_path, bool ignored, bool write_gdignore)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            std::string rel;
            if (folder_path.rfind("res://", 0) == 0)
                rel = trimRelPath(folder_path.substr(6));
            else if (belongsToRoot(folder_path))
            {
                const std::string vp = toVirtualPath(folder_path);
                if (vp.rfind("res://", 0) == 0) rel = trimRelPath(vp.substr(6));
            }
            else
            {
                rel = trimRelPath(folder_path);
            }
            if (rel.empty()) return false;

            const std::string phys_dir = ResourceIO::joinPath(asset_root_, rel);
            const std::string gdignore_file = ResourceIO::joinPath(phys_dir, ".gdignore");
            const std::string genignore_file = ResourceIO::joinPath(phys_dir, ".genesisignore");

            if (ignored)
            {
                ignored_folders_.insert(rel);
                std::error_code ec;
                if (write_gdignore && fs::is_directory(fs::u8path(phys_dir), ec))
                {
                    const char marker[] = "";
                    ResourceIO::writeFile(gdignore_file, marker, 0);
                }
            }
            else
            {
                ignored_folders_.erase(rel);
                std::error_code ec;
                if (ResourceIO::fileExists(gdignore_file))
                    fs::remove(fs::u8path(gdignore_file), ec);
                if (ResourceIO::fileExists(genignore_file))
                    fs::remove(fs::u8path(genignore_file), ec);
            }

            saveIgnoredFoldersLocked();
            // Re-scan cleanly: NOTE that scan() NEVER deletes `<source>.import` sidecars
            // or non-orphan settings when a folder is ignored!
            scan();
            return true;
        }

        //======================================================================
        // Project Default Presets
        //======================================================================
        void AssetPipeline::loadProjectDefaultsLocked()
        {
            type_defaults_.clear();
            if (!ResourceIO::fileExists(defaults_file_path_)) return;
            std::string txt;
            if (!ResourceIO::readFileTextDirect(defaults_file_path_, txt)) return;
            nlohmann::json j = nlohmann::json::parse(txt, nullptr, false);
            if (!j.is_object() || !j.contains("defaults") || !j["defaults"].is_object()) return;

            for (auto it = j["defaults"].begin(); it != j["defaults"].end(); ++it)
            {
                ImportResourceType t{};
                if (parseImportResourceType(it.key(), t) && it.value().is_object())
                {
                    type_defaults_[(uint32_t)t] = sanitizeImportParams(t, it.value(), builtInDefaultParams(t));
                }
            }
        }

        bool AssetPipeline::saveProjectDefaultsLocked() const
        {
            std::error_code ec;
            fs::create_directories(fs::u8path(genesis_meta_dir_), ec);
            nlohmann::json root = {{"version", 1}, {"defaults", nlohmann::json::object()}};
            for (const auto &kv : type_defaults_)
            {
                const auto t = (ImportResourceType)kv.first;
                root["defaults"][importResourceTypeId(t)] = kv.second;
            }
            const std::string dumped = root.dump(2);
            return ResourceIO::writeFile(defaults_file_path_, dumped.data(), dumped.size());
        }

        nlohmann::json AssetPipeline::getDefaultImportParams(ImportResourceType type) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            auto it = type_defaults_.find((uint32_t)type);
            if (it != type_defaults_.end())
                return sanitizeImportParams(type, it->second, builtInDefaultParams(type));
            return builtInDefaultParams(type);
        }

        bool AssetPipeline::setDefaultImportParams(ImportResourceType type,
                                                   const nlohmann::json &defaults,
                                                   bool reimport_unoverridden)
        {
            std::vector<AssetRecord> updated_notifications;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                const nlohmann::json clean = sanitizeImportParams(type, defaults, getDefaultImportParams(type));
                ++scan_epoch_;
                type_defaults_[(uint32_t)type] = clean;
                saveProjectDefaultsLocked();

                for (auto &kv : records_)
                {
                    AssetRecord &rec = kv.second;
                    if (rec.import_type == type && !rec.has_custom_sidecar)
                    {
                        rec.params = clean;
                        gtex_cache_.erase(rec.uid);
                        model_cache_.erase(rec.uid);
                        if (reimport_unoverridden)
                        {
                            if (runImportLocked(rec))
                                updated_notifications.push_back(rec);
                        }
                        else
                        {
                            rec.state = ImportState::Dirty;
                        }
                    }
                }
            }
            notifyListenersUnlocked(updated_notifications);
            return true;
        }

        bool AssetPipeline::resetDefaultImportParams(ImportResourceType type, bool reimport_unoverridden)
        {
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                type_defaults_.erase((uint32_t)type);
                saveProjectDefaultsLocked();
            }
            return setDefaultImportParams(type, builtInDefaultParams(type), reimport_unoverridden);
        }

        size_t AssetPipeline::applyDefaultsToMatchingAssets(ImportResourceType type, bool overwrite_custom_sidecars)
        {
            std::vector<std::string> targets;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                const nlohmann::json def = getDefaultImportParams(type);
                for (auto &kv : records_)
                {
                    AssetRecord &rec = kv.second;
                    if (rec.import_type != type) continue;
                    if (rec.has_custom_sidecar && !overwrite_custom_sidecars) continue;
                    rec.params = def;
                    if (rec.has_custom_sidecar) writeSidecarLocked(rec);
                    targets.push_back(rec.virtual_path);
                }
            }
            return reimportAssets(targets);
        }

        //======================================================================
        // `.import` Sidecar Serialization
        //======================================================================
        bool AssetPipeline::readSidecarLocked(AssetRecord &rec)
        {
            if (!ResourceIO::fileExists(rec.sidecar_path))
            {
                rec.has_custom_sidecar = false;
                rec.sidecar_mtime_ns = 0;
                return false;
            }

            std::string txt;
            if (!ResourceIO::readFileTextDirect(rec.sidecar_path, txt))
                return false;

            nlohmann::json j = nlohmann::json::parse(txt, nullptr, false);
            if (!j.is_object()) return false;

            ImportResourceType parsed_type = rec.import_type;
            if (j.contains("remap") && j["remap"].is_object() && j["remap"].contains("importer_type") &&
                j["remap"]["importer_type"].is_string())
            {
                parseImportResourceType(j["remap"]["importer_type"].get<std::string>(), parsed_type);
            }
            else if (j.contains("import_as") && j["import_as"].is_string())
            {
                parseImportResourceType(j["import_as"].get<std::string>(), parsed_type);
            }

            rec.import_type = parsed_type;
            rec.major_class = majorClassForType(parsed_type);

            const nlohmann::json raw_params = (j.contains("params") && j["params"].is_object())
                                                  ? j["params"]
                                                  : nlohmann::json::object();
            rec.params = sanitizeImportParams(parsed_type, raw_params, getDefaultImportParams(parsed_type));
            rec.has_custom_sidecar = true;

            uint64_t sc_sz = 0;
            statFileFast(rec.sidecar_path, sc_sz, rec.sidecar_mtime_ns);
            return true;
        }

        bool AssetPipeline::writeSidecarLocked(const AssetRecord &rec) const
        {
            nlohmann::json j = {
                {"format_version", 1},
                {"remap", {
                    {"uid", rec.uid},
                    {"source", rec.virtual_path},
                    {"major_class", assetMajorClassName(rec.major_class)},
                    {"importer_type", importResourceTypeId(rec.import_type)},
                    {"artifact", rec.artifact_path},
                }},
                {"deps", {
                    {"source_file", rec.virtual_path},
                    {"sub_files", rec.dependencies},
                }},
                {"params", rec.params},
            };
            const std::string dumped = j.dump(2);
            return ResourceIO::writeFile(rec.sidecar_path, dumped.data(), dumped.size());
        }

        //======================================================================
        // Scanning & Change Detection (with Dependency Cascade & Safe Ignore!)
        //======================================================================
        size_t AssetPipeline::scan()
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);

            auto disk = prepareScanLocked(true);
            if (!disk->read()) return records_.size();
            snapshot_ = disk;
            return applyScanLocked(*disk);
        }

        size_t AssetPipeline::applyScanLocked(const DiskSnapshot &disk)
        {
            ++scan_epoch_;
            std::unordered_set<std::string> seen_uids;
            for (const auto &entry : disk.entries)
            {
                const auto &[phys, canon, vpath, uid] = entry;
                const auto &stamp = disk.files.at(phys);
                if (!stamp.present) continue;
                seen_uids.insert(uid);
                const std::string rel = vpath.rfind("res://", 0) == 0 ? vpath.substr(6) : "";
                const auto fsize = stamp.size;
                const auto fmtime = stamp.mtime;
                auto existing = records_.find(uid);
                if (existing == records_.end())
                {
                    AssetRecord rec;
                    rec.uid = uid;
                    rec.virtual_path = vpath;
                    rec.relative_path = rel;
                    rec.source_path = phys;
                    rec.canonical_path = canon;
                    rec.sidecar_path = phys + ".import";
                    rec.import_type = defaultImportTypeForPath(phys);
                    rec.major_class = majorClassForType(rec.import_type);
                    rec.params = getDefaultImportParams(rec.import_type);
                    rec.source_size = fsize;
                    rec.source_mtime_ns = fmtime;
                    rec.content_hash = stamp.hash;
                    rec.state = (rec.major_class == AssetMajorClass::AnyFile &&
                                 rec.import_type == ImportResourceType::Keep)
                                    ? ImportState::Passthrough
                                    : ImportState::Unimported;
                    readSidecarLocked(rec);
                    rec.dependencies = scanAssetDependencies(phys, asset_root_);
                    // Check if an existing generated artifact in `.genesis/imported/` is already present
                    const std::string expected_ext = [&]() -> std::string {
                        if (isImageImportType(rec.import_type)) return "gtex";
                        if (isModelImportType(rec.import_type)) return "gmdl.json";
                        if (rec.import_type == ImportResourceType::AudioStream) return "gaud.wav";
                        if (rec.import_type == ImportResourceType::VideoStream) return "gvid.json";
                        if (rec.import_type == ImportResourceType::FontSDF) return "gfnt.json";
                        if (rec.import_type == ImportResourceType::TextFile ||
                            rec.import_type == ImportResourceType::ScriptAsset ||
                            rec.import_type == ImportResourceType::ShaderSource) return "gtxt";
                        if (rec.import_type == ImportResourceType::RawBytes) return "graw";
                        if (rec.import_type == ImportResourceType::Keep) return "gkeep.json";
                        return "gmeta.json";
                    }();
                    const std::string cand_art = ResourceIO::joinPath(imported_dir_, uid + "." + expected_ext);
                    if (ResourceIO::fileExists(cand_art))
                    {
                        rec.artifact_path = cand_art;
                        rec.state = ImportState::UpToDate;
                        // A .gtxt is plain transformed text with no source or
                        // settings fingerprint. A cold mount cannot infer freshness
                        // from its path or timestamps (e.g. after a branch switch).
                        // Validate only when discovering the record, never per frame.
                        if (expected_ext == "gtxt")
                        {
                            std::string source, cached;
                            if (!ResourceIO::readFileTextDirect(phys, source) ||
                                !ResourceIO::readFileTextDirect(cand_art, cached) ||
                                transformImportedText(source, rec.params) != cached)
                                rec.state = ImportState::Dirty;
                        }
                        const bool sequence = rec.import_type == ImportResourceType::SpriteSequence;
                        if (sequence || rec.import_type == ImportResourceType::VideoStream)
                        {
                            const auto secondary = ResourceIO::joinPath(
                                imported_dir_, uid + (sequence ? ".gseq.json" : ".poster.gtex"));
                            if (ResourceIO::fileExists(secondary))
                            {
                                rec.secondary_artifact = secondary;
                                if (sequence && !restoreSequenceCache(rec)) rec.state = ImportState::Dirty;
                            }
                            else if (sequence) rec.state = ImportState::Dirty;
                        }
                    }
                    records_[uid] = std::move(rec);
                }
                else
                {
                    AssetRecord &rec = existing->second;
                    rec.source_path = phys;
                    rec.canonical_path = canon;
                    // Re-read sidecar if newly created or updated
                    if (stamp.has_sidecar)
                    {
                        if (stamp.sidecar != rec.sidecar_mtime_ns)
                        {
                            readSidecarLocked(rec);
                            rec.state = ImportState::Dirty;
                        }
                    }
                }
            }

            // Preserve external (`ext://`) records if their physical file still exists;
            // for `res://` records missing from `seen_uids`, distinguish:
            //   Case A: Source file STILL EXISTS on disk -> folder was IGNORED!
            //           Evict from visible `records_` ONLY; NEVER delete `.import` sidecar!
            //   Case B: Source file was PHYSICALLY DELETED -> remove orphan artifacts too.
            for (auto it = records_.begin(); it != records_.end();)
            {
                AssetRecord &rec = it->second;
                if (rec.virtual_path.rfind("ext://", 0) == 0)
                {
                    auto file = disk.files.find(rec.source_path);
                    if (file != disk.files.end() && !file->second.present)
                    {
                        gtex_cache_.erase(rec.uid);
                        model_cache_.erase(rec.uid);
                        it = records_.erase(it);
                    }
                    else
                    {
                        ++it;
                    }
                    continue;
                }

                if (seen_uids.find(it->first) == seen_uids.end())
                {
                    const bool physically_exists = ResourceIO::fileExists(rec.source_path);
                    if (!physically_exists)
                    {
                        // Physically deleted source: safe to clean generated cache artifacts
                        std::error_code rm_ec;
                        if (!rec.artifact_path.empty() && ResourceIO::fileExists(rec.artifact_path))
                            fs::remove(fs::u8path(rec.artifact_path), rm_ec);
                        if (!rec.secondary_artifact.empty() && ResourceIO::fileExists(rec.secondary_artifact))
                            fs::remove(fs::u8path(rec.secondary_artifact), rm_ec);
                    }
                    gtex_cache_.erase(rec.uid);
                    model_cache_.erase(rec.uid);
                    it = records_.erase(it);
                }
                else
                {
                    ++it;
                }
            }

            // Rebuild fast lookup maps & reverse dependency graph
            vpath_to_uid_.clear();
            canon_to_uid_.clear();
            for (const auto &kv : records_)
            {
                vpath_to_uid_[kv.second.virtual_path] = kv.first;
                if (!kv.second.canonical_path.empty())
                    canon_to_uid_[kv.second.canonical_path] = kv.first;
            }
            rebuildReverseDependenciesLocked();
            return records_.size();
        }

        void AssetPipeline::rebuildReverseDependenciesLocked()
        {
            reverse_deps_.clear();
            for (const auto &kv : records_)
            {
                for (const std::string &dep_canon : kv.second.dependencies)
                {
                    reverse_deps_[dep_canon].push_back(kv.first);
                    if (dep_stamps_.find(dep_canon) == dep_stamps_.end())
                    {
                        uint64_t sz = 0;
                        int64_t mt = 0;
                        const uint64_t ch = statFileFast(dep_canon, sz, mt) ? computeFastContentHash(dep_canon, sz, mt) : 0;
                        dep_stamps_[dep_canon] = {ch, mt};
                    }
                }
            }
        }

        void AssetPipeline::update(float delta_seconds)
        {
            if (!initialized_ || !auto_reimport_) return;
            poll_accum_sec_ += std::max(0.0f, delta_seconds);
#if !defined(__EMSCRIPTEN__)
            if (pending_)
            {
                if (pending_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
                auto done = std::move(pending_);
                try { if (auto disk = done->result.get()) applyPoll(true, std::move(disk)); }
                catch (const std::exception &e) { GEN_LOG_WARN("[Assets] scan failed: %s", e.what()); }
                return;
            }
#endif
            if (poll_accum_sec_ < poll_interval_sec_) return;
            poll_accum_sec_ = 0.0f;
#if defined(__EMSCRIPTEN__)
            // Web builds have no worker threads. Reuse stamps wherever available.
            auto disk = prepareScanLocked(true);
            if (disk->read()) applyPoll(true, std::move(disk));
#else
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            try
            {
                auto job = std::make_unique<PendingScan>();
                job->result = std::async(std::launch::async, [disk = prepareScanLocked(true)] {
                    return disk->read() ? disk : nullptr;
                });
                pending_ = std::move(job);
            }
            catch (const std::system_error &e)
            {
                GEN_LOG_WARN("[Assets] cannot start background scan: %s", e.what());
            }
#endif
        }

        PollSummary AssetPipeline::pollChanges(bool force_reimport_dirty)
        {
            return applyPoll(force_reimport_dirty, nullptr);
        }

        PollSummary AssetPipeline::applyPoll(bool force_reimport_dirty, std::shared_ptr<DiskSnapshot> disk)
        {
            PollSummary summary;
            std::vector<AssetRecord> updated_notifications;

            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                if (!initialized_) return summary;

                if (disk && disk->epoch != scan_epoch_) return summary;
                if (!disk)
                {
                    disk = prepareScanLocked(false);
                    if (!disk->read()) return summary;
                }
                snapshot_ = disk;
                const size_t before_count = records_.size();
                std::unordered_set<std::string> prev_uids;
                prev_uids.reserve(before_count);
                for (const auto &kv : records_) prev_uids.insert(kv.first);

                applyScanLocked(*disk);

                for (const auto &kv : records_)
                {
                    if (prev_uids.find(kv.first) == prev_uids.end())
                        ++summary.added;
                }
                for (const auto &old_uid : prev_uids)
                {
                    if (records_.find(old_uid) == records_.end())
                        ++summary.removed;
                }

                std::unordered_set<std::string> dirty_uids;

                // 1. Check direct source & sidecar changes across all indexed records
                for (auto &kv : records_)
                {
                    AssetRecord &rec = kv.second;
                    const auto file = disk->files.find(rec.source_path);
                    if (file == disk->files.end() || !file->second.present) continue;
                    const auto &stamp = file->second;
                    const auto sz = stamp.size, ch = stamp.hash;
                    const auto mt = stamp.mtime;
                    if (sz != rec.source_size || mt != rec.source_mtime_ns || ch != rec.content_hash)
                    {
                        rec.source_size = sz;
                        rec.source_mtime_ns = mt;
                        rec.content_hash = ch;
                        rec.state = ImportState::Dirty;
                        gtex_cache_.erase(rec.uid);
                        model_cache_.erase(rec.uid);
                        dirty_uids.insert(rec.uid);
                        ++summary.modified;
                    }

                    if (stamp.has_sidecar)
                    {
                        if (!rec.has_custom_sidecar || stamp.sidecar != rec.sidecar_mtime_ns)
                        {
                            readSidecarLocked(rec);
                            rec.state = ImportState::Dirty;
                            gtex_cache_.erase(rec.uid);
                            model_cache_.erase(rec.uid);
                            dirty_uids.insert(rec.uid);
                        }
                    }

                    if (rec.state == ImportState::Dirty)
                        dirty_uids.insert(rec.uid);
                }

                // 2. Check external / sub-file dependency modifications (e.g. `mesh.bin` -> `triangle.gltf`)
                for (auto &dep_kv : reverse_deps_)
                {
                    const std::string &dep_canon = dep_kv.first;
                    bool changed = false;
                    auto dep = disk->files.find(dep_canon);
                    if (dep != disk->files.end())
                    {
                        // Missing files carry the zero stamp. Detect both removal and restoration,
                        // even when the replacement has identical contents and timestamps.
                        auto &previous = dep_stamps_[dep_canon];
                        const auto current = std::make_pair(dep->second.hash, dep->second.mtime);
                        changed = previous != current;
                        previous = current;
                    }

                    // Also check if the dependency itself was marked dirty in step 1
                    auto dep_uid_it = canon_to_uid_.find(dep_canon);
                    if (dep_uid_it != canon_to_uid_.end() && dirty_uids.count(dep_uid_it->second) > 0)
                        changed = true;

                    if (changed)
                    {
                        for (const std::string &parent_uid : dep_kv.second)
                        {
                            auto pit = records_.find(parent_uid);
                            if (pit != records_.end())
                            {
                                pit->second.state = ImportState::Dirty;
                                gtex_cache_.erase(parent_uid);
                                model_cache_.erase(parent_uid);
                                if (dirty_uids.insert(parent_uid).second)
                                    ++summary.cascaded;
                            }
                        }
                    }
                }

                // 3. Reimport all dirty records when auto-reimport / force_reimport_dirty is active
                if (force_reimport_dirty && !dirty_uids.empty())
                {
                    for (const std::string &uid : dirty_uids)
                    {
                        auto it = records_.find(uid);
                        if (it == records_.end()) continue;
                        if (runImportLocked(it->second))
                        {
                            ++summary.reimported;
                            summary.reimported_paths.push_back(it->second.virtual_path);
                            updated_notifications.push_back(it->second);
                        }
                    }
                    rebuildReverseDependenciesLocked();
                }
            }

            notifyListenersUnlocked(updated_notifications);
            return summary;
        }

        //======================================================================
        // Lookup & Record Helpers
        //======================================================================
        const AssetRecord *AssetPipeline::findRecordLocked(const std::string &path) const
        {
            if (path.empty()) return nullptr;
            const std::string vpath = toVirtualPath(path);
            auto vit = vpath_to_uid_.find(vpath);
            if (vit != vpath_to_uid_.end())
            {
                auto rit = records_.find(vit->second);
                if (rit != records_.end()) return &rit->second;
            }

            const std::string phys = resolvePhysicalPath(path);
            const std::string canon = ResourceIO::canonicalPathIdentity(phys);
            auto cit = canon_to_uid_.find(canon);
            if (cit != canon_to_uid_.end())
            {
                auto rit = records_.find(cit->second);
                if (rit != records_.end()) return &rit->second;
            }

            // Fallback inode scan for symlink aliases created after indexing
            if (ResourceIO::fileExists(phys))
            {
                for (const auto &kv : records_)
                {
                    if (ResourceIO::samePhysicalFile(kv.second.source_path, phys))
                        return &kv.second;
                }
            }
            return nullptr;
        }

        AssetRecord *AssetPipeline::findRecordMutableLocked(const std::string &path)
        {
            return const_cast<AssetRecord *>(findRecordLocked(path));
        }

        AssetRecord *AssetPipeline::ensureExternalRecordLocked(const std::string &path)
        {
            if (AssetRecord *existing = findRecordMutableLocked(path))
                return existing;

            const std::string phys = resolvePhysicalPath(path);
            if (!ResourceIO::fileExists(phys)) return nullptr;
            if (belongsToRoot(phys) && isPathIgnored(phys)) return nullptr;

            // If inside root and newly created since last scan, scan() picks it up cleanly
            if (belongsToRoot(phys))
            {
                scan();
                return findRecordMutableLocked(path);
            }

            const std::string canon = ResourceIO::canonicalPathIdentity(phys);
            const std::string vpath = "ext://" + canon;
            const std::string uid = hexUid64(fnv1a64String(vpath));

            uint64_t fsize = 0;
            int64_t fmtime = 0;
            statFileFast(phys, fsize, fmtime);

            AssetRecord rec;
            rec.uid = uid;
            rec.virtual_path = vpath;
            rec.relative_path = ResourceIO::pathFilename(phys);
            rec.source_path = canon;
            rec.canonical_path = canon;
            rec.sidecar_path = canon + ".import";
            rec.import_type = defaultImportTypeForPath(canon);
            rec.major_class = majorClassForType(rec.import_type);
            rec.params = getDefaultImportParams(rec.import_type);
            rec.source_size = fsize;
            rec.source_mtime_ns = fmtime;
            rec.content_hash = computeFastContentHash(canon, fsize, fmtime);
            readSidecarLocked(rec);
            rec.dependencies = scanAssetDependencies(canon, asset_root_);

            ++scan_epoch_;
            records_[uid] = std::move(rec);
            vpath_to_uid_[vpath] = uid;
            canon_to_uid_[canon] = uid;
            rebuildReverseDependenciesLocked();
            return &records_[uid];
        }

        std::vector<AssetRecord> AssetPipeline::listAssets() const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            std::vector<AssetRecord> out;
            out.reserve(records_.size());
            for (const auto &kv : records_)
                out.push_back(kv.second);
            std::sort(out.begin(), out.end(), [](const AssetRecord &a, const AssetRecord &b) {
                return a.virtual_path < b.virtual_path;
            });
            return out;
        }

        std::vector<std::string> AssetPipeline::listDirectories(bool include_ignored) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            if (!snapshot_) return {""};
            return include_ignored ? snapshot_->all : snapshot_->visible;
        }

        const AssetRecord *AssetPipeline::findAsset(const std::string &path) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            return findRecordLocked(path);
        }

        size_t AssetPipeline::assetCount() const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            return records_.size();
        }

        //======================================================================
        // Editing Import Parameters, Switching Types & Reimporting
        //======================================================================
        nlohmann::json AssetPipeline::getImportParams(const std::string &path) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            if (const AssetRecord *rec = findRecordLocked(path))
                return rec->params;
            const ImportResourceType def_t = defaultImportTypeForPath(path);
            return getDefaultImportParams(def_t);
        }

        ImportResourceType AssetPipeline::getAssetImportType(const std::string &path) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            if (const AssetRecord *rec = findRecordLocked(path))
                return rec->import_type;
            return defaultImportTypeForPath(path);
        }

        bool AssetPipeline::setImportParams(const std::string &path,
                                            const nlohmann::json &params,
                                            bool immediate_reimport)
        {
            std::vector<AssetRecord> updated_notifications;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                AssetRecord *rec = ensureExternalRecordLocked(path);
                if (!rec) return false;

                ++scan_epoch_;
                rec->params = sanitizeImportParams(rec->import_type, params, rec->params);
                rec->has_custom_sidecar = true;
                if (!writeSidecarLocked(*rec)) return false;
                uint64_t sc_sz = 0;
                statFileFast(rec->sidecar_path, sc_sz, rec->sidecar_mtime_ns);

                gtex_cache_.erase(rec->uid);
                model_cache_.erase(rec->uid);
                rec->state = ImportState::Dirty;

                if (immediate_reimport)
                {
                    if (!runImportLocked(*rec)) return false;
                    updated_notifications.push_back(*rec);
                }
            }
            notifyListenersUnlocked(updated_notifications);
            return true;
        }

        bool AssetPipeline::setAssetImportType(const std::string &path,
                                               ImportResourceType new_type,
                                               bool keep_compatible_params,
                                               bool immediate_reimport)
        {
            std::vector<AssetRecord> updated_notifications;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                AssetRecord *rec = ensureExternalRecordLocked(path);
                if (!rec) return false;

                ++scan_epoch_;
                const nlohmann::json old_params = rec->params;
                rec->import_type = new_type;
                rec->major_class = majorClassForType(new_type);

                const nlohmann::json base_defaults = getDefaultImportParams(new_type);
                rec->params = keep_compatible_params
                                  ? sanitizeImportParams(new_type, old_params, base_defaults)
                                  : base_defaults;
                rec->has_custom_sidecar = true;
                if (!writeSidecarLocked(*rec)) return false;
                uint64_t sc_sz = 0;
                statFileFast(rec->sidecar_path, sc_sz, rec->sidecar_mtime_ns);

                gtex_cache_.erase(rec->uid);
                model_cache_.erase(rec->uid);
                rec->state = ImportState::Dirty;

                if (immediate_reimport)
                {
                    if (!runImportLocked(*rec)) return false;
                    updated_notifications.push_back(*rec);
                }
            }
            notifyListenersUnlocked(updated_notifications);
            return true;
        }

        bool AssetPipeline::revertAssetParamsToDefault(const std::string &path, bool immediate_reimport)
        {
            std::vector<AssetRecord> updated_notifications;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                AssetRecord *rec = findRecordMutableLocked(path);
                if (!rec) return false;

                ++scan_epoch_;
                rec->params = getDefaultImportParams(rec->import_type);
                if (ResourceIO::fileExists(rec->sidecar_path))
                {
                    std::error_code ec;
                    fs::remove(fs::u8path(rec->sidecar_path), ec);
                }
                rec->has_custom_sidecar = false;
                rec->sidecar_mtime_ns = 0;
                gtex_cache_.erase(rec->uid);
                model_cache_.erase(rec->uid);
                rec->state = ImportState::Dirty;

                if (immediate_reimport)
                {
                    if (!runImportLocked(*rec)) return false;
                    updated_notifications.push_back(*rec);
                }
            }
            notifyListenersUnlocked(updated_notifications);
            return true;
        }

        bool AssetPipeline::runImportLocked(AssetRecord &rec, std::string *error)
        {
            GS_PROFILE_SCOPE(Import);
            if (Profile::current) Profile::current->import_path = rec.virtual_path;
            ++scan_epoch_;
            gtex_cache_.erase(rec.uid);
            model_cache_.erase(rec.uid);

            uint64_t sz = 0;
            int64_t mt = 0;
            if (statFileFast(rec.source_path, sz, mt))
            {
                rec.source_size = sz;
                rec.source_mtime_ns = mt;
                rec.content_hash = computeFastContentHash(rec.source_path, sz, mt);
            }

            ImportExecutionResult exec = executeAssetImport(rec, asset_root_, imported_dir_);
            if (!exec.ok)
            {
                if (rec.import_type == ImportResourceType::SpriteSequence && !exec.dependencies.empty())
                {
                    // An initially missing frame should trigger the same retry as a modified frame.
                    rec.dependencies = std::move(exec.dependencies);
                    rebuildReverseDependenciesLocked();
                }
                rec.state = ImportState::Failed;
                rec.last_error = exec.error;
                if (error) *error = exec.error;
                GEN_LOG_WARN("[Assets] import failed for '%s': %s", rec.virtual_path.c_str(), exec.error.c_str());
                return false;
            }

            // Clean previous artifact if extension changed (e.g. Texture2D .gtex -> RawBytes .graw)
            if (!rec.artifact_path.empty() && rec.artifact_path != exec.artifact_path &&
                ResourceIO::fileExists(rec.artifact_path))
            {
                std::error_code ec;
                fs::remove(fs::u8path(rec.artifact_path), ec);
            }

            if (!rec.secondary_artifact.empty() && rec.secondary_artifact != exec.secondary_artifact)
            {
                std::error_code ec;
                fs::remove(fs::u8path(rec.secondary_artifact), ec);
            }
            rec.artifact_path = exec.artifact_path;
            rec.secondary_artifact = exec.secondary_artifact;
            rec.metadata = std::move(exec.metadata);
            rec.dependencies = std::move(exec.dependencies);
            rec.last_error.clear();
            rec.state = ImportState::UpToDate;
            ++rec.import_generation;

            if (exec.gtex) gtex_cache_[rec.uid] = std::move(exec.gtex);
            if (exec.model) model_cache_[rec.uid] = std::move(exec.model);
            if (gtex_cache_.count(rec.uid)) touchGtexCacheLocked(rec.uid);
            if (model_cache_.count(rec.uid)) touchModelCacheLocked(rec.uid);
            autoTrimCpuCachesLocked();

            if (rec.has_custom_sidecar)
            {
                writeSidecarLocked(rec);
                uint64_t sc_sz = 0;
                statFileFast(rec.sidecar_path, sc_sz, rec.sidecar_mtime_ns);
            }

            rebuildReverseDependenciesLocked();
            return true;
        }

        bool AssetPipeline::reimport(const std::string &path, std::string *error)
        {
            std::vector<AssetRecord> updated_notifications;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                AssetRecord *rec = ensureExternalRecordLocked(path);
                if (!rec)
                {
                    if (error) *error = "Asset not found or located in an ignored folder: " + path;
                    return false;
                }
                if (ResourceIO::fileExists(rec->sidecar_path))
                    readSidecarLocked(*rec);
                if (!runImportLocked(*rec, error))
                    return false;
                updated_notifications.push_back(*rec);
            }
            notifyListenersUnlocked(updated_notifications);
            return true;
        }

        size_t AssetPipeline::reimportAssets(const std::vector<std::string> &paths, std::vector<std::string> *errors)
        {
            std::vector<AssetRecord> updated_notifications;
            size_t ok_count = 0;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                std::unordered_set<std::string> processed_uids;
                for (const std::string &p : paths)
                {
                    AssetRecord *rec = ensureExternalRecordLocked(p);
                    if (!rec)
                    {
                        if (errors) errors->push_back("Missing or ignored asset: " + p);
                        continue;
                    }
                    if (!processed_uids.insert(rec->uid).second) continue; // Deduplicate aliases in batch!

                    if (ResourceIO::fileExists(rec->sidecar_path))
                        readSidecarLocked(*rec);

                    std::string err;
                    if (runImportLocked(*rec, &err))
                    {
                        ++ok_count;
                        updated_notifications.push_back(*rec);
                    }
                    else if (errors)
                    {
                        errors->push_back(rec->virtual_path + ": " + err);
                    }
                }
            }
            notifyListenersUnlocked(updated_notifications);
            return ok_count;
        }

        size_t AssetPipeline::reimportAll(bool persist_sidecars)
        {
            std::vector<AssetRecord> updated_notifications;
            size_t ok_count = 0;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                scan();
                for (auto &kv : records_)
                {
                    AssetRecord &rec = kv.second;
                    if (persist_sidecars) rec.has_custom_sidecar = true;
                    if (runImportLocked(rec))
                    {
                        ++ok_count;
                        updated_notifications.push_back(rec);
                    }
                }
            }
            notifyListenersUnlocked(updated_notifications);
            return ok_count;
        }

        //======================================================================
        // Generated Artifacts Inspection & Cleanup
        //======================================================================
        std::vector<GeneratedFileEntry> AssetPipeline::listGeneratedFiles() const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            std::vector<GeneratedFileEntry> out;
            std::error_code ec;
            if (!fs::is_directory(fs::u8path(imported_dir_), ec)) return out;

            for (fs::directory_iterator it(fs::u8path(imported_dir_), ec), end; !ec && it != end; it.increment(ec))
            {
                if (!it->is_regular_file(ec)) continue;
                GeneratedFileEntry e;
                e.artifact_path = normalizeSlashes(it->path().u8string());
                e.file_name = it->path().filename().u8string();
                e.size_bytes = (uint64_t)it->file_size(ec);

                // Extract leading 16-hex UID
                const size_t dot = e.file_name.find('.');
                const std::string uid_prefix = (dot == std::string::npos) ? e.file_name : e.file_name.substr(0, dot);
                auto rit = records_.find(uid_prefix);
                if (rit != records_.end())
                {
                    e.source_virtual_path = rit->second.virtual_path;
                    e.import_type = rit->second.import_type;
                    e.orphan = false;
                }
                else
                {
                    e.orphan = true;
                }
                out.push_back(std::move(e));
            }
            std::sort(out.begin(), out.end(), [](const GeneratedFileEntry &a, const GeneratedFileEntry &b) {
                return a.file_name < b.file_name;
            });
            return out;
        }

        size_t AssetPipeline::cleanOrphanGeneratedFiles()
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            const auto entries = listGeneratedFiles();
            size_t removed = 0;
            std::error_code ec;
            for (const auto &e : entries)
            {
                if (!e.orphan) continue;
                if (fs::remove(fs::u8path(e.artifact_path), ec))
                    ++removed;
            }
            return removed;
        }

        size_t AssetPipeline::cleanAllGeneratedFiles()
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            ++scan_epoch_;
            const auto entries = listGeneratedFiles();
            size_t removed = 0;
            std::error_code ec;
            for (const auto &e : entries)
            {
                if (fs::remove(fs::u8path(e.artifact_path), ec))
                    ++removed;
            }
            gtex_cache_.clear();
            model_cache_.clear();
            for (auto &kv : records_)
            {
                kv.second.artifact_path.clear();
                kv.second.secondary_artifact.clear();
                if (kv.second.state == ImportState::UpToDate)
                    kv.second.state = ImportState::Unimported;
            }
            return removed;
        }

        //======================================================================
        // Typed Runtime Resource Accessors & Transparent IO Hooks
        //======================================================================
        bool AssetPipeline::loadBytes(const std::string &path, std::vector<uint8_t> &out) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            const AssetRecord *rec = findRecordLocked(path);
            const std::string phys = rec ? rec->source_path : resolvePhysicalPath(path);

            if (rec)
            {
                if (rec->import_type == ImportResourceType::RawBytes)
                {
                    if (!rec->artifact_path.empty() && rec->state == ImportState::UpToDate &&
                        ResourceIO::fileExists(rec->artifact_path))
                    {
                        return ResourceIO::readFileDirect(rec->artifact_path, out);
                    }
                    if (!ResourceIO::readFileDirect(phys, out)) return false;
                    const int max_b = rec->params.value("max_bytes", 0);
                    if (max_b > 0 && out.size() > (size_t)max_b) out.resize((size_t)max_b);
                    return true;
                }
                if (rec->import_type == ImportResourceType::TextFile ||
                    rec->import_type == ImportResourceType::ScriptAsset ||
                    rec->import_type == ImportResourceType::ShaderSource)
                {
                    std::string txt;
                    if (!loadText(path, txt)) return false;
                    out.assign(reinterpret_cast<const uint8_t *>(txt.data()),
                               reinterpret_cast<const uint8_t *>(txt.data()) + txt.size());
                    return true;
                }
            }
            return ResourceIO::readFileDirect(phys, out);
        }

        bool AssetPipeline::loadText(const std::string &path, std::string &out) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            const AssetRecord *rec = findRecordLocked(path);
            const std::string phys = rec ? rec->source_path : resolvePhysicalPath(path);

            if (rec && rec->import_type == ImportResourceType::Keep)
                return ResourceIO::readFileTextDirect(phys, out);

            if (rec && !rec->artifact_path.empty() && rec->state == ImportState::UpToDate &&
                (rec->import_type == ImportResourceType::TextFile ||
                 rec->import_type == ImportResourceType::ScriptAsset ||
                 rec->import_type == ImportResourceType::ShaderSource) &&
                ResourceIO::fileExists(rec->artifact_path))
            {
                return ResourceIO::readFileTextDirect(rec->artifact_path, out);
            }

            std::string raw;
            if (!ResourceIO::readFileTextDirect(phys, raw)) return false;

            const ImportResourceType eff_type = rec ? rec->import_type : defaultImportTypeForPath(phys);
            if (eff_type == ImportResourceType::TextFile ||
                eff_type == ImportResourceType::ScriptAsset ||
                eff_type == ImportResourceType::ShaderSource)
            {
                const nlohmann::json eff_params = rec ? rec->params : getDefaultImportParams(eff_type);
                out = transformImportedText(raw, eff_params);
                return true;
            }

            out = std::move(raw);
            return true;
        }

        bool AssetPipeline::loadGtexContainer(const std::string &path, GtexContainer &out)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            AssetRecord *rec = ensureExternalRecordLocked(path);
            if (!rec || !isImageImportType(rec->import_type))
                return false;

            auto cit = gtex_cache_.find(rec->uid);
            if (cit != gtex_cache_.end() && cit->second && rec->state != ImportState::Dirty)
            {
                gtex_lru_[rec->uid] = ++cache_lru_clock_;
                out = *cit->second;
                return true;
            }

            if (!rec->artifact_path.empty() && rec->state == ImportState::UpToDate &&
                ResourceIO::fileExists(rec->artifact_path))
            {
                auto loaded = std::make_shared<GtexContainer>();
                if (readGtexFile(rec->artifact_path, *loaded))
                {
                    gtex_cache_[rec->uid] = loaded;
                    touchGtexCacheLocked(rec->uid);
                    autoTrimCpuCachesLocked();
                    out = *loaded;
                    return true;
                }
            }

            if (!runImportLocked(*rec)) return false;
            auto cit2 = gtex_cache_.find(rec->uid);
            if (cit2 != gtex_cache_.end() && cit2->second)
            {
                out = *cit2->second;
                return true;
            }
            return false;
        }

        bool AssetPipeline::loadBitMap(const std::string &path, BitMapData &out)
        {
            GtexContainer gtex;
            if (!loadGtexContainer(path, gtex)) return false;
            if (gtex.resource_type != ImportResourceType::BitMap || !gtex.bitmap.valid())
                return false;
            out = std::move(gtex.bitmap);
            return true;
        }

        std::shared_ptr<ImageData> AssetPipeline::loadImportedImage(const std::string &path, int slice_override)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            AssetRecord *rec = ensureExternalRecordLocked(path);
            if (!rec) return nullptr;
            if (rec->import_type == ImportResourceType::Ktx2)
                return ResourceIO::loadImageSource(rec->source_path, true);
            if (!isImageImportType(rec->import_type)) return nullptr;

            // Fast zero-overhead path when an untouched Texture2D uses built-in defaults
            const bool has_type_override = (type_defaults_.find((uint32_t)rec->import_type) != type_defaults_.end());
            if (rec->import_type == ImportResourceType::Texture2D &&
                !rec->has_custom_sidecar &&
                !has_type_override &&
                rec->state == ImportState::Unimported &&
                slice_override < 0)
            {
                auto img = ResourceIO::loadImageSource(rec->source_path, true);
                if (img)
                {
                    img->color_space_override = -1;
                    img->mipmap_override = 1;
                    img->filter_mode = 0;
                    img->wrap_mode = 0;
                    img->imported_kind = "Texture2D";
                }
                return img;
            }

            GtexContainer gtex;
            if (!loadGtexContainer(path, gtex)) return nullptr;
            const uint32_t slice = (slice_override >= 0) ? (uint32_t)slice_override : gtex.preview_layer;
            return extractSliceAsImage(gtex, slice, path);
        }

        RHI::RHITexture *AssetPipeline::createGpuTexture(RHI::RHIDevice *device,
                                                         const std::string &path,
                                                         const std::string &debug_name)
        {
            if (!device) return nullptr;
            const std::string label = debug_name.empty() ? toVirtualPath(path) : debug_name;
            if (ResourceIO::pathExtension(path) == "ktx2")
            {
                Ktx2::Bytes file;
                Ktx2::Texture tex;
                std::string error;
                if (!loadBytes(path, file) || !Ktx2::prepare(file, device->info(), -1, tex, error)) return nullptr;
                return Ktx2::upload(*device, tex, label);
            }
            GtexContainer gtex;
            if (!loadGtexContainer(path, gtex)) return nullptr;
            return createGpuTextureFromGtex(device, gtex, label);
        }

        std::shared_ptr<ModelData> AssetPipeline::loadImportedModel(const std::string &path)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            AssetRecord *rec = ensureExternalRecordLocked(path);
            if (!rec || !isModelImportType(rec->import_type))
                return nullptr;

            // Ensure external sub-files (like `.gltf` -> `.bin`) are tracked in reverse_deps_
            if (rec->dependencies.empty())
            {
                rec->dependencies = scanAssetDependencies(rec->source_path, asset_root_);
                rebuildReverseDependenciesLocked();
            }

            auto mit = model_cache_.find(rec->uid);
            if (mit != model_cache_.end() && mit->second && rec->state != ImportState::Dirty)
            {
                model_lru_[rec->uid] = ++cache_lru_clock_;
                return mit->second;
            }

            const bool has_type_override = (type_defaults_.find((uint32_t)rec->import_type) != type_defaults_.end());
            if (!rec->has_custom_sidecar && !has_type_override &&
                rec->import_type == ImportResourceType::Scene3D &&
                rec->state == ImportState::Unimported)
            {
                auto raw = ResourceIO::loadModelSource(rec->source_path);
                if (raw)
                {
                    model_cache_[rec->uid] = raw;
                    touchModelCacheLocked(rec->uid);
                    autoTrimCpuCachesLocked();
                }
                return raw;
            }

            std::shared_ptr<ModelData> built = buildImportedModel(rec->source_path, rec->import_type, rec->params);
            if (built)
            {
                model_cache_[rec->uid] = built;
                touchModelCacheLocked(rec->uid);
                autoTrimCpuCachesLocked();
                return built;
            }
            return nullptr;
        }

        Audio::AudioStreamPtr AssetPipeline::loadImportedAudioStream(const std::string &path, std::string *error)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            AssetRecord *rec = ensureExternalRecordLocked(path);
            if (!rec || rec->import_type != ImportResourceType::AudioStream)
                return nullptr;

            const bool has_type_override = (type_defaults_.find((uint32_t)ImportResourceType::AudioStream) != type_defaults_.end());
            const bool needs_dsp = rec->has_custom_sidecar || has_type_override || rec->state == ImportState::UpToDate;

            Audio::AudioStreamPtr stream;
            if (needs_dsp)
            {
                if (rec->artifact_path.empty() || rec->state != ImportState::UpToDate ||
                    !ResourceIO::fileExists(rec->artifact_path))
                {
                    if (!runImportLocked(*rec, error))
                        return nullptr;
                }
                stream = Audio::loadAudioStream(rec->artifact_path, error);
            }
            else
            {
                stream = Audio::loadAudioStream(rec->source_path, error);
            }

            if (stream)
            {
                stream->setSourcePath(rec->source_path);
                const int loop_mode = rec->params.value("loop_mode", 0);
                stream->setDefaultLoop(loop_mode != 0);
            }
            return stream;
        }

        //======================================================================
        // ResourceIO Hook Entrypoints
        //======================================================================
        std::shared_ptr<ImageData> AssetPipeline::onImageLoadHook(const std::string &path, bool /*force_rgba*/)
        {
            if (!initialized_ || path.empty()) return nullptr;
            // Generated `.gtex` artifacts are not indexed source records.
            // Decode them directly so sprites/materials can reference the
            // imported atlas path (`.genesis/imported/<uid>.gtex`).
            if (ResourceIO::pathExtension(path) == "gtex")
            {
                const std::string phys = resolvePhysicalPath(path);
                GtexContainer gtex;
                if (ResourceIO::fileExists(phys) && readGtexFile(phys, gtex))
                    return extractSliceAsImage(gtex, 0, path);
                return nullptr;
            }
            const std::string phys = resolvePhysicalPath(path);
            if (!ResourceIO::fileExists(phys)) return nullptr;
            if (belongsToRoot(phys) && isPathIgnored(phys)) return nullptr;

            const ImportResourceType t = getAssetImportType(path);
            if (!isImageImportType(t) && t != ImportResourceType::Ktx2) return nullptr;
            return loadImportedImage(path, -1);
        }

        std::shared_ptr<ModelData> AssetPipeline::onModelLoadHook(const std::string &path)
        {
            if (!initialized_ || path.empty()) return nullptr;
            const std::string phys = resolvePhysicalPath(path);
            if (!ResourceIO::fileExists(phys)) return nullptr;
            if (belongsToRoot(phys) && isPathIgnored(phys)) return nullptr;

            const ImportResourceType t = getAssetImportType(path);
            if (!isModelImportType(t)) return nullptr;
            return loadImportedModel(path);
        }

        bool AssetPipeline::onBytesLoadHook(const std::string &path, std::vector<uint8_t> &out)
        {
            if (!initialized_ || path.empty()) return false;
            const std::string phys = resolvePhysicalPath(path);
            if (!ResourceIO::fileExists(phys)) return false;
            if (belongsToRoot(phys) && isPathIgnored(phys)) return false;
            return loadBytes(path, out);
        }

        bool AssetPipeline::onTextLoadHook(const std::string &path, std::string &out)
        {
            if (!initialized_ || path.empty()) return false;
            const std::string phys = resolvePhysicalPath(path);
            if (!ResourceIO::fileExists(phys)) return false;
            if (belongsToRoot(phys) && isPathIgnored(phys)) return false;
            return loadText(path, out);
        }

        //======================================================================
        // Reimport Listeners
        //======================================================================
        uint32_t AssetPipeline::addReimportListener(ReimportCallback callback)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            const uint32_t id = next_listener_id_++;
            listeners_.push_back(ListenerEntry{id, std::move(callback)});
            return id;
        }

        void AssetPipeline::removeReimportListener(uint32_t listener_id)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            listeners_.erase(
                std::remove_if(listeners_.begin(), listeners_.end(),
                               [listener_id](const ListenerEntry &e) { return e.id == listener_id; }),
                listeners_.end());
        }

        void AssetPipeline::notifyListenersUnlocked(const std::vector<AssetRecord> &updated) const
        {
            if (updated.empty()) return;
            std::vector<ListenerEntry> snapshot;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                snapshot = listeners_;
            }
            for (const AssetRecord &rec : updated)
            {
                for (const auto &l : snapshot)
                {
                    if (l.cb) l.cb(rec);
                }
            }
        }

        //======================================================================
        // Per-Scene Asset Coverage & Verification (All 22 Engine Scenes)
        //======================================================================
        namespace
        {
            struct SceneAssetManifestSpec
            {
                const char *id;
                const char *label;
                std::vector<const char *> asset_paths;
            };

            const std::vector<SceneAssetManifestSpec> &sceneManifestTable()
            {
                static const std::vector<SceneAssetManifestSpec> table = {
                    {"showcase", "Showcase (C++ Multi-Model & Material Library)", {
                        "textures/sky_equirect.hdr", "textures/checker_albedo.png",
                        "textures/checker_metallic_roughness.png", "textures/panel_normal.png",
                        "textures/tile_ao.png", "models/DamagedHelmet.glb",
                        "models/genesis_torus.gltf", "models/genesis_cube_textured.gltf",
                        "models/genesis_test_cube.fbx", "models/genesis_test_sphere.fbx",
                        "fonts/DejaVuSans.ttf"
                    }},
                    {"lua", "Built by Lua Script (RTTI)", {
                        "scripts/scene_builder.lua", "textures/sky_equirect.hdr",
                        "textures/checker_albedo.png", "fonts/DejaVuSans.ttf"
                    }},
                    {"commandbuffer", "CommandBuffer Demo (Lua)", {
                        "scripts/commandbuffer_demo.lua", "textures/sky_equirect.hdr",
                        "models/DamagedHelmet.glb", "fonts/DejaVuSans.ttf"
                    }},
                    {"physics", "Rigid Body Physics Playground", {
                        "textures/checker_albedo.png", "textures/panel_normal.png",
                        "textures/sky_equirect.hdr", "fonts/DejaVuSans.ttf"
                    }},
                    {"game", "Cascade Mini-Game (.gpkg)", {
                        "packages/cascade.gpkg", "fonts/DejaVuSans.ttf"
                    }},
                    {"gaussian", "3D Gaussian Splat Viewer", {
                        "splats/genesis_gaussians.ply", "fonts/DejaVuSans.ttf"
                    }},
                    {"package", "Runtime Asset Package Scene (.gpkg)", {
                        "packages/fx_showcase.gpkg", "packages/cascade.gpkg", "fonts/DejaVuSans.ttf"
                    }},
                    {"animation", "Animation Lab (2D Sprite + 3D Compute)", {
                        "textures/sprite_sheet.png", "models/genesis_sphere.glb",
                        "textures/uv_gradient.png", "fonts/DejaVuSans.ttf"
                    }},
                    {"raytracing", "GPU Compute Ray Tracing", {
                        "textures/sky_equirect.hdr", "textures/checker_albedo.png", "fonts/DejaVuSans.ttf"
                    }},
                    {"hybrid_rt", "Hybrid RHI (Shared GBuffer + BVH + Denoise)", {
                        "models/DamagedHelmet.glb", "textures/sky_equirect.hdr",
                        "textures/checker_albedo.png", "fonts/DejaVuSans.ttf"
                    }},
                    {"media", "Media Player (libavcodec Video + Audio)", {
                        "media/sample.mp4", "fonts/DejaVuSans.ttf"
                    }},
                    {"result", "GLB PBR Showroom Viewer", {
                        "scenes/result_pbr.scene.json", "models/gtr.glb",
                        "textures/sky_equirect.hdr", "fonts/DejaVuSans.ttf"
                    }},
                    {"framegraph", "FrameGraph + Filament PBR Models", {
                        "models/DamagedHelmet.glb", "textures/sky_equirect.hdr",
                        "textures/checker_albedo.png", "fonts/DejaVuSans.ttf"
                    }},
                    {"webgpu", "WebGPU Backend-Parity Validation Scene", {
                        "scenes/webgpu_showcase.scene.json", "models/webgpu_validation.glb",
                        "textures/sky_equirect.hdr", "fonts/DejaVuSans.ttf"
                    }},
                    {"empty", "Empty Sky & IBL Rig", {
                        "textures/sky_equirect.hdr", "fonts/DejaVuSans.ttf"
                    }},
                    {"animation3d", "Skeletal Animation3D + Ragdoll", {
                        "models/genesis_humanoid.glb", "textures/checker_albedo.png",
                        "textures/sky_equirect.hdr", "fonts/DejaVuSans.ttf"
                    }},
                    {"particles", "Deterministic 3D Particle Emitters", {
                        "textures/particle_soft.png", "textures/sky_equirect.hdr", "fonts/DejaVuSans.ttf"
                    }},
                    {"flappy_bird", "Flappy Bird Multi-Backend Mini-Game", {
                        "packages/flappy_bird.gpkg", "fonts/DejaVuSans.ttf"
                    }},
                    {"gomoku", "Gomoku 15x15 (Human vs AI)", {
                        "packages/gomoku.gpkg", "fonts/DejaVuSans.ttf"
                    }},
                    {"vision", "Vision FX Studio (Camera + MediaPipe 7-Model)", {
                        "vision/hand_detector.tflite", "vision/hand_landmarks_detector.tflite",
                        "vision/gesture_embedder.tflite", "vision/canned_gesture_classifier.tflite",
                        "vision/face_detector.tflite", "vision/face_landmarks_detector.tflite",
                        "vision/face_blendshapes.tflite", "vision/testdata/fist.jpg",
                        "vision/testdata/victory.jpg", "vision/testdata/portrait.jpg",
                        "vision/testdata/lenna.png"
                    }},
                    {"audio", "Audio Reactive Studio (AudioServer + MP3/DSP)", {
                        "audio/default_bus_layout.json", "audio/neon_pulse.mp3",
                        "audio/crystal_drift.mp3", "audio/deep_bass.mp3",
                        "audio/spatial_chime.mp3", "audio/ui_blip.wav"
                    }},
                    {"asset_pipeline", "Asset Pipeline & Import Studio", {
                        "textures/import_slices.png", "textures/import_atlas.png",
                        "textures/checker_albedo.png", "models/DamagedHelmet.glb",
                        "models/genesis_humanoid.glb", "audio/neon_pulse.mp3",
                        "audio/ui_blip.wav", "media/sample.mp4",
                        "fonts/DejaVuSans.ttf", "scripts/demo_anim.lua",
                        "vision/hand_detector.tflite"
                    }},
                    {"ai_studio", "AI Native Scene Studio (LLM + .scene.json)", {
                        "scenes/ai_generated/neon_bugatti_showroom.scene.json",
                        "scenes/ai_generated/emerald_bonfire_sanctuary.scene.json",
                        "models/bugadi.glb", "textures/sky_equirect.hdr"
                    }},
                    {"graph_studio", "Visual Pipeline Graph Studio (Drag & Drop)", {
                        "models/bugadi.glb", "textures/checker_albedo.png",
                        "textures/sky_equirect.hdr"
                    }},
                };
                return table;
            }
        } // namespace

        std::vector<std::string> AssetPipeline::builtInSceneIds()
        {
            std::vector<std::string> ids;
            for (const auto &s : sceneManifestTable())
                ids.push_back(s.id);
            return ids;
        }

        SceneCoverageReport AssetPipeline::auditSceneCoverage(const std::string &scene_id,
                                                              bool verify_imports,
                                                              Engine *live_engine)
        {
            SceneCoverageReport report;
            std::string lower_id = scene_id;
            for (char &c : lower_id) c = (char)std::tolower((unsigned char)c);

            const SceneAssetManifestSpec *matched = nullptr;
            for (const auto &spec : sceneManifestTable())
            {
                if (lower_id == spec.id)
                {
                    matched = &spec;
                    break;
                }
            }

            report.scene_id = matched ? matched->id : scene_id;
            report.scene_label = matched ? matched->label : scene_id;

            std::vector<std::string> raw_refs;
            std::unordered_set<std::string> dedup;
            auto pushRef = [&](const std::string &r) {
                if (r.empty() || r.rfind("rt:", 0) == 0 || r.rfind("embedded:", 0) == 0 ||
                    r.rfind("__default", 0) == 0)
                    return;
                const std::string v = toVirtualPath(r);
                if (dedup.insert(v).second) raw_refs.push_back(r);
            };

            if (matched)
            {
                for (const char *rel : matched->asset_paths)
                    pushRef(rel);
            }

            // Also harvest live ECS / RenderScene / Audio references when auditing an active Engine!
            if (live_engine && live_engine->isInitialized())
            {
                Render::RenderScene &rscene = live_engine->render().scene();
                for (size_t mi = 0; mi < rscene.materialCount(); ++mi)
                {
                    if (const Render::Material *mat = rscene.material((int32_t)mi))
                    {
                        for (uint32_t si = 0; si < (uint32_t)Render::TextureSlot::Count; ++si)
                        {
                            const std::string &src = mat->slots[si].source;
                            if (!src.empty()) pushRef(src);
                        }
                    }
                }
                if (!live_engine->render().environmentSource().empty())
                    pushRef(live_engine->render().environmentSource());
                if (live_engine->render().font() && !live_engine->render().font()->path().empty())
                    pushRef(live_engine->render().font()->path());

                live_engine->world().each<ECS::MeshComponent>([&](ECS::Entity, ECS::MeshComponent &mc) {
                    if (mc.model && !mc.model->source_path.empty())
                        pushRef(mc.model->source_path);
                });
                live_engine->world().each<ECS::ScriptComponent>([&](ECS::Entity, ECS::ScriptComponent &sc) {
                    if (!sc.script_path.empty())
                        pushRef(sc.script_path);
                });
            }

            for (const std::string &ref_str : raw_refs)
            {
                SceneAssetRef entry;
                entry.raw_reference = ref_str;
                entry.resolved_path = resolvePhysicalPath(ref_str);
                entry.virtual_path = toVirtualPath(ref_str);
                entry.exists = ResourceIO::fileExists(entry.resolved_path);

                {
                    std::lock_guard<std::recursive_mutex> lock(mutex_);
                    const AssetRecord *rec = findRecordLocked(ref_str);
                    entry.tracked_in_pipeline = (rec != nullptr);
                    entry.import_type = rec ? rec->import_type : defaultImportTypeForPath(entry.resolved_path);
                    entry.major_class = majorClassForType(entry.import_type);
                    entry.role = roleForImportType(entry.import_type);
                }

                if (entry.major_class == AssetMajorClass::EngineImportable)
                    ++report.engine_importable_count;
                else
                    ++report.any_file_count;

                if (entry.exists)
                {
                    ++report.existing_assets;
                    if (verify_imports)
                    {
                        std::string err;
                        entry.import_verified = reimport(ref_str, &err);
                        if (!entry.import_verified)
                            report.issues.push_back(entry.virtual_path + ": " + err);
                    }
                    else
                    {
                        entry.import_verified = entry.tracked_in_pipeline;
                    }
                    if (entry.import_verified) ++report.imported_ok;
                }
                else
                {
                    report.issues.push_back("Missing file: " + entry.virtual_path);
                }

                report.assets.push_back(std::move(entry));
            }

            report.total_assets = report.assets.size();
            report.all_passed = (report.total_assets > 0 &&
                                 report.existing_assets == report.total_assets &&
                                 report.imported_ok == report.total_assets &&
                                 report.issues.empty());
            return report;
        }

        std::vector<SceneCoverageReport> AssetPipeline::auditAllScenes(bool verify_imports)
        {
            std::vector<SceneCoverageReport> out;
            for (const auto &id : builtInSceneIds())
                out.push_back(auditSceneCoverage(id, verify_imports, nullptr));
            return out;
        }

        namespace
        {
            uint64_t gtexMemoryBytes(const GtexContainer &g)
            {
                uint64_t b = sizeof(GtexContainer);
                b += (uint64_t)g.rgba8_slices.size();
                b += (uint64_t)g.hdr_slices.size() * sizeof(float);
                b += (uint64_t)g.bitmap.bits.size();
                return b;
            }

            uint64_t modelMemoryBytes(const ModelData &m)
            {
                uint64_t b = sizeof(ModelData);
                for (const auto &mesh : m.meshes)
                {
                    b += (uint64_t)mesh.vertices.size() * sizeof(Vertex);
                    b += (uint64_t)mesh.indices.size() * sizeof(uint32_t);
                    for (const auto &t : mesh.morph_targets)
                        b += sizeof(t) + (t.positions.size() + t.normals.size() + t.tangents.size()) * sizeof(Math::Vec3);
                }
                for (const auto &img : m.images)
                {
                    if (!img) continue;
                    b += (uint64_t)img->pixels.size();
                    b += (uint64_t)img->hdr.size() * sizeof(float);
                }
                // One buffer view may supply multiple materials and both color spaces.
                std::unordered_set<const Ktx2::Bytes *> compressed;
                for (const auto &mat : m.materials)
                    for (auto *slot : {&mat.base_color, &mat.metallic_roughness, &mat.normal, &mat.occlusion,
                                       &mat.emissive, &mat.surface_map, &mat.sheen_map, &mat.coat_normal, &mat.anisotropy_map})
                        if (slot->ktx2 && compressed.insert(slot->ktx2.get()).second)
                            b += slot->ktx2->size();
                b += (uint64_t)m.nodes.size() * sizeof(decltype(m.nodes)::value_type);
                for (const auto &sk : m.skins)
                    b += (uint64_t)sk.joints.size() * (sizeof(int32_t) + sizeof(Math::Mat4));
                return b;
            }
        } // namespace

        DependencyClosureReport AssetPipeline::computeDependencyClosure(const std::vector<std::string> &root_paths) const
        {
            return Assets::computeDependencyClosure(this, root_paths, asset_root_);
        }

        std::vector<std::string> AssetPipeline::computeReverseDependents(const std::string &target_path) const
        {
            return Assets::computeReverseDependents(*this, target_path);
        }

        UnusedAssetReport AssetPipeline::findUnusedAssets(const std::vector<std::string> &root_scenes) const
        {
            return Assets::findUnusedAssets(*this, root_scenes);
        }

        void AssetPipeline::setMemoryBudget(const MemoryBudgetConfig &cfg)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            memory_budget_ = cfg;
            if (memory_budget_.auto_evict) autoTrimCpuCachesLocked();
        }

        void AssetPipeline::touchGtexCacheLocked(const std::string &uid)
        {
            gtex_lru_[uid] = ++cache_lru_clock_;
            uint64_t total = 0;
            for (const auto &kv : gtex_cache_)
                if (kv.second) total += gtexMemoryBytes(*kv.second);
            if (total > cpu_tex_peak_bytes_) cpu_tex_peak_bytes_ = total;
        }

        void AssetPipeline::touchModelCacheLocked(const std::string &uid)
        {
            model_lru_[uid] = ++cache_lru_clock_;
            uint64_t total = 0;
            for (const auto &kv : model_cache_)
                if (kv.second) total += modelMemoryBytes(*kv.second);
            if (total > cpu_model_peak_bytes_) cpu_model_peak_bytes_ = total;
        }

        uint64_t AssetPipeline::cpuTextureCacheBytes() const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            uint64_t total = 0;
            for (const auto &kv : gtex_cache_)
                if (kv.second) total += gtexMemoryBytes(*kv.second);
            return total;
        }

        uint64_t AssetPipeline::cpuModelCacheBytes() const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            uint64_t total = 0;
            for (const auto &kv : model_cache_)
                if (kv.second) total += modelMemoryBytes(*kv.second);
            return total;
        }

        void AssetPipeline::collectCpuCacheStats(MemoryCategoryStats &out_textures,
                                                 MemoryCategoryStats &out_models,
                                                 std::vector<ResidentResourceInfo> *out_items) const
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            out_textures.name = "CPU Decoded Textures";
            out_textures.used_bytes = 0;
            out_textures.item_count = 0;
            out_textures.peak_bytes = cpu_tex_peak_bytes_;
            out_textures.evicted_items = cpu_tex_evicted_items_;
            out_textures.evicted_bytes = cpu_tex_evicted_bytes_;

            for (const auto &kv : gtex_cache_)
            {
                if (!kv.second) continue;
                const uint64_t bytes = gtexMemoryBytes(*kv.second);
                out_textures.used_bytes += bytes;
                out_textures.item_count += 1;
                if (out_items)
                {
                    auto rit = records_.find(kv.first);
                    auto lit = gtex_lru_.find(kv.first);
                    ResidentResourceInfo info;
                    info.key = (rit != records_.end()) ? rit->second.virtual_path : kv.first;
                    info.category = "CPU Texture";
                    info.bytes = bytes;
                    info.last_used = (lit != gtex_lru_.end()) ? lit->second : 0;
                    info.pinned = (kv.second.use_count() > 1);
                    out_items->push_back(std::move(info));
                }
            }
            if (out_textures.used_bytes > out_textures.peak_bytes) out_textures.peak_bytes = out_textures.used_bytes;

            out_models.name = "CPU Decoded Models";
            out_models.used_bytes = 0;
            out_models.item_count = 0;
            out_models.peak_bytes = cpu_model_peak_bytes_;
            out_models.evicted_items = cpu_model_evicted_items_;
            out_models.evicted_bytes = cpu_model_evicted_bytes_;

            for (const auto &kv : model_cache_)
            {
                if (!kv.second) continue;
                const uint64_t bytes = modelMemoryBytes(*kv.second);
                out_models.used_bytes += bytes;
                out_models.item_count += 1;
                if (out_items)
                {
                    auto rit = records_.find(kv.first);
                    auto lit = model_lru_.find(kv.first);
                    ResidentResourceInfo info;
                    info.key = (rit != records_.end()) ? rit->second.virtual_path : kv.first;
                    info.category = "CPU Model";
                    info.bytes = bytes;
                    info.last_used = (lit != model_lru_.end()) ? lit->second : 0;
                    info.pinned = (kv.second.use_count() > 1);
                    out_items->push_back(std::move(info));
                }
            }
            if (out_models.used_bytes > out_models.peak_bytes) out_models.peak_bytes = out_models.used_bytes;
        }

        EvictionResult AssetPipeline::trimCpuCaches(uint64_t max_total_bytes)
        {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            EvictionResult res;
            struct Entry
            {
                bool is_model = false;
                std::string uid;
                uint64_t bytes = 0;
                uint64_t lru = 0;
                bool external_ref = false;
            };
            std::vector<Entry> entries;
            uint64_t total = 0;
            for (const auto &kv : gtex_cache_)
            {
                if (!kv.second) continue;
                const uint64_t b = gtexMemoryBytes(*kv.second);
                total += b;
                auto lit = gtex_lru_.find(kv.first);
                entries.push_back({false, kv.first, b, lit != gtex_lru_.end() ? lit->second : 0, kv.second.use_count() > 1});
            }
            for (const auto &kv : model_cache_)
            {
                if (!kv.second) continue;
                const uint64_t b = modelMemoryBytes(*kv.second);
                total += b;
                auto lit = model_lru_.find(kv.first);
                entries.push_back({true, kv.first, b, lit != model_lru_.end() ? lit->second : 0, kv.second.use_count() > 1});
            }
            if (total <= max_total_bytes) return res;

            std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
                if (a.external_ref != b.external_ref) return !a.external_ref;
                return a.lru < b.lru;
            });
            for (const auto &e : entries)
            {
                if (total <= max_total_bytes) break;
                if (e.is_model && e.external_ref) continue;
                if (e.is_model)
                {
                    model_cache_.erase(e.uid);
                    model_lru_.erase(e.uid);
                    cpu_model_evicted_items_ += 1;
                    cpu_model_evicted_bytes_ += e.bytes;
                }
                else
                {
                    gtex_cache_.erase(e.uid);
                    gtex_lru_.erase(e.uid);
                    cpu_tex_evicted_items_ += 1;
                    cpu_tex_evicted_bytes_ += e.bytes;
                }
                total = (total > e.bytes) ? (total - e.bytes) : 0;
                res.evicted_items += 1;
                res.evicted_bytes += e.bytes;
            }
            return res;
        }

        void AssetPipeline::autoTrimCpuCachesLocked()
        {
            if (!memory_budget_.auto_evict || memory_budget_.cpu_asset_cache_bytes == 0) return;
            uint64_t total = 0;
            for (const auto &kv : gtex_cache_)
                if (kv.second) total += gtexMemoryBytes(*kv.second);
            for (const auto &kv : model_cache_)
                if (kv.second) total += modelMemoryBytes(*kv.second);
            if (total > memory_budget_.cpu_asset_cache_bytes)
                trimCpuCaches(memory_budget_.cpu_asset_cache_bytes);
        }

    } // namespace Assets
} // namespace Genesis
