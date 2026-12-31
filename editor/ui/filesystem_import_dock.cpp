/*
 * Genesis Render Editor - FileSystem (AssetPipeline VFS) & Schema-Driven Import Sidecar Dock
 */
#include "editor/ui/filesystem_import_dock.hpp"
#include "audio/audio_server.hpp"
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
                if (e.resource_type == Assets::ImportResourceType::SpriteSequence) return EditorIcon::Sprite2D;
                if (Assets::isImageImportType(e.resource_type) || e.resource_type == Assets::ImportResourceType::Ktx2) return EditorIcon::TextureFile;
                if (Assets::isModelImportType(e.resource_type) || e.resource_type == Assets::ImportResourceType::GaussianSplat) return EditorIcon::Mesh;
                if (e.resource_type == Assets::ImportResourceType::ScriptAsset) return EditorIcon::ScriptFile;
                if (e.resource_type == Assets::ImportResourceType::AudioStream) return EditorIcon::Audio;
                if (e.resource_type == Assets::ImportResourceType::VideoStream) return EditorIcon::Sprite2D;
                return EditorIcon::File;
            }

            ImU32 colorForBrowserEntry(const VfsBrowserEntry &e)
            {
                if (e.is_directory) return IM_COL32(238, 192, 92, 255);
                if (e.resource_type == Assets::ImportResourceType::AssetPackage) return Theme::kAccentBright;
                if (e.resource_type == Assets::ImportResourceType::SpriteSequence) return IM_COL32(255, 190, 120, 255);
                if (Assets::isImageImportType(e.resource_type) || e.resource_type == Assets::ImportResourceType::Ktx2) return IM_COL32(130, 215, 165, 255);
                if (Assets::isModelImportType(e.resource_type) || e.resource_type == Assets::ImportResourceType::GaussianSplat) return Theme::kNode3D;
                if (e.resource_type == Assets::ImportResourceType::ScriptAsset) return Theme::kWarning;
                if (e.resource_type == Assets::ImportResourceType::AudioStream) return Theme::kNodeAudio;
                if (e.resource_type == Assets::ImportResourceType::VideoStream) return IM_COL32(150, 190, 255, 255);
                return Theme::kText;
            }
        } // namespace

        void FileSystemImportDock::initialize(Engine *engine, AssetPipelineBridge *asset_bridge)
        {
            engine_ = engine;
            bridge_ = asset_bridge;
            current_dir_ = "res://";
            cached_dir_.clear();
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

            // listAssets() copies all import metadata, including per-frame JSON.
            // Keep only the lightweight rows; never retain pointers into the index.
            const auto revision = bridge_->pipeline()->indexRevision();
            if (revision != cached_revision_ || cached_dir_ != current_dir_ || cached_filter_ != search_filter_)
            {
                entries_ = bridge_->listDirectory(current_dir_, search_filter_);
                cached_revision_ = revision;
                cached_dir_ = current_dir_;
                cached_filter_ = search_filter_;
            }
            ImDrawList *dl = ImGui::GetWindowDrawList();
            ImGuiListClipper clipper;
            clipper.Begin(int(entries_.size()));
            while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const auto &entry = entries_[i];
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
                        else if (entry.name.size() >= 12 && entry.name.substr(entry.name.size() - 12) == ".prefab.json")
                        {
                            if (onInstantiatePrefabRequested) onInstantiatePrefabRequested(entry.physical_path);
                        }
                        else if (entry.name.size() >= 9 && entry.name.substr(entry.name.size() - 9) == ".vfx.json")
                        {
                            if (onInstantiateVfxRequested) onInstantiateVfxRequested(entry.physical_path);
                        }
                        else if (entry.name.size() >= 15 && entry.name.substr(entry.name.size() - 15) == ".animgraph.json")
                        {
                            if (onApplyAnimGraphRequested) onApplyAnimGraphRequested(entry.physical_path);
                        }
                        else if (entry.name.size() >= 8 && entry.name.substr(entry.name.size() - 8) == ".bt.json")
                        {
                            if (onApplyBehaviorTreeRequested) onApplyBehaviorTreeRequested(entry.physical_path);
                        }
                        else if (entry.resource_type == Assets::ImportResourceType::AudioBusLayout ||
                                 (entry.name.size() >= 9 && entry.name.substr(entry.name.size() - 9) == ".bus.json"))
                        {
                            if (onLoadBusLayoutRequested) onLoadBusLayoutRequested(entry.physical_path);
                        }
                        else if (entry.resource_type == Assets::ImportResourceType::AssetPackage ||
                                 (entry.name.size() >= 5 && entry.name.substr(entry.name.size() - 5) == ".gpkg"))
                        {
                            if (onImportGpkgRequested) onImportGpkgRequested(entry.physical_path);
                        }
                        else if (entry.resource_type == Assets::ImportResourceType::GaussianSplat)
                        {
                            if (onInstantiateSplatRequested) onInstantiateSplatRequested(entry.physical_path);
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
            if (!rec->last_error.empty()) ImGui::TextWrapped("%s", rec->last_error.c_str());
            if (rec->import_type == Assets::ImportResourceType::SpriteSequence &&
                rec->state == Assets::ImportState::UpToDate && rec->metadata.contains("frame_count"))
                ImGui::TextDisabled("%u frames | %.2f FPS%s", rec->metadata.value("frame_count", 0u),
                                    rec->metadata.value("fps", 12.0),
                                    rec->metadata.contains("durations") ? " | Variable timing" : "");
            if (rec->import_type == Assets::ImportResourceType::VideoStream && rec->metadata.is_object())
            {
                const auto &info = rec->metadata;
                if (info.value("decoded_probe", false))
                    ImGui::TextDisabled("%dx%d | %.2f FPS | %.2fs | %s / %s", info.value("width", 0),
                        info.value("height", 0), info.value("fps", 0.), info.value("duration_sec", 0.),
                        info.value("video_codec", "").c_str(), info.value("audio_codec", "").c_str());
                else if (info.contains("probe_note"))
                    ImGui::TextWrapped("Video probe: %s", info.value("probe_note", "").c_str());
                ImGui::TextDisabled("Video Player > Apply Import Defaults");
            }
            if (rec->import_type == Assets::ImportResourceType::AudioStream)
            {
                if (rec->metadata.empty())
                {
                    engine_->assets().reimport(rec->virtual_path);
                    rec = engine_->assets().findAsset(selected_vpath_);
                }
                if (rec && rec->metadata.is_object() && !rec->metadata.empty())
                {
                    ImGui::TextDisabled("%s | %u Hz | %u ch | %.2fs | RMS %.1f dB",
                                        rec->metadata.value("source_format", "Audio").c_str(),
                                        rec->metadata.value("sample_rate", 48000u),
                                        rec->metadata.value("channels", 2u),
                                        rec->metadata.value("duration_sec", 0.0),
                                        rec->metadata.value("rms_db", -80.0));
                    if (rec->metadata.contains("waveform_peaks") && rec->metadata["waveform_peaks"].is_array())
                    {
                        std::vector<float> peaks;
                        peaks.reserve(rec->metadata["waveform_peaks"].size());
                        for (const auto &v : rec->metadata["waveform_peaks"])
                            if (v.is_number()) peaks.push_back(v.get<float>());
                        if (!peaks.empty())
                        {
                            ImGui::PlotHistogram("##audio_wave", peaks.data(), static_cast<int>(peaks.size()), 0,
                                                 "Waveform Envelope", 0.0f, 1.0f, ImVec2(-1.0f, 56.0f));
                        }
                    }
                }
                if (rec && engine_->hasAudio())
                {
                    auto &as = engine_->audio();
                    const bool playing = (preview_audio_voice_ != Audio::kInvalidVoiceId &&
                                          as.isPlaying(preview_audio_voice_) &&
                                          preview_audio_vpath_ == rec->virtual_path);
                    if (ImGui::SmallButton(playing ? "Stop Audition" : "Play Audio Preview"))
                    {
                        if (preview_audio_voice_ != Audio::kInvalidVoiceId)
                        {
                            as.stop(preview_audio_voice_);
                            preview_audio_voice_ = Audio::kInvalidVoiceId;
                            preview_audio_vpath_.clear();
                        }
                        if (!playing)
                        {
                            as.setPreviewMonitor(true);
                            std::string err;
                            if (auto st = as.loadStream(rec->source_path, true, &err))
                            {
                                Audio::VoiceParams vp;
                                vp.bus = "Master";
                                vp.loop = st->defaultLoop();
                                preview_audio_voice_ = as.play(st, vp);
                                preview_audio_vpath_ = rec->virtual_path;
                                if (onLog) onLog("Auditioning audio asset: " + rec->virtual_path);
                            }
                            else if (onLog)
                            {
                                onLog("Audio preview failed: " + err);
                            }
                        }
                    }
                }
            }
            ImGui::Separator();

            const auto compat_types = Assets::compatibleImportTypesForPath(rec->virtual_path);
            if (!compat_types.empty())
            {
                if (ImGui::BeginCombo("Import As", Assets::importResourceTypeDisplayName(import_type_)))
                {
                    for (auto t : compat_types)
                    {
                        const bool sel = (t == import_type_);
                        if (ImGui::Selectable(Assets::importResourceTypeDisplayName(t), sel) && !sel)
                        {
                            import_type_ = t;
                            import_params_ = engine_->assets().getDefaultImportParams(t);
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
                    const int cur = std::clamp(import_params_.value(spec.key, spec.default_value.get<int>()),
                                               0, static_cast<int>(spec.enum_options.size()) - 1);
                    if (ImGui::BeginCombo(spec.label.c_str(), spec.enum_options[cur].c_str()))
                    {
                        for (int i = 0; i < static_cast<int>(spec.enum_options.size()); ++i)
                            if (ImGui::Selectable(spec.enum_options[i].c_str(), i == cur))
                                import_params_[spec.key] = i;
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
                const bool ok = (import_type_ == rec->import_type ||
                                 engine_->assets().setAssetImportType(selected_vpath_, import_type_, false, false)) &&
                                engine_->assets().setImportParams(selected_vpath_, import_params_, true);
                if (onLog) onLog((ok ? "Reimported " : "Reimport failed: ") + selected_vpath_);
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

            const uint64_t rev = engine_->assets().indexRevision();
            if (closure_cached_vpath_ != selected_vpath_ || closure_cached_rev_ != rev)
            {
                cached_closure_ = engine_->assets().computeDependencyClosure({selected_vpath_});
                cached_reverse_deps_ = engine_->assets().computeReverseDependents(selected_vpath_);
                closure_cached_vpath_ = selected_vpath_;
                closure_cached_rev_ = rev;
            }

            ImGui::Separator();
            if (ImGui::CollapsingHeader("Dependency Closure & Impact", ImGuiTreeNodeFlags_DefaultOpen))
            {
                ImGui::Text("Transitive Closure: %zu assets  |  Edges: %zu",
                            cached_closure_.nodes.size(), cached_closure_.edges.size());
                ImGui::TextDisabled("Disk: %s  |  Est. CPU: %s  |  Est. GPU: %s",
                                    Assets::formatBytes(cached_closure_.total_disk_bytes).c_str(),
                                    Assets::formatBytes(cached_closure_.total_estimated_cpu_bytes).c_str(),
                                    Assets::formatBytes(cached_closure_.total_estimated_gpu_bytes).c_str());
                if (!cached_closure_.missing.empty())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.38f, 0.38f, 1.0f),
                                       "Missing References (%zu):", cached_closure_.missing.size());
                    for (const auto &m : cached_closure_.missing)
                        ImGui::BulletText("[%s] %s (from %s)", m.role.c_str(), m.raw_ref.c_str(), m.from_path.c_str());
                }
                if (!cached_closure_.cycles.empty())
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.25f, 1.0f),
                                       "Cycles Detected (%zu):", cached_closure_.cycles.size());
                    for (const auto &cyc : cached_closure_.cycles)
                    {
                        std::string chain;
                        for (size_t i = 0; i < cyc.size(); ++i)
                            chain += (i ? " -> " : "") + cyc[i];
                        ImGui::BulletText("%s", chain.c_str());
                    }
                }
                if (cached_closure_.nodes.size() > 1 && ImGui::TreeNode("Closure Nodes"))
                {
                    for (const auto &n : cached_closure_.nodes)
                        ImGui::BulletText("[d=%u] %s (%s)", n.depth, n.virtual_path.c_str(),
                                          Assets::formatBytes(n.disk_bytes).c_str());
                    ImGui::TreePop();
                }
                ImGui::TextDisabled("Used By (Reverse Impact): %zu asset(s)", cached_reverse_deps_.size());
                if (!cached_reverse_deps_.empty() && ImGui::TreeNode("Referencing Assets"))
                {
                    for (const auto &parent : cached_reverse_deps_)
                        ImGui::BulletText("%s", parent.c_str());
                    ImGui::TreePop();
                }
            }

            ImGui::End();
        }

    } // namespace Editor
} // namespace Genesis
