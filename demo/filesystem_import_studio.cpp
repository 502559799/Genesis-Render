/*
 * Genesis Render - Interactive FileSystem & Import Dock Studio implementation
 */
#include "filesystem_import_studio.hpp"

#include "animation/animation_system.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/render_system.hpp"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace Demo
{
    using namespace Genesis;
    using namespace Genesis::Assets;

    namespace
    {
        std::string lowerStr(std::string s)
        {
            for (char &c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }

        const char *shortBadgeForType(ImportResourceType t)
        {
            switch (t)
            {
            case ImportResourceType::Keep: return "KEEP";
            case ImportResourceType::RawBytes: return "RAW";
            case ImportResourceType::TextFile: return "TXT";
            case ImportResourceType::Texture2D: return "TEX2D";
            case ImportResourceType::Texture2DArray: return "2DARR";
            case ImportResourceType::Texture3D: return "TEX3D";
            case ImportResourceType::Cubemap: return "CUBE";
            case ImportResourceType::AtlasTexture: return "ATLAS";
            case ImportResourceType::Image: return "IMG";
            case ImportResourceType::BitMap: return "BMAP";
            case ImportResourceType::Scene3D: return "3D";
            case ImportResourceType::MeshLibrary: return "MESH";
            case ImportResourceType::AudioStream: return "AUDIO";
            case ImportResourceType::VideoStream: return "VIDEO";
            case ImportResourceType::FontSDF: return "FONT";
            case ImportResourceType::JsonScene: return "SCENE";
            case ImportResourceType::MaterialAsset: return "MAT";
            case ImportResourceType::AudioBusLayout: return "BUS";
            case ImportResourceType::ScriptAsset: return "CODE";
            case ImportResourceType::ShaderSource: return "SHDR";
            case ImportResourceType::GaussianSplat: return "SPLAT";
            case ImportResourceType::AssetPackage: return "GPKG";
            case ImportResourceType::Count: break;
            }
            return "FILE";
        }

        ImVec4 colorForType(ImportResourceType t)
        {
            if (isImageImportType(t)) return ImVec4(0.32f, 0.78f, 0.96f, 1.0f);
            if (isModelImportType(t)) return ImVec4(0.98f, 0.62f, 0.28f, 1.0f);
            if (t == ImportResourceType::AudioStream) return ImVec4(0.42f, 0.92f, 0.58f, 1.0f);
            if (t == ImportResourceType::VideoStream) return ImVec4(0.92f, 0.45f, 0.78f, 1.0f);
            if (t == ImportResourceType::FontSDF) return ImVec4(0.95f, 0.85f, 0.35f, 1.0f);
            if (t == ImportResourceType::ScriptAsset || t == ImportResourceType::ShaderSource)
                return ImVec4(0.68f, 0.56f, 0.98f, 1.0f);
            if (majorClassForType(t) == AssetMajorClass::AnyFile)
                return ImVec4(0.72f, 0.76f, 0.82f, 1.0f);
            return ImVec4(0.55f, 0.82f, 0.78f, 1.0f);
        }

        ImVec4 colorForState(ImportState st)
        {
            switch (st)
            {
            case ImportState::UpToDate: return ImVec4(0.35f, 0.92f, 0.52f, 1.0f);
            case ImportState::Dirty: return ImVec4(0.98f, 0.75f, 0.25f, 1.0f);
            case ImportState::Failed: return ImVec4(0.98f, 0.35f, 0.35f, 1.0f);
            case ImportState::Passthrough: return ImVec4(0.70f, 0.76f, 0.84f, 1.0f);
            case ImportState::Unimported:
            default: return ImVec4(0.52f, 0.78f, 0.98f, 1.0f);
            }
        }

        std::string formatBytes(uint64_t b)
        {
            char buf[64];
            if (b < 1024ull)
                std::snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)b);
            else if (b < 1024ull * 1024ull)
                std::snprintf(buf, sizeof(buf), "%.1f KB", (double)b / 1024.0);
            else
                std::snprintf(buf, sizeof(buf), "%.2f MB", (double)b / (1024.0 * 1024.0));
            return buf;
        }

        bool matchesCategoryFilter(const AssetRecord &rec, int cat)
        {
            switch (cat)
            {
            case 0: return true;
            case 1: return isImageImportType(rec.import_type);
            case 2: return isModelImportType(rec.import_type) || rec.import_type == ImportResourceType::GaussianSplat;
            case 3: return rec.import_type == ImportResourceType::AudioStream ||
                           rec.import_type == ImportResourceType::VideoStream;
            case 4: return rec.import_type == ImportResourceType::FontSDF;
            case 5: return rec.import_type == ImportResourceType::ScriptAsset ||
                           rec.import_type == ImportResourceType::ShaderSource ||
                           rec.import_type == ImportResourceType::JsonScene ||
                           rec.import_type == ImportResourceType::MaterialAsset ||
                           rec.import_type == ImportResourceType::AudioBusLayout;
            case 6: return rec.major_class == AssetMajorClass::AnyFile;
            default: return true;
            }
        }

        std::string expandUserPath(std::string p)
        {
            while (!p.empty() && std::isspace((unsigned char)p.front())) p.erase(p.begin());
            while (!p.empty() && std::isspace((unsigned char)p.back())) p.pop_back();
            if (p.size() >= 2 && ((p.front() == '"' && p.back() == '"') ||
                                  (p.front() == '\'' && p.back() == '\'')))
            {
                p = p.substr(1, p.size() - 2);
            }
            if (!p.empty() && p[0] == '~')
            {
                const char *home = std::getenv("HOME");
                if (!home) home = std::getenv("USERPROFILE");
                if (home && (p.size() == 1 || p[1] == '/' || p[1] == '\\'))
                {
                    p = std::string(home) + p.substr(1);
                }
            }
            for (char &c : p)
                if (c == '\\') c = '/';
            return p;
        }

        bool isExtVirtualPath(const std::string &vp)
        {
            return vp.rfind("ext://", 0) == 0;
        }
    } // namespace

    FileSystemImportStudio::~FileSystemImportStudio() = default;

    void FileSystemImportStudio::shutdown(Engine &engine)
    {
        stopAudioPreview(engine);
        releasePreviewTexture(engine);
    }

    void FileSystemImportStudio::releasePreviewTexture(Engine &engine)
    {
        if (preview_gpu_tex_)
        {
            if (engine.isInitialized())
            {
                engine.render().forgetTexture(preview_gpu_tex_);
                engine.render().frames().release(preview_gpu_tex_);
            }
            preview_gpu_tex_ = nullptr;
        }
        preview_loaded_vpath_.clear();
        preview_loaded_slice_ = -1;
    }

    void FileSystemImportStudio::stopAudioPreview(Engine &engine)
    {
        if (preview_voice_ != Audio::kInvalidVoiceId && engine.hasAudio())
        {
            engine.audio().stop(preview_voice_);
        }
        preview_voice_ = Audio::kInvalidVoiceId;
        preview_audio_vpath_.clear();
    }

    void FileSystemImportStudio::selectAsset(Engine &engine, const std::string &virtual_or_rel_path)
    {
        if (!engine.hasAssets()) return;
        const std::string vp = engine.assets().toVirtualPath(virtual_or_rel_path);
        if (engine.assets().findAsset(vp))
        {
            primary_vpath_ = vp;
            selected_vpaths_.clear();
            selected_vpaths_.insert(vp);
            preview_slice_ = 0;
            gpu_verify_report_.clear();
            syncSelectionToInspector(engine);
        }
    }

    bool FileSystemImportStudio::switchRootFolder(Engine &engine, const std::string &new_root)
    {
        if (!engine.hasAssets()) return false;
        const std::string expanded = expandUserPath(new_root);
        if (expanded.empty())
        {
            status_is_error_ = true;
            status_message_ = "Please provide a valid directory path.";
            return false;
        }

        stopAudioPreview(engine);
        releasePreviewTexture(engine);

        if (!engine.assets().mountRoot(expanded))
        {
            status_is_error_ = true;
            status_message_ = "Directory not found or invalid: " + expanded;
            return false;
        }

        selected_folder_.clear();
        selected_vpaths_.clear();
        primary_vpath_.clear();
        editing_vpath_.clear();
        last_clicked_row_ = -1;
        has_active_scene_report_ = false;
        all_scenes_reports_.clear();
        synced_root_path_.clear(); // triggers root_path_input_ refresh

        const auto all = engine.assets().listAssets();
        if (!all.empty())
        {
            selectAsset(engine, all.front().virtual_path);
        }

        status_is_error_ = false;
        status_message_ = "Mounted new res:// root: '" + engine.assets().assetRoot() + "' (" +
                          std::to_string(all.size()) + " assets indexed).";
        return true;
    }

    bool FileSystemImportStudio::openExternalResourceFile(Engine &engine, const std::string &file_path, bool copy_into_root)
    {
        if (!engine.hasAssets()) return false;
        const std::string expanded = expandUserPath(file_path);
        const std::string dst_sub = (selected_folder_.empty() || selected_folder_ == "__ext__")
                                        ? std::string()
                                        : selected_folder_;

        std::string err;
        const std::string vpath = engine.assets().registerExternalFile(expanded, copy_into_root, dst_sub, &err);
        if (vpath.empty())
        {
            status_is_error_ = true;
            status_message_ = err.empty() ? ("Failed to open resource: " + expanded) : err;
            return false;
        }

        // Ensure current filters do not hide the newly selected asset
        category_filter_ = 0;
        search_filter_[0] = '\0';
        if (isExtVirtualPath(vpath))
        {
            if (!selected_folder_.empty() && selected_folder_ != "__ext__")
                selected_folder_ = "__ext__";
        }
        else if (!selected_folder_.empty())
        {
            if (const AssetRecord *r = engine.assets().findAsset(vpath))
            {
                if (r->relative_path != selected_folder_ &&
                    r->relative_path.rfind(selected_folder_ + "/", 0) != 0)
                {
                    selected_folder_.clear();
                }
            }
        }

        selectAsset(engine, vpath);
        status_is_error_ = false;
        status_message_ = (copy_into_root ? "Copied into res:// & selected: " : "Selected resource: ") + vpath;
        return true;
    }

    void FileSystemImportStudio::openDiskBrowser(Engine &engine, bool pick_folder_mode)
    {
        browser_pick_folder_mode_ = pick_folder_mode;
        browser_selected_file_.clear();
        browser_error_.clear();

        if (browser_current_dir_.empty())
        {
            std::error_code ec;
            std::filesystem::path start = std::filesystem::u8path(engine.assets().assetRoot());
            if (!std::filesystem::exists(start, ec)) start = std::filesystem::current_path(ec);
            start = std::filesystem::weakly_canonical(start, ec);
            navigateDiskBrowserTo(start.u8string());
        }
        else
        {
            refreshDiskBrowserEntries();
        }
        open_disk_browser_popup_ = true;
    }

    void FileSystemImportStudio::navigateDiskBrowserTo(const std::string &dir_path)
    {
        namespace fs = std::filesystem;
        const std::string expanded = expandUserPath(dir_path);
        std::error_code ec;
        fs::path p = fs::u8path(expanded.empty() ? "." : expanded);
        if (fs::exists(p, ec) && fs::is_regular_file(p, ec))
        {
            browser_selected_file_ = fs::weakly_canonical(p, ec).u8string();
            for (char &c : browser_selected_file_)
                if (c == '\\') c = '/';
            p = p.parent_path();
        }
        if (!fs::exists(p, ec) || !fs::is_directory(p, ec))
        {
            browser_error_ = "Directory does not exist: " + expanded;
            return;
        }
        browser_error_.clear();
        fs::path canon = fs::weakly_canonical(p, ec);
        browser_current_dir_ = (ec ? p : canon).u8string();
        for (char &c : browser_current_dir_)
            if (c == '\\') c = '/';
        std::snprintf(browser_dir_input_, sizeof(browser_dir_input_), "%s", browser_current_dir_.c_str());
        refreshDiskBrowserEntries();
    }

    void FileSystemImportStudio::refreshDiskBrowserEntries()
    {
        namespace fs = std::filesystem;
        browser_entries_.clear();
        if (browser_current_dir_.empty()) return;

        std::error_code ec;
        fs::directory_iterator it(fs::u8path(browser_current_dir_),
                                  fs::directory_options::skip_permission_denied, ec);
        if (ec)
        {
            browser_error_ = "Cannot list directory: " + ec.message();
            return;
        }

        const std::string filter = lowerStr(browser_name_filter_);
        for (const fs::directory_entry &de : it)
        {
            const std::string name = de.path().filename().u8string();
            if (name.empty()) continue;
            if (!browser_show_hidden_ && name[0] == '.') continue;

            std::error_code sec;
            const bool is_dir = de.is_directory(sec);
            const bool is_file = !is_dir && de.is_regular_file(sec);
            if (!is_dir && !is_file) continue;

            if (!filter.empty() && !is_dir && lowerStr(name).find(filter) == std::string::npos)
                continue;

            DiskEntry item;
            item.name = name;
            item.full_path = de.path().u8string();
            for (char &c : item.full_path)
                if (c == '\\') c = '/';
            item.is_dir = is_dir;
            if (is_file)
            {
                item.size_bytes = (uint64_t)de.file_size(sec);
                item.guessed_type = defaultImportTypeForPath(name);
            }
            browser_entries_.push_back(std::move(item));
        }

        std::sort(browser_entries_.begin(), browser_entries_.end(),
                  [](const DiskEntry &a, const DiskEntry &b) {
                      if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
                      return lowerStr(a.name) < lowerStr(b.name);
                  });
    }

    void FileSystemImportStudio::drawDiskBrowserModal(Engine &engine)
    {
        if (open_disk_browser_popup_)
        {
            ImGui::OpenPopup("Select Path or External Resource##fs_disk_modal");
            open_disk_browser_popup_ = false;
        }

        ImGuiIO &io = ImGui::GetIO();
        ImGui::SetNextWindowSize(ImVec2(std::min(720.0f, io.DisplaySize.x - 40.0f),
                                        std::min(510.0f, io.DisplaySize.y - 40.0f)),
                                 ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal("Select Path or External Resource##fs_disk_modal", nullptr))
            return;

        // Mode switcher at top
        if (ImGui::RadioButton("Mount Folder as New res:// Root", browser_pick_folder_mode_))
            browser_pick_folder_mode_ = true;
        ImGui::SameLine();
        if (ImGui::RadioButton("Select Single Resource File (ext:// or Copy)", !browser_pick_folder_mode_))
            browser_pick_folder_mode_ = false;

        // Quick bookmark bar
        ImGui::TextDisabled("Quick Jump:");
        ImGui::SameLine();
        if (ImGui::SmallButton("Default assets/"))
            navigateDiskBrowserTo(engine.assets().initialAssetRoot());
        ImGui::SameLine();
        if (ImGui::SmallButton("Workspace"))
            navigateDiskBrowserTo(".");
        if (const char *home = std::getenv("HOME"))
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Home (~)"))
                navigateDiskBrowserTo(home);
            const std::string desktop = std::string(home) + "/Desktop";
            const std::string downloads = std::string(home) + "/Downloads";
            std::error_code ec;
            if (std::filesystem::is_directory(desktop, ec))
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Desktop")) navigateDiskBrowserTo(desktop);
            }
            if (std::filesystem::is_directory(downloads, ec))
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Downloads")) navigateDiskBrowserTo(downloads);
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("/tmp"))
            navigateDiskBrowserTo("/tmp");
        ImGui::SameLine();
        if (ImGui::SmallButton(".. Up"))
        {
            std::filesystem::path cur = std::filesystem::u8path(browser_current_dir_);
            if (cur.has_parent_path() && cur.parent_path() != cur)
                navigateDiskBrowserTo(cur.parent_path().u8string());
        }

        // Editable directory bar
        ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 56.0f));
        if (ImGui::InputTextWithHint("##disk_dir_bar", "Enter directory or file path...",
                                     browser_dir_input_, sizeof(browser_dir_input_),
                                     ImGuiInputTextFlags_EnterReturnsTrue))
        {
            navigateDiskBrowserTo(browser_dir_input_);
        }
        ImGui::SameLine();
        if (ImGui::Button("Go##disk_go", ImVec2(48.0f, 0.0f)))
        {
            navigateDiskBrowserTo(browser_dir_input_);
        }

        // Filter + hidden files toggle
        ImGui::SetNextItemWidth(std::max(150.0f, ImGui::GetContentRegionAvail().x - 150.0f));
        if (ImGui::InputTextWithHint("##disk_filter", "Filter files in current folder (e.g. .png, .glb, .wav)...",
                                     browser_name_filter_, sizeof(browser_name_filter_)))
        {
            refreshDiskBrowserEntries();
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Hidden (.*)", &browser_show_hidden_))
        {
            refreshDiskBrowserEntries();
        }

        if (!browser_error_.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f), "%s", browser_error_.c_str());
        }

        // Directory & File Table
        const float footer_reserve = browser_pick_folder_mode_ ? 64.0f : 86.0f;
        const ImGuiTableFlags tflags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                       ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
                                       ImGuiTableFlags_Resizable;
        if (ImGui::BeginTable("##disk_entries_table", 3, tflags, ImVec2(0.0f, -footer_reserve)))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 82.0f);
            ImGui::TableHeadersRow();

            std::string pending_cd;
            std::string pending_open_file;

            for (const DiskEntry &de : browser_entries_)
            {
                ImGui::PushID(de.full_path.c_str());
                ImGui::TableNextRow();

                ImGui::TableSetColumnIndex(0);
                if (de.is_dir)
                {
                    ImGui::TextColored(ImVec4(0.98f, 0.82f, 0.36f, 1.0f), "[DIR]");
                }
                else
                {
                    ImGui::TextColored(colorForType(de.guessed_type), "%s", shortBadgeForType(de.guessed_type));
                }

                ImGui::TableSetColumnIndex(1);
                const bool is_sel = (!de.is_dir && browser_selected_file_ == de.full_path);
                const std::string disp = de.is_dir ? (de.name + "/") : de.name;
                if (ImGui::Selectable(disp.c_str(), is_sel,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick))
                {
                    if (de.is_dir)
                    {
                        pending_cd = de.full_path;
                        browser_selected_file_.clear();
                    }
                    else
                    {
                        browser_selected_file_ = de.full_path;
                        browser_pick_folder_mode_ = false;
                        if (ImGui::IsMouseDoubleClicked(0))
                        {
                            pending_open_file = de.full_path;
                        }
                    }
                }

                ImGui::TableSetColumnIndex(2);
                if (de.is_dir)
                    ImGui::TextDisabled("--");
                else
                    ImGui::TextDisabled("%s", formatBytes(de.size_bytes).c_str());

                ImGui::PopID();
            }
            ImGui::EndTable();

            if (!pending_cd.empty())
            {
                navigateDiskBrowserTo(pending_cd);
            }
            if (!pending_open_file.empty())
            {
                if (openExternalResourceFile(engine, pending_open_file, browser_copy_into_root_))
                {
                    ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                    return;
                }
            }
        }

        ImGui::Separator();
        if (browser_pick_folder_mode_)
        {
            ImGui::TextColored(ImVec4(0.58f, 0.86f, 1.0f, 1.0f), "Target Folder: %s", browser_current_dir_.c_str());
            if (ImGui::Button("Mount This Folder as res://", ImVec2(230.0f, 0.0f)))
            {
                if (switchRootFolder(engine, browser_current_dir_))
                    ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(90.0f, 0.0f)))
                ImGui::CloseCurrentPopup();
        }
        else
        {
            if (browser_selected_file_.empty())
                ImGui::TextDisabled("Click a file above (or double-click to select immediately).");
            else
                ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.68f, 1.0f), "Selected: %s", browser_selected_file_.c_str());

            ImGui::Checkbox("Copy file into current res:// folder (unchecked = mount in-place via ext://)",
                            &browser_copy_into_root_);

            ImGui::BeginDisabled(browser_selected_file_.empty());
            if (ImGui::Button("Select & Inspect Resource", ImVec2(210.0f, 0.0f)))
            {
                if (openExternalResourceFile(engine, browser_selected_file_, browser_copy_into_root_))
                    ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Mount Current Folder Instead", ImVec2(205.0f, 0.0f)))
            {
                if (switchRootFolder(engine, browser_current_dir_))
                    ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(90.0f, 0.0f)))
                ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    void FileSystemImportStudio::syncSelectionToInspector(Engine &engine)
    {
        if (!engine.hasAssets() || primary_vpath_.empty()) return;
        const AssetRecord *rec = engine.assets().findAsset(primary_vpath_);
        if (!rec) return;

        editing_vpath_ = rec->virtual_path;
        editing_type_ = rec->import_type;
        editing_params_ = rec->params;
        params_dirty_ = false;
    }

    void FileSystemImportStudio::refreshPreviewForSelection(Engine &engine)
    {
        if (!engine.hasAssets() || primary_vpath_.empty()) return;
        const AssetRecord *rec = engine.assets().findAsset(primary_vpath_);
        if (!rec) return;

        const bool same_asset = (preview_loaded_vpath_ == rec->virtual_path &&
                                 preview_loaded_gen_ == rec->import_generation);

        if (isImageImportType(rec->import_type) ||
            (rec->import_type == ImportResourceType::VideoStream && !rec->secondary_artifact.empty()))
        {
            if (same_asset && preview_loaded_slice_ == preview_slice_ && preview_gpu_tex_ != nullptr)
                return;

            releasePreviewTexture(engine);

            std::shared_ptr<ImageData> slice_img;
            if (isImageImportType(rec->import_type))
            {
                GtexContainer gtex;
                if (engine.assets().loadGtexContainer(rec->virtual_path, gtex))
                {
                    preview_total_slices_ = std::max(1u, gtex.layers);
                    preview_slice_ = std::clamp(preview_slice_, 0, (int)preview_total_slices_ - 1);
                    slice_img = extractSliceAsImage(gtex, (uint32_t)preview_slice_, rec->source_path);
                }
            }
            else if (!rec->secondary_artifact.empty())
            {
                GtexContainer poster;
                if (readGtexFile(rec->secondary_artifact, poster))
                {
                    preview_total_slices_ = 1;
                    preview_slice_ = 0;
                    slice_img = extractSliceAsImage(poster, 0, rec->source_path);
                }
            }

            if (slice_img && slice_img->width > 0 && slice_img->height > 0 && engine.device())
            {
                std::vector<uint8_t> rgba;
                if (slice_img->is_hdr)
                {
                    rgba.resize((size_t)slice_img->width * slice_img->height * 4);
                    for (size_t i = 0; i < rgba.size(); ++i)
                    {
                        const float v = i < slice_img->hdr.size() ? slice_img->hdr[i] : 0.0f;
                        const float m = (i % 4 == 3) ? std::clamp(v, 0.0f, 1.0f)
                                                     : std::clamp(v / (1.0f + std::max(0.0f, v)), 0.0f, 1.0f);
                        rgba[i] = (uint8_t)std::lround(m * 255.0f);
                    }
                }
                else
                {
                    rgba = slice_img->asRGBA8();
                }

                RHI::TextureDesc td;
                td.type = RHI::TextureType::Tex2D;
                td.format = RHI::PixelFormat::RGBA8_UNORM;
                td.width = slice_img->width;
                td.height = slice_img->height;
                td.mip_levels = 1;
                td.usage = (uint32_t)RHI::TextureUsageFlagBits::Sampled |
                           (uint32_t)RHI::TextureUsageFlagBits::TransferDst;
                td.name = "asset_ui_preview";
                preview_gpu_tex_ = engine.device()->createTexture(td);
                if (preview_gpu_tex_)
                {
                    engine.device()->writeTexture(preview_gpu_tex_, rgba.data(), rgba.size(),
                                                  slice_img->width, slice_img->height, 0, 0, 1);
                    preview_w_ = slice_img->width;
                    preview_h_ = slice_img->height;
                    preview_loaded_vpath_ = rec->virtual_path;
                    preview_loaded_gen_ = rec->import_generation;
                    preview_loaded_slice_ = preview_slice_;
                }
            }
            return;
        }

        // Non-image asset: load text / hex preview snippet once per generation
        if (!same_asset)
        {
            releasePreviewTexture(engine);
            preview_text_snippet_.clear();

            if (rec->import_type == ImportResourceType::TextFile ||
                rec->import_type == ImportResourceType::ScriptAsset ||
                rec->import_type == ImportResourceType::ShaderSource ||
                rec->import_type == ImportResourceType::JsonScene ||
                rec->import_type == ImportResourceType::MaterialAsset ||
                rec->import_type == ImportResourceType::AudioBusLayout)
            {
                std::string txt;
                if (engine.assets().loadText(rec->virtual_path, txt))
                {
                    if (txt.size() > 1200) txt = txt.substr(0, 1200) + "\n... [truncated]";
                    preview_text_snippet_ = std::move(txt);
                }
            }
            else
            {
                std::vector<uint8_t> bytes;
                if (engine.assets().loadBytes(rec->virtual_path, bytes))
                {
                    const size_t cap = std::min<size_t>(bytes.size(), 192);
                    std::string hex;
                    char line[128];
                    for (size_t off = 0; off < cap; off += 16)
                    {
                        int pos = std::snprintf(line, sizeof(line), "%04zx: ", off);
                        for (size_t j = 0; j < 16; ++j)
                        {
                            if (off + j < cap)
                                pos += std::snprintf(line + pos, sizeof(line) - (size_t)pos, "%02X ", bytes[off + j]);
                            else
                                pos += std::snprintf(line + pos, sizeof(line) - (size_t)pos, "   ");
                        }
                        pos += std::snprintf(line + pos, sizeof(line) - (size_t)pos, " |");
                        for (size_t j = 0; j < 16 && off + j < cap; ++j)
                        {
                            const unsigned char c = bytes[off + j];
                            line[pos++] = (c >= 32 && c < 127) ? (char)c : '.';
                        }
                        line[pos++] = '|';
                        line[pos++] = '\n';
                        line[pos] = '\0';
                        hex += line;
                    }
                    preview_text_snippet_ = std::move(hex);
                }
            }
            preview_loaded_vpath_ = rec->virtual_path;
            preview_loaded_gen_ = rec->import_generation;
        }
    }

    //==========================================================================
    // Main Panel Entry
    //==========================================================================
    void FileSystemImportStudio::drawPanel(Engine &engine, const std::string &current_scene_name, bool *p_open)
    {
        if (!engine.hasAssets()) return;

        ImGuiIO &io = ImGui::GetIO();
        const float disp_w = std::max(640.0f, io.DisplaySize.x);
        const float disp_h = std::max(480.0f, io.DisplaySize.y);

        // Adaptive docking geometry: fits comfortably on 1024x640, 1280x720, and 1440x900+
        const float win_w = std::clamp(disp_w * 0.50f, 520.0f, 760.0f);
        const float win_h = std::clamp(disp_h - 44.0f, 400.0f, 860.0f);
        ImGui::SetNextWindowPos(ImVec2(std::max(8.0f, disp_w - win_w - 10.0f), 30.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(ImVec2(460.0f, 360.0f), ImVec2(disp_w - 16.0f, disp_h - 34.0f));

        if (!ImGui::Begin("FileSystem & Asset Import Pipeline", p_open))
        {
            ImGui::End();
            return;
        }

        // Handle OS Finder / File Explorer drag-and-drop of folders or resource files!
        for (const std::string &dropped : engine.input().droppedFiles())
        {
            std::error_code ec;
            const std::filesystem::path dp = std::filesystem::u8path(dropped);
            if (std::filesystem::is_directory(dp, ec))
            {
                switchRootFolder(engine, dropped);
            }
            else if (std::filesystem::is_regular_file(dp, ec))
            {
                openExternalResourceFile(engine, dropped, false);
            }
        }

        // Pick a sensible initial selection on first open
        if (primary_vpath_.empty())
        {
            if (engine.assets().findAsset("res://textures/import_slices.png"))
                selectAsset(engine, "res://textures/import_slices.png");
            else
            {
                const auto all = engine.assets().listAssets();
                if (!all.empty()) selectAsset(engine, all.front().virtual_path);
            }
        }
        else if (editing_vpath_ != primary_vpath_)
        {
            syncSelectionToInspector(engine);
        }

        drawTopToolbar(engine);
        drawDiskBrowserModal(engine);

        if (!status_message_.empty())
        {
            const ImVec4 col = status_is_error_ ? ImVec4(1.0f, 0.42f, 0.42f, 1.0f)
                                                : ImVec4(0.45f, 0.95f, 0.62f, 1.0f);
            ImGui::TextColored(col, "%s", status_message_.c_str());
        }

        ImGui::Separator();

        // Split upper FileSystem Browser and lower/right Import + Preview Tabs adaptively
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float avail_h = std::max(240.0f, ImGui::GetContentRegionAvail().y);
        const float top_pane_h = std::clamp(avail_h * 0.43f, 165.0f, 340.0f);

        // Upper split: Left Folder Tree (34%) | Right Asset File Table (66%)
        const float folder_w = std::clamp(avail_w * 0.33f, 145.0f, 235.0f);
        ImGui::BeginChild("##fs_folders", ImVec2(folder_w, top_pane_h), true);
        drawFolderTreePane(engine, top_pane_h);
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("##fs_files", ImVec2(0.0f, top_pane_h), true);
        drawFileListPane(engine, top_pane_h);
        ImGui::EndChild();

        ImGui::Spacing();

        // Lower dock: Godot-style Import | Live Preview & Actions | Generated | Scene Audit
        if (ImGui::BeginTabBar("##asset_pipeline_tabs", ImGuiTabBarFlags_None))
        {
            if (ImGui::BeginTabItem("Import Dock"))
            {
                ImGui::BeginChild("##import_tab_scroll", ImVec2(0, 0), false);
                drawImportTab(engine);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Preview & Live Verify"))
            {
                ImGui::BeginChild("##preview_tab_scroll", ImVec2(0, 0), false);
                drawPreviewAndActionsTab(engine);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Generated (.genesis)"))
            {
                ImGui::BeginChild("##gen_tab_scroll", ImVec2(0, 0), false);
                drawGeneratedTab(engine);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Scene Coverage (22)"))
            {
                ImGui::BeginChild("##audit_tab_scroll", ImVec2(0, 0), false);
                drawSceneAuditTab(engine, current_scene_name);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::End();
    }

    //==========================================================================
    // Top Toolbar (Path Switcher, External Resource Picker & Batch Actions)
    //==========================================================================
    void FileSystemImportStudio::drawTopToolbar(Engine &engine)
    {
        AssetPipeline &pipe = engine.assets();
        const auto all_assets = pipe.listAssets();
        size_t importable_cnt = 0;
        size_t anyfile_cnt = 0;
        size_t ext_cnt = 0;
        for (const auto &r : all_assets)
        {
            if (r.major_class == AssetMajorClass::EngineImportable) ++importable_cnt;
            else ++anyfile_cnt;
            if (isExtVirtualPath(r.virtual_path)) ++ext_cnt;
        }

        // Keep the editable Root/Path bar synced when AssetPipeline root changes
        if (synced_root_path_ != pipe.assetRoot())
        {
            synced_root_path_ = pipe.assetRoot();
            std::snprintf(root_path_input_, sizeof(root_path_input_), "%s", synced_root_path_.c_str());
        }

        // Row 1: Editable Root / Path bar (accepts either a directory to mount or a file to select!)
        ImGui::TextColored(ImVec4(0.58f, 0.84f, 1.0f, 1.0f), "Path:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 46.0f));
        const bool enter_pressed = ImGui::InputTextWithHint(
            "##root_or_file_path",
            "Type/paste folder path (mounts res://) or file path (opens resource)...",
            root_path_input_, sizeof(root_path_input_), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (enter_pressed || ImGui::Button("Go##path_go", ImVec2(40.0f, 0.0f)))
        {
            const std::string target = expandUserPath(root_path_input_);
            std::error_code ec;
            const std::filesystem::path tp = std::filesystem::u8path(target);
            if (std::filesystem::is_directory(tp, ec))
            {
                switchRootFolder(engine, target);
            }
            else if (std::filesystem::is_regular_file(tp, ec))
            {
                openExternalResourceFile(engine, target, false);
                std::snprintf(root_path_input_, sizeof(root_path_input_), "%s", pipe.assetRoot().c_str());
            }
            else
            {
                status_is_error_ = true;
                status_message_ = "Path not found on disk: " + target;
            }
        }

        // Row 2: One-click Browse Root Folder / Select External File / Reset Default Root
        if (ImGui::SmallButton("Browse Root Folder..."))
        {
            openDiskBrowser(engine, true);
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Switch res:// to any directory on disk and browse all resources inside it.");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Select External File..."))
        {
            openDiskBrowser(engine, false);
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Pick any single file outside res:// (in-place via ext:// or copied into res://).");
        }
        if (!pipe.initialAssetRoot().empty() &&
            !ResourceIO::samePhysicalFile(pipe.assetRoot(), pipe.initialAssetRoot()))
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset Default Root"))
            {
                switchRootFolder(engine, pipe.initialAssetRoot());
            }
        }
        ImGui::SameLine();
        if (ext_cnt > 0)
        {
            ImGui::TextDisabled("(%zu assets + %zu ext://)", all_assets.size() - ext_cnt, ext_cnt);
        }
        else
        {
            ImGui::TextDisabled("(%zu: %zu Importable | %zu AnyFile)",
                                all_assets.size(), importable_cnt, anyfile_cnt);
        }

        bool auto_re = pipe.autoReimport();
        if (ImGui::Checkbox("Auto-Reimport", &auto_re))
        {
            pipe.setAutoReimport(auto_re);
            status_is_error_ = false;
            status_message_ = auto_re ? "Auto-reimport file watcher enabled." : "Auto-reimport paused.";
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Poll Changes"))
        {
            const PollSummary ps = pipe.pollChanges(true);
            syncSelectionToInspector(engine);
            status_is_error_ = false;
            char buf[192];
            std::snprintf(buf, sizeof(buf),
                          "Poll complete: +%zu added, ~%zu modified, %zu cascaded, %zu reimported.",
                          ps.added, ps.modified, ps.cascaded, ps.reimported);
            status_message_ = buf;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reimport Selected") && !selected_vpaths_.empty())
        {
            std::vector<std::string> batch(selected_vpaths_.begin(), selected_vpaths_.end());
            std::vector<std::string> errs;
            const size_t n = pipe.reimportAssets(batch, &errs);
            syncSelectionToInspector(engine);
            status_is_error_ = !errs.empty();
            status_message_ = "Reimported " + std::to_string(n) + "/" + std::to_string(batch.size()) + " selected asset(s).";
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reimport All"))
        {
            const size_t n = pipe.reimportAll(false);
            syncSelectionToInspector(engine);
            status_is_error_ = false;
            status_message_ = "Reimported all " + std::to_string(n) + " indexed project assets.";
        }

        // Filter row
        ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x * 0.52f));
        ImGui::InputTextWithHint("##asset_search", "Search path / extension...", search_filter_, sizeof(search_filter_));
        ImGui::SameLine();
        const char *cats[] = {
            "All Classes",
            "Images & Textures",
            "3D Scenes & Splats",
            "Audio & Video",
            "SDF Fonts",
            "Scripts & JSON",
            "AnyFile / Raw",
        };
        ImGui::SetNextItemWidth(std::max(110.0f, ImGui::GetContentRegionAvail().x));
        ImGui::Combo("##asset_cat", &category_filter_, cats, IM_ARRAYSIZE(cats));
    }

    //==========================================================================
    // Left Folder Tree (with `.gdignore` Toggle & `ext://` External Bucket!)
    //==========================================================================
    void FileSystemImportStudio::drawFolderTreePane(Engine &engine, float /*pane_height*/)
    {
        AssetPipeline &pipe = engine.assets();
        ImGui::TextColored(ImVec4(0.65f, 0.82f, 1.0f, 1.0f), "Folders");
        ImGui::SameLine();
        ImGui::Checkbox("Ignored", &show_ignored_folders_);
        ImGui::Separator();

        // Count external `ext://` mounted files
        size_t ext_count = 0;
        for (const auto &r : pipe.listAssets())
        {
            if (isExtVirtualPath(r.virtual_path)) ++ext_count;
        }
        if (ext_count == 0 && selected_folder_ == "__ext__")
        {
            selected_folder_.clear();
        }

        const auto dirs = pipe.listDirectories(show_ignored_folders_);
        for (const std::string &rel : dirs)
        {
            ImGui::PushID(rel.empty() ? "__root__" : rel.c_str());
            const bool is_root = rel.empty();
            const bool ignored = !is_root && pipe.isFolderIgnored(rel);
            const bool selected = (selected_folder_ == rel);

            // Indent by slash depth
            int depth = 0;
            if (!is_root)
            {
                depth = 1;
                for (char c : rel)
                    if (c == '/') ++depth;
            }
            if (depth > 0) ImGui::Indent((float)depth * 8.0f);

            std::string short_name = is_root ? "res:// (All)" : ResourceIO::pathFilename(rel);
            if (ignored) short_name += " [IGN]";

            if (ignored) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.65f, 0.30f, 0.90f));
            if (ImGui::Selectable(short_name.c_str(), selected, ImGuiSelectableFlags_AllowItemOverlap))
            {
                selected_folder_ = rel;
            }
            if (ignored) ImGui::PopStyleColor();

            if (is_root && ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Mounted res:// -> %s", pipe.assetRoot().c_str());
            }

            if (!is_root && ImGui::BeginPopupContextItem("folder_ctx"))
            {
                ImGui::TextDisabled("res://%s", rel.c_str());
                ImGui::Separator();
                if (ImGui::MenuItem(ignored ? "Unignore Folder (Restore .import)" : "Ignore Folder (.gdignore)"))
                {
                    pipe.setFolderIgnored(rel, !ignored, true);
                    status_is_error_ = false;
                    status_message_ = (!ignored ? "Ignored folder res://" : "Unignored folder res://") + rel +
                                      (!ignored ? " (.import sidecars preserved)." : " (restored .import settings).");
                }
                ImGui::EndPopup();
            }

            if (depth > 0) ImGui::Unindent((float)depth * 8.0f);
            ImGui::PopID();

            // Right under `res:// (All)`, show `ext:// (External)` when external files are mounted
            if (is_root && ext_count > 0)
            {
                ImGui::PushID("__ext_bucket__");
                const std::string ext_label = "ext:// (External) [" + std::to_string(ext_count) + "]";
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.65f, 1.0f, 1.0f));
                if (ImGui::Selectable(ext_label.c_str(), selected_folder_ == "__ext__"))
                {
                    selected_folder_ = "__ext__";
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
        }

        // Quick toggle button for the currently selected sub-folder
        if (!selected_folder_.empty() && selected_folder_ != "__ext__")
        {
            ImGui::Separator();
            const bool cur_ig = pipe.isFolderIgnored(selected_folder_);
            if (ImGui::SmallButton(cur_ig ? "Unignore Folder" : "Ignore Folder (.gdignore)"))
            {
                pipe.setFolderIgnored(selected_folder_, !cur_ig, true);
                status_is_error_ = false;
                status_message_ = (!cur_ig ? "Ignored res://" : "Unignored res://") + selected_folder_;
            }
        }
    }

    //==========================================================================
    // Right File List (Multi-Select + Batch Operations)
    //==========================================================================
    void FileSystemImportStudio::drawFileListPane(Engine &engine, float /*pane_height*/)
    {
        AssetPipeline &pipe = engine.assets();
        const auto all_records = pipe.listAssets();
        const std::string needle = lowerStr(search_filter_);

        std::vector<const AssetRecord *> visible;
        visible.reserve(all_records.size());
        for (const auto &r : all_records)
        {
            const bool is_ext = isExtVirtualPath(r.virtual_path);
            if (selected_folder_ == "__ext__")
            {
                if (!is_ext) continue;
            }
            else if (!selected_folder_.empty())
            {
                if (is_ext) continue;
                if (r.relative_path != selected_folder_ &&
                    r.relative_path.rfind(selected_folder_ + "/", 0) != 0)
                {
                    continue;
                }
            }
            if (!matchesCategoryFilter(r, category_filter_)) continue;
            if (!needle.empty() && lowerStr(r.virtual_path).find(needle) == std::string::npos &&
                lowerStr(r.source_path).find(needle) == std::string::npos &&
                lowerStr(importResourceTypeId(r.import_type)).find(needle) == std::string::npos)
            {
                continue;
            }
            visible.push_back(&r);
        }

        // Multi-selection batch bar when >= 2 files are selected
        if (selected_vpaths_.size() >= 2)
        {
            ImGui::TextColored(ImVec4(0.98f, 0.82f, 0.32f, 1.0f), "Multi-Select (%zu):", selected_vpaths_.size());
            ImGui::SameLine();
            if (ImGui::SmallButton("Batch Reimport"))
            {
                std::vector<std::string> paths(selected_vpaths_.begin(), selected_vpaths_.end());
                const size_t ok = pipe.reimportAssets(paths);
                syncSelectionToInspector(engine);
                status_is_error_ = false;
                status_message_ = "Batch reimported " + std::to_string(ok) + " selected assets.";
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear"))
            {
                selected_vpaths_.clear();
                if (!primary_vpath_.empty()) selected_vpaths_.insert(primary_vpath_);
            }
            ImGui::Separator();
        }

        const ImGuiTableFlags tflags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                       ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;
        if (ImGui::BeginTable("##asset_files_table", 4, tflags))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 52.0f);
            ImGui::TableSetupColumn("Asset Path", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 62.0f);
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 76.0f);
            ImGui::TableHeadersRow();

            ImGuiIO &io = ImGui::GetIO();
            for (int row = 0; row < (int)visible.size(); ++row)
            {
                const AssetRecord &rec = *visible[(size_t)row];
                ImGui::PushID(rec.uid.c_str());
                ImGui::TableNextRow();

                const bool is_sel = (selected_vpaths_.count(rec.virtual_path) > 0);
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(colorForType(rec.import_type), "%s", shortBadgeForType(rec.import_type));

                ImGui::TableSetColumnIndex(1);
                const bool is_ext = isExtVirtualPath(rec.virtual_path);
                std::string display_rel;
                if (is_ext)
                {
                    display_rel = "[ext] " + ResourceIO::pathFilename(rec.source_path) +
                                  "  (" + ResourceIO::pathDirectory(rec.source_path) + ")";
                }
                else
                {
                    display_rel = selected_folder_.empty()
                                      ? rec.relative_path
                                      : ResourceIO::pathFilename(rec.relative_path);
                }
                const std::string label = rec.has_custom_sidecar ? (display_rel + " *") : display_rel;
                if (ImGui::Selectable(label.c_str(), is_sel,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowItemOverlap))
                {
                    const bool toggle = io.KeyCtrl || io.KeySuper;
                    const bool range = io.KeyShift && last_clicked_row_ >= 0 && last_clicked_row_ < (int)visible.size();
                    if (range)
                    {
                        const int r0 = std::min(last_clicked_row_, row);
                        const int r1 = std::max(last_clicked_row_, row);
                        for (int k = r0; k <= r1; ++k)
                            selected_vpaths_.insert(visible[(size_t)k]->virtual_path);
                    }
                    else if (toggle)
                    {
                        if (is_sel && selected_vpaths_.size() > 1)
                            selected_vpaths_.erase(rec.virtual_path);
                        else
                            selected_vpaths_.insert(rec.virtual_path);
                    }
                    else
                    {
                        selected_vpaths_.clear();
                        selected_vpaths_.insert(rec.virtual_path);
                    }

                    primary_vpath_ = rec.virtual_path;
                    last_clicked_row_ = row;
                    preview_slice_ = 0;
                    gpu_verify_report_.clear();
                    syncSelectionToInspector(engine);
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::BeginTooltip();
                    ImGui::TextColored(ImVec4(0.62f, 0.86f, 1.0f, 1.0f), "%s", rec.virtual_path.c_str());
                    ImGui::Text("Disk Path: %s", rec.source_path.c_str());
                    ImGui::Text("Import Type: %s", importResourceTypeDisplayName(rec.import_type));
                    ImGui::EndTooltip();
                }

                ImGui::TableSetColumnIndex(2);
                ImGui::TextDisabled("%s", formatBytes(rec.source_size).c_str());

                ImGui::TableSetColumnIndex(3);
                ImGui::TextColored(colorForState(rec.state), "%s", importStateName(rec.state));

                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    //==========================================================================
    // Tab 1: Godot-Inspired Import Dock
    //==========================================================================
    void FileSystemImportStudio::drawImportTab(Engine &engine)
    {
        AssetPipeline &pipe = engine.assets();
        const AssetRecord *rec = pipe.findAsset(primary_vpath_);
        if (!rec)
        {
            ImGui::TextDisabled("Select any file in the FileSystem browser above to inspect or edit its import pipeline.");
            return;
        }

        // Asset Header Summary
        ImGui::TextColored(colorForType(rec->import_type), "[%s]", shortBadgeForType(rec->import_type));
        ImGui::SameLine();
        ImGui::TextWrapped("%s", rec->virtual_path.c_str());

        ImGui::TextDisabled("Major Class: %s  |  UID: %s  |  Gen #%llu%s",
                            rec->major_class == AssetMajorClass::EngineImportable
                                ? "2. EngineImportable"
                                : "1. AnyFile (Generic/Passthrough)",
                            rec->uid.c_str(),
                            (unsigned long long)rec->import_generation,
                            rec->has_custom_sidecar ? "  |  .import sidecar" : "");

        if (!rec->dependencies.empty())
        {
            ImGui::TextColored(ImVec4(0.62f, 0.86f, 0.98f, 1.0f),
                               "Tracked Sub-File Dependencies (%zu):", rec->dependencies.size());
            for (const auto &dep : rec->dependencies)
                ImGui::BulletText("%s", ResourceIO::pathFilename(dep).c_str());
        }

        ImGui::Separator();

        // `Import As:` Resource Type Selector
        const auto compat_types = compatibleImportTypesForPath(rec->source_path);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Import As:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - 140.0f));
        if (ImGui::BeginCombo("##import_as_combo", importResourceTypeDisplayName(editing_type_)))
        {
            for (ImportResourceType ct : compat_types)
            {
                const bool is_cur = (ct == editing_type_);
                if (ImGui::Selectable(importResourceTypeDisplayName(ct), is_cur))
                {
                    if (ct != editing_type_)
                    {
                        pipe.setAssetImportType(rec->virtual_path, ct, keep_compatible_on_switch_, true);
                        preview_slice_ = 0;
                        gpu_verify_report_.clear();
                        syncSelectionToInspector(engine);
                        status_is_error_ = false;
                        status_message_ = std::string("Switched ") + rec->virtual_path + " -> " +
                                          importResourceTypeDisplayName(ct) + " and reimported.";
                        rec = pipe.findAsset(primary_vpath_);
                    }
                }
                if (is_cur) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::Checkbox("Keep Params", &keep_compatible_on_switch_);

        // Multi-selection batch type switch convenience
        if (selected_vpaths_.size() >= 2 && ImGui::SmallButton("Apply This 'Import As' to All Selected"))
        {
            size_t switched = 0;
            for (const std::string &vp : selected_vpaths_)
            {
                if (pipe.setAssetImportType(vp, editing_type_, keep_compatible_on_switch_, true))
                    ++switched;
            }
            syncSelectionToInspector(engine);
            status_is_error_ = false;
            status_message_ = "Switched & reimported " + std::to_string(switched) + " selected assets.";
            rec = pipe.findAsset(primary_vpath_);
        }

        // Preset / Default Import Parameters Bar
        ImGui::Spacing();
        ImGui::TextDisabled("Type Defaults (%s):", importResourceTypeId(editing_type_));
        ImGui::SameLine();
        if (ImGui::SmallButton("Save as Default"))
        {
            pipe.setDefaultImportParams(editing_type_, editing_params_, true);
            status_is_error_ = false;
            status_message_ = std::string("Saved project default preset for ") + importResourceTypeId(editing_type_) + ".";
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Apply Default to All Matching"))
        {
            const size_t n = pipe.applyDefaultsToMatchingAssets(editing_type_, false);
            syncSelectionToInspector(engine);
            status_is_error_ = false;
            status_message_ = "Applied default preset to " + std::to_string(n) + " matching asset(s).";
            rec = pipe.findAsset(primary_vpath_);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset Default"))
        {
            pipe.resetDefaultImportParams(editing_type_, true);
            syncSelectionToInspector(engine);
            status_is_error_ = false;
            status_message_ = std::string("Reset project defaults for ") + importResourceTypeId(editing_type_) + ".";
            rec = pipe.findAsset(primary_vpath_);
        }

        ImGui::Separator();

        // Schema-Driven Parameter Inspector
        const auto &schema = importParamSchema(editing_type_);
        if (schema.empty())
        {
            ImGui::TextDisabled("Passthrough mode ('Keep File'): bytes are served verbatim without transformation.");
        }
        else
        {
            std::string current_group;
            for (const ImportParamSpec &spec : schema)
            {
                if (spec.group != current_group)
                {
                    current_group = spec.group;
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(0.55f, 0.82f, 1.0f, 1.0f), "%s", current_group.c_str());
                }

                ImGui::PushID(spec.key.c_str());
                switch (spec.kind)
                {
                case ImportParamKind::Bool:
                {
                    bool v = editing_params_.value(spec.key, spec.default_value.get<bool>());
                    if (ImGui::Checkbox(spec.label.c_str(), &v))
                    {
                        editing_params_[spec.key] = v;
                        params_dirty_ = true;
                    }
                    break;
                }
                case ImportParamKind::Int:
                {
                    int v = editing_params_.value(spec.key, spec.default_value.get<int>());
                    if (ImGui::DragInt(spec.label.c_str(), &v, 1.0f, (int)spec.min_value, (int)spec.max_value))
                    {
                        v = std::clamp(v, (int)spec.min_value, (int)spec.max_value);
                        editing_params_[spec.key] = v;
                        params_dirty_ = true;
                    }
                    break;
                }
                case ImportParamKind::Float:
                {
                    float v = (float)editing_params_.value(spec.key, spec.default_value.get<double>());
                    const float step = (spec.max_value - spec.min_value > 50.0) ? 0.5f : 0.02f;
                    if (ImGui::DragFloat(spec.label.c_str(), &v, step,
                                         (float)spec.min_value, (float)spec.max_value, "%.3f"))
                    {
                        v = std::clamp(v, (float)spec.min_value, (float)spec.max_value);
                        editing_params_[spec.key] = (double)v;
                        params_dirty_ = true;
                    }
                    break;
                }
                case ImportParamKind::Enum:
                {
                    int idx = editing_params_.value(spec.key, spec.default_value.get<int>());
                    idx = std::clamp(idx, 0, std::max(0, (int)spec.enum_options.size() - 1));
                    const char *preview_lbl = idx < (int)spec.enum_options.size()
                                                  ? spec.enum_options[(size_t)idx].c_str()
                                                  : "";
                    if (ImGui::BeginCombo(spec.label.c_str(), preview_lbl))
                    {
                        for (int oi = 0; oi < (int)spec.enum_options.size(); ++oi)
                        {
                            const bool sel = (oi == idx);
                            if (ImGui::Selectable(spec.enum_options[(size_t)oi].c_str(), sel))
                            {
                                editing_params_[spec.key] = oi;
                                params_dirty_ = true;
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    break;
                }
                case ImportParamKind::String:
                {
                    std::string sv = editing_params_.value(spec.key, spec.default_value.get<std::string>());
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "%s", sv.c_str());
                    if (ImGui::InputText(spec.label.c_str(), buf, sizeof(buf)))
                    {
                        editing_params_[spec.key] = std::string(buf);
                        params_dirty_ = true;
                    }
                    break;
                }
                }
                if (!spec.tooltip.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", spec.tooltip.c_str());
                ImGui::PopID();
            }
        }

        ImGui::Spacing();
        ImGui::Separator();

        // Action Bar: Reimport & Revert (Godot Import Dock bottom bar)
        if (params_dirty_)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.28f, 1.0f), "Parameters modified - click Reimport to apply.");
        }

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.82f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.62f, 0.94f, 1.0f));
        if (ImGui::Button("Reimport", ImVec2(140.0f, 0.0f)))
        {
            const bool ok = pipe.setImportParams(primary_vpath_, editing_params_, true);
            syncSelectionToInspector(engine);
            gpu_verify_report_.clear();
            status_is_error_ = !ok;
            status_message_ = ok ? ("Reimported " + primary_vpath_ + " and refreshed live scene bindings.")
                                 : ("Reimport failed for " + primary_vpath_);
        }
        ImGui::PopStyleColor(2);

        ImGui::SameLine();
        if (ImGui::Button("Revert to Default", ImVec2(140.0f, 0.0f)))
        {
            pipe.revertAssetParamsToDefault(primary_vpath_, true);
            syncSelectionToInspector(engine);
            gpu_verify_report_.clear();
            status_is_error_ = false;
            status_message_ = "Reverted " + primary_vpath_ + " to default parameters.";
        }

        if (rec && !rec->last_error.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.38f, 0.38f, 1.0f), "Error: %s", rec->last_error.c_str());
        }
    }

    //==========================================================================
    // Tab 2: Live Multi-Resource Preview & Interactive Verification
    //==========================================================================
    void FileSystemImportStudio::drawPreviewAndActionsTab(Engine &engine)
    {
        AssetPipeline &pipe = engine.assets();
        const AssetRecord *rec = pipe.findAsset(primary_vpath_);
        if (!rec)
        {
            ImGui::TextDisabled("No asset selected.");
            return;
        }

        refreshPreviewForSelection(engine);

        // 1. Image / Layered Texture / Atlas / BitMap Preview + Native GPU Verification
        if (isImageImportType(rec->import_type))
        {
            ImGui::Text("Imported %s  |  %ux%u  |  Slices/Depth: %u",
                        importResourceTypeDisplayName(rec->import_type),
                        preview_w_, preview_h_, preview_total_slices_);

            if (preview_total_slices_ > 1)
            {
                if (ImGui::SliderInt("Inspect Layer / Depth Slice", &preview_slice_, 0, (int)preview_total_slices_ - 1))
                {
                    refreshPreviewForSelection(engine);
                }
            }

            if (preview_gpu_tex_)
            {
                const float max_side = 180.0f;
                const float aspect = preview_h_ > 0 ? (float)preview_w_ / (float)preview_h_ : 1.0f;
                const float draw_w = aspect >= 1.0f ? max_side : max_side * aspect;
                const float draw_h = aspect >= 1.0f ? max_side / std::max(0.01f, aspect) : max_side;
                ImGui::Image((ImTextureID)preview_gpu_tex_, ImVec2(draw_w, draw_h));
            }

            // Interactive GPU verification button (uploads native Tex2DArray / Tex3D / TexCube / Tex2D & reads back!)
            if (ImGui::Button("Verify Native RHI GPU Upload & Slice Readback"))
            {
                RHI::RHITexture *native_tex = pipe.createGpuTexture(engine.device(), rec->virtual_path, "ui_gpu_verify");
                if (native_tex)
                {
                    std::vector<uint8_t> px0;
                    const uint32_t check_slice = (uint32_t)std::clamp(preview_slice_, 0, (int)preview_total_slices_ - 1);
                    const bool rb_ok = readbackGpuTextureSlice(engine.device(), native_tex, check_slice, px0);
                    char msg[256];
                    if (rb_ok && px0.size() >= 4)
                    {
                        const size_t mid = ((size_t)(native_tex->height() / 2) * native_tex->width() +
                                            (native_tex->width() / 2)) * 4;
                        const size_t idx = mid + 3 < px0.size() ? mid : 0;
                        std::snprintf(msg, sizeof(msg),
                                      "PASS [%s]: RHITexture type=%u fmt=%u %ux%u (layers=%u, depth=%u) | Slice %u center RGBA=(%u,%u,%u,%u)",
                                      RHI::backendTypeName(engine.device()->backend()),
                                      (unsigned)native_tex->desc().type, (unsigned)native_tex->format(),
                                      native_tex->width(), native_tex->height(),
                                      native_tex->desc().array_layers, native_tex->desc().depth,
                                      check_slice, px0[idx], px0[idx + 1], px0[idx + 2], px0[idx + 3]);
                        gpu_verify_passed_ = true;
                    }
                    else
                    {
                        std::snprintf(msg, sizeof(msg), "Readback failed on slice %u", check_slice);
                        gpu_verify_passed_ = false;
                    }
                    gpu_verify_report_ = msg;
                    engine.device()->destroyTexture(native_tex);
                }
                else
                {
                    gpu_verify_passed_ = false;
                    gpu_verify_report_ = "Failed to create native RHI texture.";
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Spawn Textured Cube in 3D Scene"))
            {
                const uint32_t idx = spawned_preview_counter_++;
                const std::string mat_name = "PreviewTexMat_" + std::to_string(idx);
                Render::MaterialPtr mat = engine.render().scene().createMaterial(mat_name);
                mat->roughness = 0.30f;
                mat->metallic = 0.08f;
                mat->setTexture(Render::TextureSlot::BaseColor, rec->source_path);

                ECS::World &world = engine.world();
                ECS::Entity cube_e = world.createEntity("PreviewCube_" + ResourceIO::pathFilename(rec->source_path));
                ECS::TransformComponent tr;
                const float x_off = ((float)(idx % 5) - 2.0f) * 1.15f;
                tr.position = Math::Vec3(x_off, 1.05f, 0.4f);
                tr.scale = Math::Vec3(0.95f);
                world.addComponent<ECS::TransformComponent>(cube_e, tr);
                Reflect::attachMesh(cube_e, Reflect::createMeshAsset("box", 1.0f, 1), mat);

                status_is_error_ = false;
                status_message_ = "Spawned 3D preview cube with '" + ResourceIO::pathFilename(rec->source_path) +
                                  "' (edit Import Dock & Reimport to hot-reload!).";
            }
            if (!gpu_verify_report_.empty())
            {
                ImGui::TextColored(gpu_verify_passed_ ? ImVec4(0.38f, 0.95f, 0.55f, 1.0f)
                                                      : ImVec4(1.0f, 0.40f, 0.40f, 1.0f),
                                   "%s", gpu_verify_report_.c_str());
            }

            if (rec->import_type == ImportResourceType::BitMap && rec->metadata.contains("true_bits"))
            {
                ImGui::Text("BitMap 1-Bit Mask: %llu / %llu opaque bits (%.1f%% coverage)",
                            (unsigned long long)rec->metadata.value("true_bits", 0ull),
                            (unsigned long long)rec->metadata.value("total_bits", 0ull),
                            rec->metadata.value("coverage_ratio", 0.0) * 100.0);
            }
        }
        // 2. 3D Model / Scene Interactive Actions
        else if (isModelImportType(rec->import_type))
        {
            if (!rec->metadata.empty())
            {
                ImGui::Text("Meshes: %u  |  Vertices: %u  |  Triangles: %u",
                            rec->metadata.value("mesh_count", 0u),
                            rec->metadata.value("vertex_count", 0u),
                            rec->metadata.value("triangle_count", 0u));
                ImGui::Text("Skins: %u (%u joints)  |  Animation Clips: %u",
                            rec->metadata.value("skin_count", 0u),
                            rec->metadata.value("joint_count", 0u),
                            rec->metadata.value("animation_count", 0u));
                if (rec->metadata.contains("bounds_size") && rec->metadata["bounds_size"].is_array() &&
                    rec->metadata["bounds_size"].size() == 3)
                {
                    ImGui::Text("Imported Bounds Size: (%.3f, %.3f, %.3f)",
                                rec->metadata["bounds_size"][0].get<double>(),
                                rec->metadata["bounds_size"][1].get<double>(),
                                rec->metadata["bounds_size"][2].get<double>());
                }
            }
            if (ImGui::Button("Spawn Instance in Active 3D Scene"))
            {
                ECS::Entity spawned = engine.spawnModel(rec->source_path, Math::Vec3(0.0f, 0.6f, 0.0f), 1.0f);
                if (spawned.valid() && engine.hasAnimation())
                {
                    if (auto *pl = engine.animation().player(engine.world(), spawned))
                    {
                        if (pl->library() && !pl->library()->names().empty())
                            pl->play(pl->library()->names().front());
                    }
                }
                status_is_error_ = !spawned.valid();
                status_message_ = spawned.valid()
                                      ? ("Spawned '" + ResourceIO::pathFilename(rec->source_path) +
                                         "' (change Root Scale & click Reimport to see live scaling!).")
                                      : "Failed to spawn model.";
            }
        }
        // 3. AudioStream Waveform + Live AudioServer Audition
        else if (rec->import_type == ImportResourceType::AudioStream)
        {
            if (rec->metadata.empty())
            {
                pipe.reimport(rec->virtual_path);
                rec = pipe.findAsset(primary_vpath_);
            }
            if (rec && !rec->metadata.empty())
            {
                ImGui::Text("Format: %s -> .gaud.wav  |  %u Hz  |  %u ch  |  %.3f s (RMS %.1f dB)",
                            rec->metadata.value("source_format", "Audio").c_str(),
                            rec->metadata.value("sample_rate", 48000u),
                            rec->metadata.value("channels", 2u),
                            rec->metadata.value("duration_sec", 0.0),
                            rec->metadata.value("rms_db", -90.0));

                if (rec->metadata.contains("waveform_peaks") && rec->metadata["waveform_peaks"].is_array())
                {
                    std::vector<float> peaks;
                    for (const auto &v : rec->metadata["waveform_peaks"])
                        if (v.is_number()) peaks.push_back(v.get<float>());
                    if (!peaks.empty())
                    {
                        ImGui::PlotHistogram("##audio_wave", peaks.data(), (int)peaks.size(), 0,
                                             "Imported Waveform Envelope", 0.0f, 1.0f, ImVec2(-1.0f, 68.0f));
                    }
                }
            }

            if (engine.hasAudio())
            {
                const bool playing = (preview_voice_ != Audio::kInvalidVoiceId &&
                                      engine.audio().isPlaying(preview_voice_) &&
                                      preview_audio_vpath_ == primary_vpath_);
                if (ImGui::Button(playing ? "Stop Audition" : "Play Imported Stream (AudioServer)"))
                {
                    if (playing)
                    {
                        stopAudioPreview(engine);
                    }
                    else
                    {
                        stopAudioPreview(engine);
                        std::string err;
                        Audio::AudioStreamPtr st = engine.audio().loadStream(rec->source_path, true, &err);
                        if (st)
                        {
                            Audio::VoiceParams vp;
                            vp.bus = "Master";
                            vp.loop = st->defaultLoop();
                            preview_voice_ = engine.audio().play(st, vp);
                            preview_audio_vpath_ = primary_vpath_;
                            status_is_error_ = false;
                            status_message_ = "Playing imported stream via AudioServer (" +
                                              std::to_string(st->sampleRate()) + " Hz).";
                        }
                        else
                        {
                            status_is_error_ = true;
                            status_message_ = "Audio load failed: " + err;
                        }
                    }
                }
            }
        }
        // 4. VideoStream Poster & Probe
        else if (rec->import_type == ImportResourceType::VideoStream)
        {
            if (rec->metadata.empty())
            {
                pipe.reimport(rec->virtual_path);
                rec = pipe.findAsset(primary_vpath_);
                refreshPreviewForSelection(engine);
            }
            if (rec && !rec->metadata.empty())
            {
                ImGui::Text("Video: %dx%d @ %.2f fps  |  Duration: %.2f s  |  Codec: %s",
                            rec->metadata.value("width", 0),
                            rec->metadata.value("height", 0),
                            rec->metadata.value("fps", 0.0),
                            rec->metadata.value("duration_sec", 0.0),
                            rec->metadata.value("video_codec", "n/a").c_str());
            }
            if (preview_gpu_tex_)
            {
                ImGui::Image((ImTextureID)preview_gpu_tex_, ImVec2(200.0f, 112.0f));
            }
        }
        // 5. FontSDF Hot-Apply
        else if (rec->import_type == ImportResourceType::FontSDF)
        {
            if (rec->metadata.empty())
            {
                pipe.reimport(rec->virtual_path);
                rec = pipe.findAsset(primary_vpath_);
            }
            if (rec && !rec->metadata.empty())
            {
                ImGui::Text("TrueType Glyphs: %d  |  Atlas: %d px  |  Raster: %.1f px",
                            rec->metadata.value("num_glyphs", 0),
                            rec->metadata.value("atlas_size", 1024),
                            rec->metadata.value("glyph_pixels", 56.0));
            }
            if (ImGui::Button("Hot-Apply as Global Engine SDF Font"))
            {
                const uint32_t asz = (uint32_t)editing_params_.value("atlas_size", 1024);
                const float gpx = (float)editing_params_.value("glyph_pixels", 56.0);
                const bool ok = engine.render().reloadFont(rec->source_path, asz, gpx);
                status_is_error_ = !ok;
                status_message_ = ok ? ("Reloaded global SDF font from " + rec->virtual_path)
                                     : "Failed reloading SDF font.";
            }
        }
        // 6. Text / Script / AnyFile Hex & Sanitized Content View
        else
        {
            ImGui::TextDisabled("Content Preview (%s):",
                                rec->major_class == AssetMajorClass::AnyFile ? "Class 1: AnyFile" : "Text / Metadata");
            ImGui::InputTextMultiline("##text_hex_preview",
                                      const_cast<char *>(preview_text_snippet_.c_str()),
                                      preview_text_snippet_.size() + 1,
                                      ImVec2(-1.0f, 165.0f),
                                      ImGuiInputTextFlags_ReadOnly);
        }
    }

    //==========================================================================
    // Tab 3: Generated Artifacts (`.genesis/imported/`)
    //==========================================================================
    void FileSystemImportStudio::drawGeneratedTab(Engine &engine)
    {
        AssetPipeline &pipe = engine.assets();
        const auto files = pipe.listGeneratedFiles();

        ImGui::Text("Artifact Cache: %s (%zu files)", pipe.importedDir().c_str(), files.size());
        if (ImGui::SmallButton("Clean Orphans"))
        {
            const size_t n = pipe.cleanOrphanGeneratedFiles();
            status_is_error_ = false;
            status_message_ = "Cleaned " + std::to_string(n) + " orphan generated file(s).";
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clean All Generated"))
        {
            releasePreviewTexture(engine);
            const size_t n = pipe.cleanAllGeneratedFiles();
            status_is_error_ = false;
            status_message_ = "Cleared " + std::to_string(n) + " generated artifact(s) from .genesis/imported.";
        }

        ImGui::Separator();
        if (ImGui::BeginTable("##gen_files_tbl", 4,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable))
        {
            ImGui::TableSetupColumn("Generated File", ImGuiTableColumnFlags_WidthFixed, 175.0f);
            ImGui::TableSetupColumn("Source Asset", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 68.0f);
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 68.0f);
            ImGui::TableHeadersRow();

            for (const auto &f : files)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%s", f.file_name.c_str());
                ImGui::TableSetColumnIndex(1);
                if (f.orphan)
                    ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.30f, 1.0f), "<orphan>");
                else
                    ImGui::TextDisabled("%s", f.source_virtual_path.c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::TextColored(colorForType(f.import_type), "%s", shortBadgeForType(f.import_type));
                ImGui::TableSetColumnIndex(3);
                ImGui::TextDisabled("%s", formatBytes(f.size_bytes).c_str());
            }
            ImGui::EndTable();
        }
    }

    //==========================================================================
    // Tab 4: Per-Scene Asset Coverage & Verification Matrix
    //==========================================================================
    void FileSystemImportStudio::drawSceneAuditTab(Engine &engine, const std::string &current_scene_name)
    {
        AssetPipeline &pipe = engine.assets();

        ImGui::Text("Active Scene: %s", current_scene_name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Audit & Verify Active Scene"))
        {
            active_scene_report_ = pipe.auditSceneCoverage(current_scene_name, true, &engine);
            has_active_scene_report_ = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Audit All 22 Scenes"))
        {
            all_scenes_reports_ = pipe.auditAllScenes(false);
        }

        if (has_active_scene_report_)
        {
            ImGui::Separator();
            ImGui::TextColored(active_scene_report_.all_passed ? ImVec4(0.38f, 0.95f, 0.55f, 1.0f)
                                                               : ImVec4(1.0f, 0.65f, 0.30f, 1.0f),
                               "%s: %zu/%zu assets verified (%zu Importable, %zu AnyFile)",
                               active_scene_report_.scene_label.c_str(),
                               active_scene_report_.imported_ok,
                               active_scene_report_.total_assets,
                               active_scene_report_.engine_importable_count,
                               active_scene_report_.any_file_count);
            for (const auto &a : active_scene_report_.assets)
            {
                ImGui::BulletText("[%s] %s (%s) -> %s",
                                  shortBadgeForType(a.import_type),
                                  a.virtual_path.c_str(),
                                  a.role.c_str(),
                                  a.import_verified ? "OK" : "MISSING");
            }
        }

        if (!all_scenes_reports_.empty())
        {
            ImGui::Separator();
            if (ImGui::BeginTable("##all_scenes_audit_tbl", 5,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable))
            {
                ImGui::TableSetupColumn("Scene", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Assets", ImGuiTableColumnFlags_WidthFixed, 52.0f);
                ImGui::TableSetupColumn("Importable", ImGuiTableColumnFlags_WidthFixed, 72.0f);
                ImGui::TableSetupColumn("AnyFile", ImGuiTableColumnFlags_WidthFixed, 56.0f);
                ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthFixed, 60.0f);
                ImGui::TableHeadersRow();

                for (const auto &rep : all_scenes_reports_)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%s", rep.scene_label.c_str());
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%zu", rep.total_assets);
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%zu", rep.engine_importable_count);
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%zu", rep.any_file_count);
                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextColored(rep.all_passed ? ImVec4(0.38f, 0.95f, 0.55f, 1.0f)
                                                      : ImVec4(1.0f, 0.42f, 0.42f, 1.0f),
                                       "%s", rep.all_passed ? "PASS" : "WARN");
                }
                ImGui::EndTable();
            }
        }
    }

} // namespace Demo
