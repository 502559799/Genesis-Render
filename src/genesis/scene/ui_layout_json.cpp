#include "scene/ui_layout_json.hpp"
#include <cmath>
#include <stdexcept>

namespace Genesis::ECS
{
    namespace
    {
        using Json = nlohmann::json;
        Json pack(Math::Vec2 v) { return {v.x, v.y}; }
        Json pack(Math::Color c) { return {c.r, c.g, c.b, c.a}; }

        float number(const Json &v, const char *key, float lo, float hi)
        {
            if (v.is_number())
            {
                const float f = v.get<float>();
                if (std::isfinite(f) && f >= lo && f <= hi) return f;
            }
            throw std::invalid_argument(std::string("invalid UI parameter: ") + key);
        }

        int integer(const Json &j, const char *key, int fallback, int lo, int hi)
        {
            if (!j.contains(key)) return fallback;
            if (!j.at(key).is_number_integer()) throw std::invalid_argument(std::string("invalid UI integer: ") + key);
            return int(number(j.at(key), key, float(lo), float(hi)));
        }

        Math::Vec2 pair(const Json &j, const char *key, Math::Vec2 fallback, float lo = -1e6f, float hi = 1e6f)
        {
            if (!j.contains(key)) return fallback;
            const auto &v = j.at(key);
            if (!v.is_array() || v.size() != 2) throw std::invalid_argument(std::string("invalid UI vec2: ") + key);
            return {number(v[0], key, lo, hi), number(v[1], key, lo, hi)};
        }

        Math::Color color(const Json &j, const char *key, Math::Color fallback)
        {
            if (!j.contains(key)) return fallback;
            const auto &v = j.at(key);
            if (!v.is_array() || v.size() != 4) throw std::invalid_argument(std::string("invalid UI color: ") + key);
            return {number(v[0], key, 0, 1), number(v[1], key, 0, 1),
                    number(v[2], key, 0, 1), number(v[3], key, 0, 1)};
        }

        const char *textAlignName(Text::TextAlign a)
        {
            if (a == Text::TextAlign::Center) return "center";
            if (a == Text::TextAlign::Right) return "right";
            return "left";
        }

        Text::TextAlign parseTextAlign(const std::string &s)
        {
            if (s == "center") return Text::TextAlign::Center;
            if (s == "right") return Text::TextAlign::Right;
            return Text::TextAlign::Left;
        }
    } // namespace

    void from_json(const Json &j, UILayoutComponent &l)
    {
        if (!j.is_object()) throw std::invalid_argument("ui_layout must be an object");
        l = {};
        l.anchor_min = pair(j, "anchor_min", l.anchor_min, 0.0f, 1.0f);
        l.anchor_max = pair(j, "anchor_max", l.anchor_max, 0.0f, 1.0f);
        if (l.anchor_min.x > l.anchor_max.x || l.anchor_min.y > l.anchor_max.y)
            throw std::invalid_argument("ui_layout anchor_min exceeds anchor_max");
        l.pivot = pair(j, "pivot", l.pivot, 0.0f, 1.0f);
        l.offset = pair(j, "offset", l.offset);
        l.max_offset = pair(j, "max_offset", l.max_offset);
        l.size = pair(j, "size", l.size, 0.0f, 32768.0f);
        if (j.contains("layout"))
        {
            if (!j.at("layout").is_string() || !parseUILayoutMode(j.at("layout").get<std::string>(), l.layout))
                throw std::invalid_argument("invalid ui_layout mode");
        }
        if (j.contains("align"))
        {
            if (!j.at("align").is_string() || !parseUIAlign(j.at("align").get<std::string>(), l.align))
                throw std::invalid_argument("invalid ui_layout align");
        }
        l.padding = pair(j, "padding", l.padding, 0.0f, 4096.0f);
        l.spacing = j.contains("spacing") ? number(j.at("spacing"), "spacing", 0.0f, 4096.0f) : l.spacing;
        l.columns = integer(j, "columns", l.columns, 1, 64);
        l.flex_grow = j.contains("flex_grow") ? number(j.at("flex_grow"), "flex_grow", 0.0f, 1000.0f) : l.flex_grow;
        l.clip_children = j.value("clip_children", false);
        l.scrollable = j.value("scrollable", false);
        l.z_index = integer(j, "z_index", l.z_index, -100000, 100000);
        l.visible = j.value("visible", true);
    }

