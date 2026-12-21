/*
 * Genesis Render Editor - Godot 4 Modern Dark Theme & Crisp Vector Iconography
 */
#include "editor/ui/editor_theme.hpp"

#include <cmath>

namespace Genesis
{
    namespace Editor
    {
        namespace Theme
        {
            void applyGodotModernTheme()
            {
                ImGuiStyle &s = ImGui::GetStyle();
                ImGui::StyleColorsDark(&s);

                s.WindowPadding     = ImVec2(8.0f, 8.0f);
                s.FramePadding      = ImVec2(6.0f, 4.0f);
                s.CellPadding       = ImVec2(5.0f, 3.0f);
                s.ItemSpacing       = ImVec2(6.0f, 5.0f);
                s.ItemInnerSpacing  = ImVec2(5.0f, 4.0f);
                s.IndentSpacing     = 15.0f;
                s.ScrollbarSize     = 11.0f;
                s.GrabMinSize       = 9.0f;

                s.WindowBorderSize  = 1.0f;
                s.ChildBorderSize   = 1.0f;
                s.PopupBorderSize   = 1.0f;
                s.FrameBorderSize   = 1.0f;
                s.TabBorderSize     = 0.0f;

                s.WindowRounding    = 4.0f;
                s.ChildRounding     = 3.0f;
                s.FrameRounding     = 3.0f;
                s.PopupRounding     = 4.0f;
                s.ScrollbarRounding = 5.0f;
                s.GrabRounding      = 3.0f;
                s.TabRounding       = 3.0f;

                ImVec4 *c = s.Colors;
                c[ImGuiCol_Text]                  = vec4(kText);
                c[ImGuiCol_TextDisabled]          = vec4(kTextDisabled);
                c[ImGuiCol_WindowBg]              = vec4(kBgPanel);
                c[ImGuiCol_ChildBg]               = vec4(kBgBase);
                c[ImGuiCol_PopupBg]               = ImVec4(0.14f, 0.16f, 0.20f, 0.98f);
                c[ImGuiCol_Border]                = vec4(kBorder);
                c[ImGuiCol_BorderShadow]          = ImVec4(0, 0, 0, 0);
                c[ImGuiCol_FrameBg]               = vec4(kBgDarkest);
                c[ImGuiCol_FrameBgHovered]        = vec4(kBgElevated);
                c[ImGuiCol_FrameBgActive]         = ImVec4(0.20f, 0.28f, 0.38f, 1.0f);
                c[ImGuiCol_TitleBg]               = vec4(kBgDarkest);
                c[ImGuiCol_TitleBgActive]         = vec4(kBgBase);
                c[ImGuiCol_TitleBgCollapsed]      = vec4(kBgDarkest);
                c[ImGuiCol_MenuBarBg]             = vec4(kBgDarkest);
                c[ImGuiCol_ScrollbarBg]           = vec4(kBgDarkest);
                c[ImGuiCol_ScrollbarGrab]         = ImVec4(0.28f, 0.32f, 0.38f, 1.0f);
                c[ImGuiCol_ScrollbarGrabHovered]  = ImVec4(0.36f, 0.41f, 0.49f, 1.0f);
                c[ImGuiCol_ScrollbarGrabActive]   = vec4(kAccent);
                c[ImGuiCol_CheckMark]             = vec4(kAccentBright);
                c[ImGuiCol_SliderGrab]            = vec4(kAccent);
                c[ImGuiCol_SliderGrabActive]      = vec4(kAccentBright);
                c[ImGuiCol_Button]                = vec4(kBgElevated);
                c[ImGuiCol_ButtonHovered]         = ImVec4(0.25f, 0.34f, 0.45f, 1.0f);
                c[ImGuiCol_ButtonActive]          = vec4(kAccent);
                c[ImGuiCol_Header]                = ImVec4(0.22f, 0.28f, 0.36f, 0.90f);
                c[ImGuiCol_HeaderHovered]         = ImVec4(0.26f, 0.36f, 0.48f, 0.95f);
                c[ImGuiCol_HeaderActive]          = vec4(kAccent);
                c[ImGuiCol_Separator]             = vec4(kBorder);
                c[ImGuiCol_SeparatorHovered]      = vec4(kAccent);
                c[ImGuiCol_SeparatorActive]       = vec4(kAccentBright);
                c[ImGuiCol_ResizeGrip]            = ImVec4(0.28f, 0.55f, 0.75f, 0.25f);
                c[ImGuiCol_ResizeGripHovered]     = vec4(kAccent);
                c[ImGuiCol_ResizeGripActive]      = vec4(kAccentBright);
                c[ImGuiCol_Tab]                   = vec4(kBgDarkest);
                c[ImGuiCol_TabHovered]            = ImVec4(0.24f, 0.34f, 0.46f, 1.0f);
                c[ImGuiCol_TabActive]             = vec4(kBgPanel);
                c[ImGuiCol_TabUnfocused]          = vec4(kBgDarkest);
                c[ImGuiCol_TabUnfocusedActive]    = vec4(kBgBase);
                c[ImGuiCol_DockingPreview]        = ImVec4(0.28f, 0.55f, 0.75f, 0.65f);
                c[ImGuiCol_DockingEmptyBg]        = vec4(kBgViewport);
                c[ImGuiCol_TableHeaderBg]         = vec4(kBgDarkest);
                c[ImGuiCol_TableBorderStrong]     = vec4(kBorder);
                c[ImGuiCol_TableBorderLight]      = vec4(kBorderSubtle);
                c[ImGuiCol_TextSelectedBg]        = vec4(kSelection);
                c[ImGuiCol_DragDropTarget]        = vec4(kAccentBright);
            }

