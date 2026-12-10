/*
 * Genesis Render Editor - FileSystem (AssetPipeline VFS) & Schema-Driven Import Sidecar Dock
 */
#include "editor/ui/filesystem_import_dock.hpp"
#include "editor/ui/editor_theme.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdio>

namespace Genesis
{
    namespace Editor
    {
        namespace
        {
            EditorIcon iconForBrowserEntry(const VfsBrowserEntry &e)
            {
                if (e.is_directory) return EditorIcon::Folder;
                if (e.resource_type == Assets::ImportResourceType::AssetPackage) return EditorIcon::PackageFile;
                if (e.resource_type == Assets::ImportResourceType::JsonScene) return EditorIcon::SceneFile;
                if (Assets::isImageImportType(e.resource_type)) return EditorIcon::TextureFile;
                if (Assets::isModelImportType(e.resource_type)) return EditorIcon::Mesh;
                if (e.resource_type == Assets::ImportResourceType::ScriptAsset) return EditorIcon::ScriptFile;
                if (e.resource_type == Assets::ImportResourceType::AudioStream) return EditorIcon::Audio;
                return EditorIcon::File;
            }

            ImU32 colorForBrowserEntry(const VfsBrowserEntry &e)
            {
                if (e.is_directory) return IM_COL32(238, 192, 92, 255);
                if (e.resource_type == Assets::ImportResourceType::AssetPackage) return Theme::kAccentBright;
                if (Assets::isImageImportType(e.resource_type)) return IM_COL32(130, 215, 165, 255);
                if (Assets::isModelImportType(e.resource_type)) return Theme::kNode3D;
                if (e.resource_type == Assets::ImportResourceType::ScriptAsset) return Theme::kWarning;
                if (e.resource_type == Assets::ImportResourceType::AudioStream) return Theme::kNodeAudio;
                return Theme::kText;
            }
        } // namespace

        void FileSystemImportDock::initialize(Engine *engine, AssetPipelineBridge *asset_bridge)
        {
            engine_ = engine;
            bridge_ = asset_bridge;
            current_dir_ = "res://";
        }

        void FileSystemImportDock::selectAssetVPath(const std::string &vpath)
        {
            selected_vpath_ = vpath;
            import_loaded_ = false;
            if (!engine_ || !engine_->hasAssets() || vpath.empty()) return;
            if (const auto *rec = engine_->assets().findAsset(vpath))
            {
                import_type_ = rec->import_type;
                import_params_ = engine_->assets().getImportParams(vpath);
                import_loaded_ = true;
            }
        }

        void FileSystemImportDock::drawFileSystemDock()
        {
            if (!ImGui::Begin("FileSystem"))
            {
                ImGui::End();
                return;
            }
            if (!bridge_ || !bridge_->pipeline())
            {
                ImGui::TextDisabled("AssetPipeline unavailable.");
                ImGui::End();
                return;
            }

            // Breadcrumb bar
            if (ImGui::SmallButton("res://"))
                current_dir_ = "res://";
            if (current_dir_ != "res://" && current_dir_.size() > 6)
            {
                std::string rel = current_dir_.substr(6);
                std::string accum = "res://";
                size_t pos = 0;
                while (pos < rel.size())
                {
                    const size_t slash = rel.find('/', pos);
                    const std::string seg = (slash == std::string::npos) ? rel.substr(pos) : rel.substr(pos, slash - pos);
                    if (!seg.empty())
                    {
                        if (accum.back() != '/') accum += '/';
                        accum += seg;
                        ImGui::SameLine(0.0f, 3.0f);
                        ImGui::TextDisabled("/");
                        ImGui::SameLine(0.0f, 3.0f);
                        if (ImGui::SmallButton((seg + "##bc_" + accum).c_str()))
                            current_dir_ = accum;
                    }
                    if (slash == std::string::npos) break;
                    pos = slash + 1;
                }
            }

            char sbuf[128] = {};
            std::snprintf(sbuf, sizeof(sbuf), "%s", search_filter_.c_str());
            ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - 58.0f));
            if (ImGui::InputTextWithHint("##vfs_search", "Search res:// assets...", sbuf, sizeof(sbuf)))
                search_filter_ = sbuf;
            ImGui::SameLine();
            if (ImGui::Button("Scan", ImVec2(50.0f, 0.0f)))
            {
                bridge_->pipeline()->scan();
                if (onLog) onLog("AssetPipeline scanned res://");
            }