    void to_json(Json &j, const UILayoutComponent &l)
    {
        j = {
            {"anchor_min", pack(l.anchor_min)},
            {"anchor_max", pack(l.anchor_max)},
            {"pivot", pack(l.pivot)},
            {"offset", pack(l.offset)},
            {"max_offset", pack(l.max_offset)},
            {"size", pack(l.size)},
            {"layout", uiLayoutModeName(l.layout)},
            {"align", uiAlignName(l.align)},
            {"padding", pack(l.padding)},
            {"spacing", l.spacing},
            {"columns", l.columns},
            {"flex_grow", l.flex_grow},
            {"clip_children", l.clip_children},
            {"scrollable", l.scrollable},
            {"z_index", l.z_index},
            {"visible", l.visible},
        };
    }

    void from_json(const Json &j, UIWidgetComponent &w)
    {
        if (!j.is_object()) throw std::invalid_argument("ui_widget must be an object");
        w = {};
        if (j.contains("kind"))
        {
            if (!j.at("kind").is_string() || !parseUIWidgetKind(j.at("kind").get<std::string>(), w.kind))
                throw std::invalid_argument("invalid ui_widget kind");
        }
        w.id = j.value("id", std::string{});
        w.interactable = j.value("interactable", true);
        w.text = j.value("text", std::string{});
        w.placeholder = j.value("placeholder", w.placeholder);
        w.texture = j.value("texture", std::string{});
        w.uv_min = pair(j, "uv_min", w.uv_min, 0.0f, 1.0f);
        w.uv_max = pair(j, "uv_max", w.uv_max, 0.0f, 1.0f);
        w.preserve_aspect = j.value("preserve_aspect", false);
        w.checked = j.value("checked", false);
        w.min_value = j.contains("min_value") ? number(j.at("min_value"), "min_value", -1e6f, 1e6f) : w.min_value;
        w.max_value = j.contains("max_value") ? number(j.at("max_value"), "max_value", -1e6f, 1e6f) : w.max_value;
        if (w.max_value < w.min_value) throw std::invalid_argument("ui_widget max_value < min_value");
        w.value = j.contains("value") ? number(j.at("value"), "value", -1e6f, 1e6f) : w.value;
        w.value = std::clamp(w.value, w.min_value, w.max_value);
        w.step = j.contains("step") ? number(j.at("step"), "step", 0.0f, 1e6f) : w.step;
        w.max_length = integer(j, "max_length", w.max_length, 1, 2048);
        w.font_size = j.contains("font_size") ? number(j.at("font_size"), "font_size", 6.0f, 256.0f) : w.font_size;
        if (j.contains("align") && j.at("align").is_string())
            w.align = parseTextAlign(j.at("align").get<std::string>());
        w.border_width = j.contains("border_width") ? number(j.at("border_width"), "border_width", 0.0f, 32.0f) : w.border_width;
        w.bg_color = color(j, "bg_color", w.bg_color);
        w.hover_color = color(j, "hover_color", w.hover_color);
        w.accent_color = color(j, "accent_color", w.accent_color);
        w.border_color = color(j, "border_color", w.border_color);
        w.text_color = color(j, "text_color", w.text_color);
    }

    void to_json(Json &j, const UIWidgetComponent &w)
    {
        j = {
            {"kind", uiWidgetKindName(w.kind)},
            {"id", w.id},
            {"interactable", w.interactable},
            {"text", w.text},
            {"placeholder", w.placeholder},
            {"texture", w.texture},
            {"uv_min", pack(w.uv_min)},
            {"uv_max", pack(w.uv_max)},
            {"preserve_aspect", w.preserve_aspect},
            {"checked", w.checked},
            {"value", w.value},
            {"min_value", w.min_value},
            {"max_value", w.max_value},
            {"step", w.step},
            {"max_length", w.max_length},
            {"font_size", w.font_size},
            {"align", textAlignName(w.align)},
            {"border_width", w.border_width},
            {"bg_color", pack(w.bg_color)},
            {"hover_color", pack(w.hover_color)},
            {"accent_color", pack(w.accent_color)},
            {"border_color", pack(w.border_color)},
            {"text_color", pack(w.text_color)},
        };
    }
}
