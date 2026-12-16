#pragma once

#include "ecs/ecs.hpp"
#include "foundation_layer/math/math.hpp"
#include "text/font.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    class Engine;
    namespace Platform { class InputSystem; }
    namespace Render { class RenderSystem; }
}

namespace Genesis::ECS
{
    enum class UILayoutMode : uint8_t
    {
        Free = 0,
        Vertical = 1,
        Horizontal = 2,
        Grid = 3,
    };

    enum class UIAlign : uint8_t
    {
        Start = 0,
        Center = 1,
        End = 2,
        Stretch = 3,
    };

    enum class UIWidgetKind : uint8_t
    {
        Panel = 0,
        Label = 1,
        Button = 2,
        Image = 3,
        ProgressBar = 4,
        Toggle = 5,
        Slider = 6,
        TextInput = 7,
    };

    // Responsive screen-space layout rectangle in logical pixels (+Y down).
    // When anchor_min[axis] < anchor_max[axis], the node stretches between anchors
    // with leading inset `offset[axis]` and trailing inset `max_offset[axis]`.
    // When anchors match, `size[axis]` and `pivot[axis]` place the node.
    struct UILayoutComponent
    {
        static constexpr const char *kComponentName = "UILayout";

        Math::Vec2 anchor_min{0.0f, 0.0f};
        Math::Vec2 anchor_max{0.0f, 0.0f};
        Math::Vec2 pivot{0.0f, 0.0f};
        Math::Vec2 offset{0.0f, 0.0f};
        Math::Vec2 max_offset{0.0f, 0.0f};
        Math::Vec2 size{220.0f, 44.0f};

        UILayoutMode layout = UILayoutMode::Free;
        UIAlign align = UIAlign::Stretch;
        Math::Vec2 padding{12.0f, 12.0f};
        float spacing = 8.0f;
        int columns = 2;
        float flex_grow = 0.0f;

        bool clip_children = false;
        bool scrollable = false;
        int z_index = 0;
        bool visible = true;
        bool tree_visible = true;

        // Computed at runtime; never serialized.
        Math::Vec4 rect{0.0f, 0.0f, 0.0f, 0.0f};       // x, y, w, h
        Math::Vec4 inner_rect{0.0f, 0.0f, 0.0f, 0.0f}; // x, y, w, h inside padding
        Math::Vec4 clip_rect{0.0f, 0.0f, 0.0f, 0.0f};  // effective clipped hit/draw rect
        float scroll_y = 0.0f;
        float content_height = 0.0f;
        bool layout_visible = false;
    };

    struct UIWidgetComponent
    {
        static constexpr const char *kComponentName = "UIWidget";

        UIWidgetKind kind = UIWidgetKind::Panel;
        std::string id;
        bool interactable = true;

        std::string text;
        std::string placeholder = "Type here...";
        std::string texture;
        Math::Vec2 uv_min{0.0f, 0.0f};
        Math::Vec2 uv_max{1.0f, 1.0f};
        bool preserve_aspect = false;

        bool checked = false;
        float value = 0.5f;
        float min_value = 0.0f;
        float max_value = 1.0f;
        float step = 0.0f;
        int max_length = 64;

        float font_size = 18.0f;
        Text::TextAlign align = Text::TextAlign::Left;
        float border_width = 1.5f;
        Math::Color bg_color{0.09f, 0.12f, 0.18f, 0.90f};
        Math::Color hover_color{0.18f, 0.27f, 0.42f, 0.96f};
        Math::Color accent_color{0.26f, 0.68f, 0.96f, 1.0f};
        Math::Color border_color{0.34f, 0.46f, 0.66f, 0.90f};
        Math::Color text_color{0.94f, 0.97f, 1.0f, 1.0f};

        // Runtime interaction state; never serialized.
        bool hovered = false;
        bool pressed = false;
        bool clicked = false;
        bool changed = false;
        bool submitted = false;
        bool focused = false;
        bool dragging = false;
    };

    const char *uiLayoutModeName(UILayoutMode mode);
    bool parseUILayoutMode(const std::string &name, UILayoutMode &out);
    const char *uiAlignName(UIAlign align);
    bool parseUIAlign(const std::string &name, UIAlign &out);
    const char *uiWidgetKindName(UIWidgetKind kind);
    bool parseUIWidgetKind(const std::string &name, UIWidgetKind &out);
}

namespace Genesis::Game
{
    struct UISnapshotWidget
    {
        ECS::EntityId entity_id = ECS::kInvalidEntityId;
        std::string id;
        std::string kind;
        std::string label;
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        bool hovered = false;
        bool clicked = false;
        bool changed = false;
        bool submitted = false;
        bool checked = false;
        bool focused = false;
        float value = 0.0f;
        float min_value = 0.0f;
        float max_value = 1.0f;
        std::string text;
        bool scrollable = false;
        float scroll_y = 0.0f;
        float content_height = 0.0f;
    };

    bool hasUICanvas(const ECS::World &world);
    void computeUILayout(ECS::World &world, Math::Vec2 screen);
    std::vector<ECS::Entity> collectUIPaintOrder(const ECS::World &world);
    std::vector<UISnapshotWidget> collectUIWidgets(const ECS::World &world);
    ECS::Entity findUIEntity(const ECS::World &world, const std::string &id_or_name);

    // Order 45 (Simulation): processes pointer, scroll, slider drag, and text input before scripts run.
    class UIInputSystem final : public ECS::System
    {
    public:
        UIInputSystem(Engine *engine, Render::RenderSystem *render, Platform::InputSystem *input)
            : engine_(engine), render_(render), input_(input)
        {
            update_mode = UpdateMode::Simulation;
        }
        const char *name() const override { return "UIInput"; }
        int32_t order() const override { return 45; }
        void update(ECS::World &world, float dt) override;

    private:
        Engine *engine_ = nullptr;
        Render::RenderSystem *render_ = nullptr;
        Platform::InputSystem *input_ = nullptr;
    };

    // Order 96 (Presentation): recomputes layout after scripts and emits clipped 4-backend draw commands.
    class UIRenderSystem final : public ECS::System
    {
    public:
        UIRenderSystem(Engine *engine, Render::RenderSystem *render)
            : engine_(engine), render_(render)
        {
            update_mode = UpdateMode::Presentation;
        }
        const char *name() const override { return "UIRender"; }
        int32_t order() const override { return 96; }
        void update(ECS::World &world, float dt) override;

    private:
        Engine *engine_ = nullptr;
        Render::RenderSystem *render_ = nullptr;
        float caret_time_ = 0.0f;
    };
}