            EditorIcon iconForNodeKind(EditorNodeKind kind)
            {
                switch (kind)
                {
                case EditorNodeKind::Node3D: return EditorIcon::Node3D;
                case EditorNodeKind::MeshInstance3D: return EditorIcon::Mesh;
                case EditorNodeKind::Camera2D:
                case EditorNodeKind::Camera3D: return EditorIcon::Camera;
                case EditorNodeKind::Physics2D: return EditorIcon::Physics;
                case EditorNodeKind::TileMap: return EditorIcon::Sprite2D;
                case EditorNodeKind::UILayout: return EditorIcon::Node2D;
                case EditorNodeKind::UIWidget: return EditorIcon::Label;
                case EditorNodeKind::DirectionalLight3D: return EditorIcon::LightDir;
                case EditorNodeKind::OmniLight3D: return EditorIcon::LightOmni;
                case EditorNodeKind::SpotLight3D: return EditorIcon::LightSpot;
                case EditorNodeKind::ParticleEmitter3D: return EditorIcon::Particles;
                case EditorNodeKind::TrailRenderer3D: return EditorIcon::Particles;
                case EditorNodeKind::Label3D: return EditorIcon::Label;
                case EditorNodeKind::WorldEnvironment: return EditorIcon::Environment;
                case EditorNodeKind::RigidBody3D: return EditorIcon::Physics;
                case EditorNodeKind::AudioStreamPlayer3D:
                case EditorNodeKind::AudioListener3D:
                case EditorNodeKind::AudioStreamPlayer2D: return EditorIcon::Audio;
                case EditorNodeKind::Node2D: return EditorIcon::Node2D;
                case EditorNodeKind::Sprite2D: return EditorIcon::Sprite2D;
                case EditorNodeKind::ColorRect2D: return EditorIcon::ColorRect;
                case EditorNodeKind::Label2D: return EditorIcon::Label;
                default: return EditorIcon::Node3D;
                }
            }

            ImU32 colorForNodeKind(EditorNodeKind kind)
            {
                if (kind == EditorNodeKind::ParticleEmitter3D || kind == EditorNodeKind::TrailRenderer3D)
                    return kNodeVfx;
                if (kind == EditorNodeKind::AudioStreamPlayer3D ||
                    kind == EditorNodeKind::AudioListener3D ||
                    kind == EditorNodeKind::AudioStreamPlayer2D)
                    return kNodeAudio;
                if (isNodeKind2D(kind)) return kNode2D;
                return kNode3D;
            }

