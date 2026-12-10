/*
 * Genesis Render Editor - Godot 4 Modern Dark Theme & Crisp Vector Iconography
 */
#ifndef __GENESIS_EDITOR_UI_THEME_HPP__
#define __GENESIS_EDITOR_UI_THEME_HPP__

#include "editor/core/editor_meta.hpp"
#include "imgui.h"

namespace Genesis
{
    namespace Editor
    {
        enum class EditorIcon : uint32_t
        {
            Node3D = 0,
            Mesh,
            Camera,
            LightDir,
            LightOmni,
            LightSpot,
            Particles,
            Label,
            Environment,
            Physics,
            Audio,
            Node2D,
            Sprite2D,
            ColorRect,
            Folder,
            File,
            SceneFile,
            TextureFile,
            ScriptFile,
            PackageFile,
            EyeOpen,
            EyeClosed,
            LockOpen,
            LockClosed,
            Plus,
            CloseX,
            Trash,
            Undo,
            Redo,
            Play,
            Pause,
            Stop,
            Restart,
            ToolSelect,
            ToolMove,
            ToolRotate,
            ToolScale,
            Snap,
            Grid,
            Gizmo,
            Sparkles
        };

        namespace Theme
        {
            // Godot 4 Modern Slate & Azure palette
            constexpr ImU32 kBgDarkest     = IM_COL32(23, 26, 31, 255);
            constexpr ImU32 kBgBase        = IM_COL32(31, 35, 42, 255);
            constexpr ImU32 kBgPanel       = IM_COL32(37, 42, 50, 255);
            constexpr ImU32 kBgElevated    = IM_COL32(46, 52, 62, 255);
            constexpr ImU32 kBgViewport    = IM_COL32(26, 30, 37, 255);
            constexpr ImU32 kBorder        = IM_COL32(58, 65, 78, 255);
            constexpr ImU32 kBorderSubtle  = IM_COL32(46, 52, 63, 255);

            constexpr ImU32 kAccent        = IM_COL32(71, 140, 191, 255); // Godot signature blue
            constexpr ImU32 kAccentBright  = IM_COL32(104, 176, 232, 255);
            constexpr ImU32 kAccentDim     = IM_COL32(52, 102, 142, 190);
            constexpr ImU32 kSelection     = IM_COL32(66, 130, 186, 135);
            constexpr ImU32 kHover         = IM_COL32(255, 255, 255, 22);

            constexpr ImU32 kText          = IM_COL32(224, 229, 236, 255);
            constexpr ImU32 kTextBright    = IM_COL32(248, 250, 252, 255);
            constexpr ImU32 kTextDim       = IM_COL32(146, 155, 170, 255);
            constexpr ImU32 kTextDisabled  = IM_COL32(98, 106, 120, 255);

            // Godot Node Category tints (3D spatial coral, 2D canvasviolet/blue, VFX gold, Green UI)
            constexpr ImU32 kNode3D        = IM_COL32(252, 127, 121, 255);
            constexpr ImU32 kNode2D        = IM_COL32(141, 165, 243, 255);
            constexpr ImU32 kNodeVfx       = IM_COL32(255, 196, 88, 255);
            constexpr ImU32 kNodeAudio     = IM_COL32(98, 218, 166, 255);
            constexpr ImU32 kSuccess       = IM_COL32(102, 209, 138, 255);
            constexpr ImU32 kWarning       = IM_COL32(245, 186, 78, 255);
            constexpr ImU32 kDanger        = IM_COL32(242, 95, 92, 255);

            // Standard X / Y / Z axis colors
            constexpr ImU32 kAxisX         = IM_COL32(246, 84, 98, 255);
            constexpr ImU32 kAxisY         = IM_COL32(128, 218, 82, 255);
            constexpr ImU32 kAxisZ         = IM_COL32(74, 156, 250, 255);
            constexpr ImU32 kGizmoActive   = IM_COL32(255, 228, 94, 255);

            inline ImVec4 vec4(ImU32 col) { return ImGui::ColorConvertU32ToFloat4(col); }

            void applyGodotModernTheme();
            EditorIcon iconForNodeKind(EditorNodeKind kind);
            ImU32 colorForNodeKind(EditorNodeKind kind);

            // Renders a crisp vector icon centred at `center` with diameter `size`.
            void drawIcon(ImDrawList *dl, EditorIcon icon, ImVec2 center, float size, ImU32 color);

            // Compact icon button with active highlight & tooltip.
            bool iconToolbarButton(const char *id, EditorIcon icon, bool active,
                                   const char *tooltip, float btn_size = 26.0f,
                                   ImU32 icon_tint = 0);
        } // namespace Theme

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_THEME_HPP__ */