            ImGui::Separator();
            ImGui::BeginChild("##vfs_entries", ImVec2(0, 0), false);

            if (search_filter_.empty() && current_dir_ != "res://")
            {
                if (ImGui::Selectable("..  (Parent Directory)", false, ImGuiSelectableFlags_AllowDoubleClick))
                {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        const size_t sl = current_dir_.find_last_of('/');
                        current_dir_ = (sl == std::string::npos || sl <= 5) ? "res://" : current_dir_.substr(0, sl);
                    }
                }
            }

            const auto entries = bridge_->listDirectory(current_dir_, search_filter_);
            ImDrawList *dl = ImGui::GetWindowDrawList();
            for (const auto &entry : entries)
            {
                ImGui::PushID(entry.virtual_path.c_str());
                const bool is_sel = (selected_vpath_ == entry.virtual_path);
                const ImVec2 rpos = ImGui::GetCursorScreenPos();

                if (ImGui::Selectable("##vfs_row", is_sel, ImGuiSelectableFlags_AllowDoubleClick))
                {
                    if (!entry.is_directory)
                        selectAssetVPath(entry.virtual_path);

                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        if (entry.is_directory)
                        {
                            current_dir_ = entry.virtual_path;
                        }
                        else if (entry.resource_type == Assets::ImportResourceType::JsonScene ||
                                 (entry.name.size() >= 11 && entry.name.substr(entry.name.size() - 11) == ".scene.json"))
                        {
                            if (onOpenSceneRequested) onOpenSceneRequested(entry.physical_path);
                        }
                        else if (entry.resource_type == Assets::ImportResourceType::AssetPackage ||
                                 (entry.name.size() >= 5 && entry.name.substr(entry.name.size() - 5) == ".gpkg"))
                        {
                            if (onImportGpkgRequested) onImportGpkgRequested(entry.physical_path);
                        }
                        else if (Assets::isModelImportType(entry.resource_type))
                        {
                            if (onInstantiateModelRequested) onInstantiateModelRequested(entry.virtual_path);
                        }
                    }
                }

                // Drag source for Viewport3D & Inspector slots!
                if (!entry.is_directory && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
                {
                    ImGui::SetDragDropPayload("GENESIS_VFS_ASSET",
                                              entry.virtual_path.c_str(),
                                              entry.virtual_path.size() + 1);
                    ImGui::Text("%s", entry.virtual_path.c_str());
                    ImGui::EndDragDropSource();
                }

                Theme::drawIcon(dl, iconForBrowserEntry(entry),
                                ImVec2(rpos.x + 11.0f, rpos.y + 9.0f), 14.0f, colorForBrowserEntry(entry));
                dl->AddText(ImVec2(rpos.x + 24.0f, rpos.y + 1.5f), Theme::kText, entry.name.c_str());
                ImGui::PopID();
            }

            ImGui::EndChild();
            ImGui::End();
        }

        void FileSystemImportDock::drawImportDock()
        {
            if (!ImGui::Begin("Import"))
            {
                ImGui::End();
                return;
            }

            if (!engine_ || !engine_->hasAssets() || selected_vpath_.empty() || !import_loaded_)
            {
                ImGui::TextDisabled("Select an asset in FileSystem to inspect or reimport its .import sidecar.");
                ImGui::End();
                return;
            }

            const auto *rec = engine_->assets().findAsset(selected_vpath_);
            if (!rec)
            {
                ImGui::TextDisabled("Asset not indexed in AssetPipeline: %s", selected_vpath_.c_str());
                ImGui::End();
                return;
            }

            ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s", rec->virtual_path.c_str());
            ImGui::TextDisabled("UID: %s  |  State: %s",
                                rec->uid.c_str(), Assets::importStateName(rec->state));
            ImGui::Separator();

            const auto compat_types = Assets::compatibleImportTypesForPath(rec->virtual_path);
            if (!compat_types.empty())
            {
                if (ImGui::BeginCombo("Import As", Assets::importResourceTypeDisplayName(import_type_)))
                {
                    for (auto t : compat_types)
                    {
                        const bool sel = (t == import_type_);
                        if (ImGui::Selectable(Assets::importResourceTypeDisplayName(t), sel))
                        {
                            import_type_ = t;
                            import_params_ = Assets::builtInDefaultParams(t);
                        }
                    }
                    ImGui::EndCombo();
                }
            }

            // Schema-driven parameter widgets straight from `Assets::importParamSchema`!
            const auto &schema = Assets::importParamSchema(import_type_);
            std::string cur_group;
            for (const auto &spec : schema)
            {
                if (!spec.group.empty() && spec.group != cur_group)
                {
                    cur_group = spec.group;
                    ImGui::Spacing();
                    ImGui::TextDisabled("%s", cur_group.c_str());
                }

                ImGui::PushID(spec.key.c_str());
                if (spec.kind == Assets::ImportParamKind::Bool)
                {
                    bool v = import_params_.value(spec.key, spec.default_value.is_boolean() ? spec.default_value.get<bool>() : false);
                    if (ImGui::Checkbox(spec.label.c_str(), &v))
                        import_params_[spec.key] = v;
                }
                else if (spec.kind == Assets::ImportParamKind::Int)
                {
                    int v = import_params_.value(spec.key, spec.default_value.is_number_integer() ? spec.default_value.get<int>() : 0);
                    if (ImGui::SliderInt(spec.label.c_str(), &v, (int)spec.min_value, (int)spec.max_value))
                        import_params_[spec.key] = v;
                }
                else if (spec.kind == Assets::ImportParamKind::Float)
                {
                    float v = import_params_.value(spec.key, spec.default_value.is_number() ? (float)spec.default_value.get<double>() : 1.0f);
                    if (ImGui::SliderFloat(spec.label.c_str(), &v, (float)spec.min_value, (float)spec.max_value))
                        import_params_[spec.key] = v;
                }
                else if (spec.kind == Assets::ImportParamKind::Enum && !spec.enum_options.empty())
                {
                    std::string cur = import_params_.value(
                        spec.key, spec.default_value.is_string() ? spec.default_value.get<std::string>() : spec.enum_options.front());
                    if (ImGui::BeginCombo(spec.label.c_str(), cur.c_str()))
                    {
                        for (const auto &opt : spec.enum_options)
                        {
                            if (ImGui::Selectable(opt.c_str(), opt == cur))
                                import_params_[spec.key] = opt;
                        }
                        ImGui::EndCombo();
                    }
                }
                else if (spec.kind == Assets::ImportParamKind::String)
                {
                    std::string s = import_params_.value(spec.key, std::string());
                    char buf[256] = {};
                    std::snprintf(buf, sizeof(buf), "%s", s.c_str());
                    if (ImGui::InputText(spec.label.c_str(), buf, sizeof(buf)))
                        import_params_[spec.key] = std::string(buf);
                }
                if (!spec.tooltip.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", spec.tooltip.c_str());
                ImGui::PopID();
            }

            ImGui::Spacing();
            if (ImGui::Button("Reimport", ImVec2(120.0f, 0.0f)))
            {
                if (import_type_ != rec->import_type)
                    engine_->assets().setAssetImportType(selected_vpath_, import_type_, true, false);
                engine_->assets().setImportParams(selected_vpath_, import_params_, true);
                if (onLog) onLog("Reimported " + selected_vpath_);
            }
            ImGui::SameLine();
            if (ImGui::Button("Reset Defaults", ImVec2(120.0f, 0.0f)))
            {
                engine_->assets().revertAssetParamsToDefault(selected_vpath_, true);
                selectAssetVPath(selected_vpath_);
            }

            if (!rec->dependencies.empty())
            {
                ImGui::Separator();
                ImGui::TextDisabled("Dependencies (%zu):", rec->dependencies.size());
                for (const auto &dep : rec->dependencies)
                    ImGui::BulletText("%s", dep.c_str());
            }

            ImGui::End();
        }

    } // namespace Editor
} // namespace Genesis