            void drawIcon(ImDrawList *dl, EditorIcon icon, ImVec2 c, float size, ImU32 col)
            {
                if (!dl) return;
                const float r = size * 0.44f;
                const float lw = std::max(1.25f, size * 0.105f);

                switch (icon)
                {
                case EditorIcon::Node3D:
                    dl->AddCircle(c, r * 0.85f, col, 16, lw);
                    dl->AddCircleFilled(c, r * 0.25f, col, 10);
                    break;
                case EditorIcon::Node2D:
                    dl->AddRect(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f), ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), col, 2.0f, 0, lw);
                    dl->AddCircleFilled(c, r * 0.22f, col, 8);
                    break;
                case EditorIcon::Mesh:
                {
                    const ImVec2 top(c.x, c.y - r);
                    const ImVec2 l(c.x - r * 0.88f, c.y - r * 0.25f);
                    const ImVec2 rt(c.x + r * 0.88f, c.y - r * 0.25f);
                    const ImVec2 bl(c.x - r * 0.88f, c.y + r * 0.55f);
                    const ImVec2 br(c.x + r * 0.88f, c.y + r * 0.55f);
                    const ImVec2 bot(c.x, c.y + r);
                    dl->AddLine(top, l, col, lw); dl->AddLine(top, rt, col, lw);
                    dl->AddLine(l, c, col, lw);   dl->AddLine(rt, c, col, lw);
                    dl->AddLine(l, bl, col, lw);  dl->AddLine(rt, br, col, lw);
                    dl->AddLine(bl, bot, col, lw); dl->AddLine(br, bot, col, lw);
                    dl->AddLine(c, bot, col, lw);
                    break;
                }
                case EditorIcon::Camera:
                    dl->AddRectFilled(ImVec2(c.x - r * 0.9f, c.y - r * 0.55f), ImVec2(c.x + r * 0.35f, c.y + r * 0.55f), col, 2.0f);
                    dl->AddTriangleFilled(ImVec2(c.x + r * 0.35f, c.y), ImVec2(c.x + r * 0.95f, c.y - r * 0.48f),
                                          ImVec2(c.x + r * 0.95f, c.y + r * 0.48f), col);
                    break;
                case EditorIcon::LightDir:
                case EditorIcon::LightOmni:
                    dl->AddCircleFilled(c, r * 0.42f, col, 12);
                    for (int i = 0; i < 8; ++i)
                    {
                        const float a = (float)i * 0.78539816f;
                        dl->AddLine(ImVec2(c.x + std::cos(a) * r * 0.62f, c.y + std::sin(a) * r * 0.62f),
                                    ImVec2(c.x + std::cos(a) * r * 0.98f, c.y + std::sin(a) * r * 0.98f), col, lw);
                    }
                    break;
                case EditorIcon::LightSpot:
                    dl->AddTriangle(ImVec2(c.x, c.y - r * 0.85f), ImVec2(c.x - r * 0.85f, c.y + r * 0.75f),
                                    ImVec2(c.x + r * 0.85f, c.y + r * 0.75f), col, lw);
                    break;
                case EditorIcon::Particles:
                case EditorIcon::Sparkles:
                    dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.45f), r * 0.25f, col, 10);
                    dl->AddCircleFilled(ImVec2(c.x - r * 0.55f, c.y + r * 0.35f), r * 0.22f, col, 10);
                    dl->AddCircleFilled(ImVec2(c.x + r * 0.55f, c.y + r * 0.25f), r * 0.19f, col, 10);
                    dl->AddLine(ImVec2(c.x, c.y - r * 0.95f), ImVec2(c.x, c.y + r * 0.15f), col, lw);
                    dl->AddLine(ImVec2(c.x - r * 0.55f, c.y - r * 0.4f), ImVec2(c.x + r * 0.55f, c.y - r * 0.4f), col, lw);
                    break;
                case EditorIcon::Label:
                    dl->AddLine(ImVec2(c.x - r * 0.7f, c.y - r * 0.65f), ImVec2(c.x + r * 0.7f, c.y - r * 0.65f), col, lw * 1.25f);
                    dl->AddLine(ImVec2(c.x, c.y - r * 0.65f), ImVec2(c.x, c.y + r * 0.75f), col, lw * 1.25f);
                    break;
                case EditorIcon::Environment:
                    dl->AddCircle(c, r * 0.85f, col, 18, lw);
                    dl->AddLine(ImVec2(c.x - r * 0.85f, c.y), ImVec2(c.x + r * 0.85f, c.y), col, lw);
                    dl->AddBezierCubic(ImVec2(c.x, c.y - r * 0.85f), ImVec2(c.x + r * 0.45f, c.y - r * 0.3f),
                                       ImVec2(c.x + r * 0.45f, c.y + r * 0.3f), ImVec2(c.x, c.y + r * 0.85f), col, lw);
                    break;
                case EditorIcon::Physics:
                    dl->AddRect(ImVec2(c.x - r * 0.7f, c.y - r * 0.7f), ImVec2(c.x + r * 0.7f, c.y + r * 0.7f), col, 2.0f, 0, lw);
                    dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.45f), col, lw);
                    break;
                case EditorIcon::Audio:
                    dl->AddTriangleFilled(ImVec2(c.x - r * 0.75f, c.y), ImVec2(c.x - r * 0.1f, c.y - r * 0.65f),
                                          ImVec2(c.x - r * 0.1f, c.y + r * 0.65f), col);
                    dl->AddBezierQuadratic(ImVec2(c.x + r * 0.25f, c.y - r * 0.45f), ImVec2(c.x + r * 0.65f, c.y),
                                           ImVec2(c.x + r * 0.25f, c.y + r * 0.45f), col, lw);
                    break;
                case EditorIcon::Sprite2D:
                case EditorIcon::TextureFile:
                    dl->AddRect(ImVec2(c.x - r * 0.85f, c.y - r * 0.75f), ImVec2(c.x + r * 0.85f, c.y + r * 0.75f), col, 2.0f, 0, lw);
                    dl->AddTriangleFilled(ImVec2(c.x - r * 0.65f, c.y + r * 0.55f), ImVec2(c.x - r * 0.1f, c.y - r * 0.15f),
                                          ImVec2(c.x + r * 0.55f, c.y + r * 0.55f), col);
                    break;
                case EditorIcon::ColorRect:
                    dl->AddRectFilled(ImVec2(c.x - r * 0.78f, c.y - r * 0.62f), ImVec2(c.x + r * 0.78f, c.y + r * 0.62f), col, 2.0f);
                    break;
                case EditorIcon::Folder:
                    dl->AddRectFilled(ImVec2(c.x - r * 0.9f, c.y - r * 0.68f), ImVec2(c.x - r * 0.1f, c.y - r * 0.35f), col, 1.5f);
                    dl->AddRectFilled(ImVec2(c.x - r * 0.9f, c.y - r * 0.42f), ImVec2(c.x + r * 0.9f, c.y + r * 0.72f), col, 2.0f);
                    break;
                case EditorIcon::SceneFile:
                    dl->AddCircle(c, r * 0.8f, col, 6, lw * 1.2f);
                    dl->AddTriangleFilled(ImVec2(c.x - r * 0.22f, c.y - r * 0.36f), ImVec2(c.x - r * 0.22f, c.y + r * 0.36f),
                                          ImVec2(c.x + r * 0.38f, c.y), col);
                    break;
                case EditorIcon::PackageFile:
                    dl->AddRect(ImVec2(c.x - r * 0.82f, c.y - r * 0.72f), ImVec2(c.x + r * 0.82f, c.y + r * 0.78f), col, 2.0f, 0, lw);
                    dl->AddLine(ImVec2(c.x - r * 0.82f, c.y - r * 0.15f), ImVec2(c.x + r * 0.82f, c.y - r * 0.15f), col, lw);
                    dl->AddLine(ImVec2(c.x, c.y - r * 0.72f), ImVec2(c.x, c.y + r * 0.25f), col, lw);
                    break;
                case EditorIcon::ScriptFile:
                case EditorIcon::File:
                    dl->AddRect(ImVec2(c.x - r * 0.68f, c.y - r * 0.85f), ImVec2(c.x + r * 0.68f, c.y + r * 0.85f), col, 1.5f, 0, lw);
                    dl->AddLine(ImVec2(c.x - r * 0.38f, c.y - r * 0.25f), ImVec2(c.x + r * 0.38f, c.y - r * 0.25f), col, lw);
                    dl->AddLine(ImVec2(c.x - r * 0.38f, c.y + r * 0.2f), ImVec2(c.x + r * 0.25f, c.y + r * 0.2f), col, lw);
                    break;
                case EditorIcon::EyeOpen:
                    dl->AddBezierQuadratic(ImVec2(c.x - r * 0.9f, c.y), ImVec2(c.x, c.y - r * 0.72f), ImVec2(c.x + r * 0.9f, c.y), col, lw);
                    dl->AddBezierQuadratic(ImVec2(c.x - r * 0.9f, c.y), ImVec2(c.x, c.y + r * 0.72f), ImVec2(c.x + r * 0.9f, c.y), col, lw);
                    dl->AddCircleFilled(c, r * 0.26f, col, 10);
                    break;
                case EditorIcon::EyeClosed:
                    dl->AddLine(ImVec2(c.x - r * 0.8f, c.y), ImVec2(c.x + r * 0.8f, c.y), col, lw);
                    dl->AddLine(ImVec2(c.x - r * 0.65f, c.y - r * 0.55f), ImVec2(c.x + r * 0.65f, c.y + r * 0.55f), col, lw);
                    break;
                case EditorIcon::LockOpen:
                    dl->AddRect(ImVec2(c.x - r * 0.62f, c.y - r * 0.05f), ImVec2(c.x + r * 0.62f, c.y + r * 0.8f), col, 1.5f, 0, lw);
                    dl->AddBezierQuadratic(ImVec2(c.x - r * 0.38f, c.y - r * 0.05f), ImVec2(c.x - r * 0.38f, c.y - r * 0.85f),
                                           ImVec2(c.x + r * 0.25f, c.y - r * 0.65f), col, lw);
                    break;
                case EditorIcon::LockClosed:
                    dl->AddRectFilled(ImVec2(c.x - r * 0.62f, c.y - r * 0.05f), ImVec2(c.x + r * 0.62f, c.y + r * 0.8f), col, 1.5f);
                    dl->AddBezierQuadratic(ImVec2(c.x - r * 0.38f, c.y - r * 0.05f), ImVec2(c.x, c.y - r * 0.9f),
                                           ImVec2(c.x + r * 0.38f, c.y - r * 0.05f), col, lw);
                    break;
                case EditorIcon::Plus:
                    dl->AddLine(ImVec2(c.x - r * 0.72f, c.y), ImVec2(c.x + r * 0.72f, c.y), col, lw * 1.25f);
                    dl->AddLine(ImVec2(c.x, c.y - r * 0.72f), ImVec2(c.x, c.y + r * 0.72f), col, lw * 1.25f);
                    break;
                case EditorIcon::CloseX:
                case EditorIcon::Trash:
                    dl->AddLine(ImVec2(c.x - r * 0.6f, c.y - r * 0.6f), ImVec2(c.x + r * 0.6f, c.y + r * 0.6f), col, lw * 1.2f);
                    dl->AddLine(ImVec2(c.x + r * 0.6f, c.y - r * 0.6f), ImVec2(c.x - r * 0.6f, c.y + r * 0.6f), col, lw * 1.2f);
                    break;
                case EditorIcon::Undo:
                    dl->AddBezierQuadratic(ImVec2(c.x + r * 0.7f, c.y + r * 0.45f), ImVec2(c.x + r * 0.6f, c.y - r * 0.65f),
                                           ImVec2(c.x - r * 0.65f, c.y - r * 0.25f), col, lw * 1.2f);
                    dl->AddTriangleFilled(ImVec2(c.x - r * 0.82f, c.y - r * 0.25f), ImVec2(c.x - r * 0.25f, c.y - r * 0.68f),
                                          ImVec2(c.x - r * 0.25f, c.y + r * 0.18f), col);
                    break;
                case EditorIcon::Redo:
                    dl->AddBezierQuadratic(ImVec2(c.x - r * 0.7f, c.y + r * 0.45f), ImVec2(c.x - r * 0.6f, c.y - r * 0.65f),
                                           ImVec2(c.x + r * 0.65f, c.y - r * 0.25f), col, lw * 1.2f);
                    dl->AddTriangleFilled(ImVec2(c.x + r * 0.82f, c.y - r * 0.25f), ImVec2(c.x + r * 0.25f, c.y - r * 0.68f),
                                          ImVec2(c.x + r * 0.25f, c.y + r * 0.18f), col);
                    break;
                case EditorIcon::Play:
                    dl->AddTriangleFilled(ImVec2(c.x - r * 0.52f, c.y - r * 0.72f), ImVec2(c.x - r * 0.52f, c.y + r * 0.72f),
                                          ImVec2(c.x + r * 0.72f, c.y), col);
                    break;
                case EditorIcon::Pause:
                    dl->AddRectFilled(ImVec2(c.x - r * 0.62f, c.y - r * 0.68f), ImVec2(c.x - r * 0.16f, c.y + r * 0.68f), col, 1.0f);
                    dl->AddRectFilled(ImVec2(c.x + r * 0.16f, c.y - r * 0.68f), ImVec2(c.x + r * 0.62f, c.y + r * 0.68f), col, 1.0f);
                    break;
                case EditorIcon::Stop:
                    dl->AddRectFilled(ImVec2(c.x - r * 0.62f, c.y - r * 0.62f), ImVec2(c.x + r * 0.62f, c.y + r * 0.62f), col, 1.5f);
                    break;
                case EditorIcon::Restart:
                    dl->AddCircle(c, r * 0.68f, col, 16, lw * 1.15f);
                    dl->AddTriangleFilled(ImVec2(c.x + r * 0.68f, c.y - r * 0.42f), ImVec2(c.x + r * 0.28f, c.y - r * 0.12f),
                                          ImVec2(c.x + r * 0.92f, c.y + r * 0.08f), col);
                    break;
                case EditorIcon::ToolSelect:
                    dl->AddTriangleFilled(ImVec2(c.x - r * 0.55f, c.y - r * 0.8f), ImVec2(c.x - r * 0.55f, c.y + r * 0.68f),
                                          ImVec2(c.x + r * 0.62f, c.y + r * 0.12f), col);
                    break;
                case EditorIcon::ToolMove:
                    dl->AddLine(ImVec2(c.x - r * 0.85f, c.y), ImVec2(c.x + r * 0.85f, c.y), col, lw);
                    dl->AddLine(ImVec2(c.x, c.y - r * 0.85f), ImVec2(c.x, c.y + r * 0.85f), col, lw);
                    break;
                case EditorIcon::ToolRotate:
                    dl->AddCircle(c, r * 0.72f, col, 18, lw * 1.15f);
                    dl->AddCircleFilled(c, r * 0.18f, col, 8);
                    break;
                case EditorIcon::ToolScale:
                    dl->AddLine(ImVec2(c.x - r * 0.7f, c.y + r * 0.7f), ImVec2(c.x + r * 0.55f, c.y - r * 0.55f), col, lw);
                    dl->AddRectFilled(ImVec2(c.x + r * 0.32f, c.y - r * 0.82f), ImVec2(c.x + r * 0.82f, c.y - r * 0.32f), col);
                    break;
                case EditorIcon::Snap:
                    dl->AddBezierQuadratic(ImVec2(c.x - r * 0.65f, c.y - r * 0.6f), ImVec2(c.x, c.y + r * 1.05f),
                                           ImVec2(c.x + r * 0.65f, c.y - r * 0.6f), col, lw * 1.2f);
                    break;
                case EditorIcon::Grid:
                    for (int i = -1; i <= 1; ++i)
                    {
                        const float o = (float)i * r * 0.55f;
                        dl->AddLine(ImVec2(c.x - r * 0.8f, c.y + o), ImVec2(c.x + r * 0.8f, c.y + o), col, lw * 0.85f);
                        dl->AddLine(ImVec2(c.x + o, c.y - r * 0.8f), ImVec2(c.x + o, c.y + r * 0.8f), col, lw * 0.85f);
                    }
                    break;
                case EditorIcon::Gizmo:
                    dl->AddLine(c, ImVec2(c.x + r * 0.85f, c.y), kAxisX, lw * 1.2f);
                    dl->AddLine(c, ImVec2(c.x, c.y - r * 0.85f), kAxisY, lw * 1.2f);
                    dl->AddLine(c, ImVec2(c.x - r * 0.58f, c.y + r * 0.58f), kAxisZ, lw * 1.2f);
                    break;
                }
            }

            bool iconToolbarButton(const char *id, EditorIcon icon, bool active,
                                   const char *tooltip, float btn_size, ImU32 icon_tint)
            {
                const ImVec2 pos = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::InvisibleButton(id, ImVec2(btn_size, btn_size));
                const bool hovered = ImGui::IsItemHovered();
                ImDrawList *dl = ImGui::GetWindowDrawList();
                if (active)
                {
                    dl->AddRectFilled(pos, ImVec2(pos.x + btn_size, pos.y + btn_size), kAccentDim, 3.0f);
                    dl->AddRect(pos, ImVec2(pos.x + btn_size, pos.y + btn_size), kAccentBright, 3.0f);
                }
                else if (hovered)
                {
                    dl->AddRectFilled(pos, ImVec2(pos.x + btn_size, pos.y + btn_size), kHover, 3.0f);
                }
                const ImU32 fg = icon_tint != 0 ? icon_tint : (active ? kTextBright : (hovered ? kText : kTextDim));
                drawIcon(dl, icon, ImVec2(pos.x + btn_size * 0.5f, pos.y + btn_size * 0.5f), btn_size * 0.62f, fg);
                if (hovered && tooltip && tooltip[0])
                    ImGui::SetTooltip("%s", tooltip);
                return clicked;
            }

        } // namespace Theme
    } // namespace Editor
} // namespace Genesis
