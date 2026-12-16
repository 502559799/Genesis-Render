#include "game/ui_layout.hpp"
#include "engine/engine.hpp"
#include "game/game_ui.hpp"
#include "platform_layer/input_system.hpp"
#include "renderer/command_buffer.hpp"
#include "renderer/render_system.hpp"
#include "resource/resource_types.hpp"

#include <SDL2/SDL.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>

namespace Genesis::ECS
{
    namespace
    {
        std::string lowerAscii(std::string s)
        {
            for (char &c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }
    }

    const char *uiLayoutModeName(UILayoutMode mode)
    {
        switch (mode)
        {
        case UILayoutMode::Vertical: return "vertical";
        case UILayoutMode::Horizontal: return "horizontal";
        case UILayoutMode::Grid: return "grid";
        case UILayoutMode::Free:
        default: return "free";
        }
    }

    bool parseUILayoutMode(const std::string &name, UILayoutMode &out)
    {
        const auto k = lowerAscii(name);
        if (k == "free") { out = UILayoutMode::Free; return true; }
        if (k == "vertical" || k == "vbox" || k == "column") { out = UILayoutMode::Vertical; return true; }
        if (k == "horizontal" || k == "hbox" || k == "row") { out = UILayoutMode::Horizontal; return true; }
        if (k == "grid") { out = UILayoutMode::Grid; return true; }
        return false;
    }

    const char *uiAlignName(UIAlign align)
    {
        switch (align)
        {
        case UIAlign::Start: return "start";
        case UIAlign::Center: return "center";
        case UIAlign::End: return "end";
        case UIAlign::Stretch:
        default: return "stretch";
        }
    }

    bool parseUIAlign(const std::string &name, UIAlign &out)
    {
        const auto k = lowerAscii(name);
        if (k == "start" || k == "left" || k == "top") { out = UIAlign::Start; return true; }
        if (k == "center" || k == "middle") { out = UIAlign::Center; return true; }
        if (k == "end" || k == "right" || k == "bottom") { out = UIAlign::End; return true; }
        if (k == "stretch" || k == "fill") { out = UIAlign::Stretch; return true; }
        return false;
    }

    const char *uiWidgetKindName(UIWidgetKind kind)
    {
        switch (kind)
        {
        case UIWidgetKind::Panel: return "panel";
        case UIWidgetKind::Label: return "label";
        case UIWidgetKind::Button: return "button";
        case UIWidgetKind::Image: return "image";
        case UIWidgetKind::ProgressBar: return "progress_bar";
        case UIWidgetKind::Toggle: return "toggle";
        case UIWidgetKind::Slider: return "slider";
        case UIWidgetKind::TextInput: return "text_input";
        default: return "panel";
        }
    }

    bool parseUIWidgetKind(const std::string &name, UIWidgetKind &out)
    {
        const auto k = lowerAscii(name);
        if (k == "panel") { out = UIWidgetKind::Panel; return true; }
        if (k == "label" || k == "text") { out = UIWidgetKind::Label; return true; }
        if (k == "button") { out = UIWidgetKind::Button; return true; }
        if (k == "image") { out = UIWidgetKind::Image; return true; }
        if (k == "progress_bar" || k == "progressbar" || k == "progress") { out = UIWidgetKind::ProgressBar; return true; }
        if (k == "toggle" || k == "checkbox" || k == "switch") { out = UIWidgetKind::Toggle; return true; }
        if (k == "slider") { out = UIWidgetKind::Slider; return true; }
        if (k == "text_input" || k == "textinput" || k == "input") { out = UIWidgetKind::TextInput; return true; }
        return false;
    }
}

namespace Genesis::Game
{
    using namespace ECS;
    using Math::Vec2;
    using Math::Vec4;
    using Math::Color;

    namespace
    {
        Vec4 intersectRect(const Vec4 &a, const Vec4 &b)
        {
            const float x0 = std::max(a.x, b.x);
            const float y0 = std::max(a.y, b.y);
            const float x1 = std::min(a.x + a.z, b.x + b.z);
            const float y1 = std::min(a.y + a.w, b.y + b.w);
            return {x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
        }

        bool pointInRect(Vec2 p, const Vec4 &r)
        {
            return r.z > 0.0f && r.w > 0.0f && p.x >= r.x && p.x <= r.x + r.z && p.y >= r.y && p.y <= r.y + r.w;
        }

        float normalizedRatio(float v, float lo, float hi)
        {
            if (!(hi > lo)) return 0.0f;
            return std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f);
        }

        float quantizeValue(float v, float lo, float hi, float step)
        {
            if (hi < lo) std::swap(lo, hi);
            v = std::clamp(v, lo, hi);
            if (step > 1e-6f && hi > lo)
                v = std::clamp(lo + std::round((v - lo) / step) * step, lo, hi);
            return v;
        }

        size_t utf8Length(const std::string &s)
        {
            size_t n = 0;
            for (unsigned char c : s)
                if ((c & 0xC0u) != 0x80u) ++n;
            return n;
        }

        void popUtf8Char(std::string &s)
        {
            while (!s.empty())
            {
                const unsigned char c = (unsigned char)s.back();
                s.pop_back();
                if ((c & 0xC0u) != 0x80u) break;
            }
        }

        void appendPrintableUtf8(std::string &dst, const std::string &src, int max_chars)
        {
            const size_t limit = (size_t)std::max(1, max_chars);
            size_t count = utf8Length(dst);
            for (size_t i = 0; i < src.size() && count < limit;)
            {
                const unsigned char lead = (unsigned char)src[i];
                if (lead < 0x20u || lead == 0x7Fu) { ++i; continue; }
                size_t len = 1;
                if ((lead & 0xE0u) == 0xC0u) len = 2;
                else if ((lead & 0xF0u) == 0xE0u) len = 3;
                else if ((lead & 0xF8u) == 0xF0u) len = 4;
                if (i + len > src.size()) break;
                dst.append(src, i, len);
                i += len;
                ++count;
            }
        }

        std::vector<Entity> sortedUIRoots(const World &world)
        {
            std::vector<Entity> roots;
            const auto *pool = world.pool<UILayoutComponent>();
            if (!pool || !pool->count()) return roots;
            for (EntityId id : pool->entities())
            {
                Entity e = world.entityFromId(id);
                if (!e.valid()) continue;
                Entity p = world.parentOf(e);
                if (!p.valid() || !world.hasComponent<UILayoutComponent>(p))
                    roots.push_back(e);
            }
            std::stable_sort(roots.begin(), roots.end(), [&](Entity a, Entity b) {
                const auto *la = world.getComponent<UILayoutComponent>(a);
                const auto *lb = world.getComponent<UILayoutComponent>(b);
                const int za = la ? la->z_index : 0;
                const int zb = lb ? lb->z_index : 0;
                return za == zb ? a.id < b.id : za < zb;
            });
            return roots;
        }

        std::vector<Entity> sortedUIChildren(const World &world, Entity parent)
        {
            std::vector<Entity> out;
            for (Entity ch : world.childrenOf(parent))
            {
                const auto *l = world.getComponent<UILayoutComponent>(ch);
                if (l && l->visible && l->tree_visible) out.push_back(ch);
            }
            std::stable_sort(out.begin(), out.end(), [&](Entity a, Entity b) {
                const auto *la = world.getComponent<UILayoutComponent>(a);
                const auto *lb = world.getComponent<UILayoutComponent>(b);
                return (la ? la->z_index : 0) < (lb ? lb->z_index : 0);
            });
            return out;
        }

        Vec4 resolveAnchoredRect(const UILayoutComponent &l, const Vec4 &parent)
        {
            float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
            if (l.anchor_min.x < l.anchor_max.x)
            {
                x = parent.x + parent.z * l.anchor_min.x + l.offset.x;
                w = std::max(0.0f, parent.z * (l.anchor_max.x - l.anchor_min.x) - l.offset.x - l.max_offset.x);
            }
            else
            {
                w = std::max(0.0f, l.size.x);
                x = parent.x + parent.z * l.anchor_min.x + l.offset.x - w * l.pivot.x;
            }
            if (l.anchor_min.y < l.anchor_max.y)
            {
                y = parent.y + parent.w * l.anchor_min.y + l.offset.y;
                h = std::max(0.0f, parent.w * (l.anchor_max.y - l.anchor_min.y) - l.offset.y - l.max_offset.y);
            }
            else
            {
                h = std::max(0.0f, l.size.y);
                y = parent.y + parent.w * l.anchor_min.y + l.offset.y - h * l.pivot.y;
            }
            return {x, y, w, h};
        }

        void layoutSubtree(World &world, Entity e, const Vec4 &parent_inner, const Vec4 &parent_clip,
                           const Vec4 *forced_rect)
        {
            auto *l = world.getComponent<UILayoutComponent>(e);
            if (!l || !l->visible || !l->tree_visible) return;

            const Vec4 rect = forced_rect ? *forced_rect : resolveAnchoredRect(*l, parent_inner);
            l->rect = rect;
            l->clip_rect = intersectRect(rect, parent_clip);
            l->layout_visible = true;

            const float pad_x = std::max(0.0f, l->padding.x);
            const float pad_y = std::max(0.0f, l->padding.y);
            const Vec4 inner{rect.x + pad_x, rect.y + pad_y,
                             std::max(0.0f, rect.z - pad_x * 2.0f),
                             std::max(0.0f, rect.w - pad_y * 2.0f)};
            l->inner_rect = inner;

            const bool clips = l->clip_children || l->scrollable;
            const Vec4 child_clip = clips ? intersectRect(parent_clip, inner) : parent_clip;

            const auto children = sortedUIChildren(world, e);
            const float gap = std::max(0.0f, l->spacing);

            // Pass 1: measure content height for scroll clamping before placing children.
            float content_h = 0.0f;
            if (l->layout == UILayoutMode::Vertical && !children.empty())
            {
                float fixed = 0.0f;
                for (Entity ch : children)
                    fixed += std::max(0.0f, world.getComponent<UILayoutComponent>(ch)->size.y);
                content_h = fixed + gap * float(children.size() - 1);
            }
            else if (l->layout == UILayoutMode::Grid && !children.empty())
            {
                const int cols = std::clamp(l->columns, 1, 64);
                const size_t rows = (children.size() + (size_t)cols - 1) / (size_t)cols;
                for (size_t r = 0; r < rows; ++r)
                {
                    float row_h = 0.0f;
                    for (int c = 0; c < cols && r * (size_t)cols + (size_t)c < children.size(); ++c)
                        row_h = std::max(row_h, world.getComponent<UILayoutComponent>(children[r * (size_t)cols + (size_t)c])->size.y);
                    if (row_h <= 0.0f) row_h = 40.0f;
                    content_h += row_h;
                }
                if (rows > 1) content_h += gap * float(rows - 1);
            }
            else if (l->layout == UILayoutMode::Free)
            {
                for (Entity ch : children)
                {
                    const auto *cl = world.getComponent<UILayoutComponent>(ch);
                    const Vec4 r = resolveAnchoredRect(*cl, inner);
                    content_h = std::max(content_h, (r.y + r.w) - inner.y);
                }
            }
            else
            {
                content_h = inner.w;
            }

            l->content_height = content_h;
            if (l->scrollable)
                l->scroll_y = std::clamp(l->scroll_y, 0.0f, std::max(0.0f, content_h - inner.w));
            else
                l->scroll_y = 0.0f;

            if (children.empty()) return;

            if (l->layout == UILayoutMode::Free)
            {
                const Vec4 shifted{inner.x, inner.y - l->scroll_y, inner.z, inner.w};
                for (Entity ch : children)
                    layoutSubtree(world, ch, shifted, child_clip, nullptr);
            }
            else if (l->layout == UILayoutMode::Vertical)
            {
                float fixed = 0.0f, grow_sum = 0.0f;
                for (Entity ch : children)
                {
                    const auto *cl = world.getComponent<UILayoutComponent>(ch);
                    fixed += std::max(0.0f, cl->size.y);
                    grow_sum += std::max(0.0f, cl->flex_grow);
                }
                const float total_gaps = gap * float(children.size() - 1);
                const float delta = inner.w - fixed - total_gaps;
                const float extra = (!l->scrollable || delta > 0.0f) ? delta : 0.0f;
                float cy = inner.y - l->scroll_y;
                for (Entity ch : children)
                {
                    const auto *cl = world.getComponent<UILayoutComponent>(ch);
                    const float ch_h = std::max(0.0f, std::max(0.0f, cl->size.y) +
                                       (grow_sum > 1e-5f ? extra * (std::max(0.0f, cl->flex_grow) / grow_sum) : 0.0f));
                    float cx = inner.x, cw = inner.z;
                    if (l->scrollable && l->content_height > inner.w + 1.0f && cw > 14.0f) cw -= 10.0f;
                    if (l->align != UIAlign::Stretch)
                    {
                        cw = std::min(cw, std::max(0.0f, cl->size.x));
                        if (l->align == UIAlign::Center) cx = inner.x + (inner.z - cw) * 0.5f;
                        else if (l->align == UIAlign::End) cx = inner.x + (inner.z - cw);
                    }
                    const Vec4 cr{cx, cy, cw, ch_h};
                    layoutSubtree(world, ch, inner, child_clip, &cr);
                    cy += ch_h + gap;
                }
            }
            else if (l->layout == UILayoutMode::Horizontal)
            {
                float fixed = 0.0f, grow_sum = 0.0f;
                for (Entity ch : children)
                {
                    const auto *cl = world.getComponent<UILayoutComponent>(ch);
                    fixed += std::max(0.0f, cl->size.x);
                    grow_sum += std::max(0.0f, cl->flex_grow);
                }
                const float total_gaps = gap * float(children.size() - 1);
                const float extra = inner.z - fixed - total_gaps;
                float cx = inner.x;
                for (Entity ch : children)
                {
                    const auto *cl = world.getComponent<UILayoutComponent>(ch);
                    const float ch_w = std::max(0.0f, std::max(0.0f, cl->size.x) +
                                       (grow_sum > 1e-5f ? extra * (std::max(0.0f, cl->flex_grow) / grow_sum) : 0.0f));
                    float cy = inner.y, ch_h = inner.w;
                    if (l->align != UIAlign::Stretch)
                    {
                        ch_h = std::min(inner.w, std::max(0.0f, cl->size.y));
                        if (l->align == UIAlign::Center) cy = inner.y + (inner.w - ch_h) * 0.5f;
                        else if (l->align == UIAlign::End) cy = inner.y + (inner.w - ch_h);
                    }
                    const Vec4 cr{cx, cy, ch_w, ch_h};
                    layoutSubtree(world, ch, inner, child_clip, &cr);
                    cx += ch_w + gap;
                }
            }
            else if (l->layout == UILayoutMode::Grid)
            {
                const int cols = std::clamp(l->columns, 1, 64);
                const float cell_w = std::max(0.0f, (inner.z - gap * float(cols - 1)) / float(cols));
                const size_t rows = (children.size() + (size_t)cols - 1) / (size_t)cols;
                float cy = inner.y - l->scroll_y;
                for (size_t r = 0; r < rows; ++r)
                {
                    float row_h = 0.0f;
                    for (int c = 0; c < cols && r * (size_t)cols + (size_t)c < children.size(); ++c)
                        row_h = std::max(row_h, world.getComponent<UILayoutComponent>(children[r * (size_t)cols + (size_t)c])->size.y);
                    if (row_h <= 0.0f) row_h = 40.0f;
                    for (int c = 0; c < cols && r * (size_t)cols + (size_t)c < children.size(); ++c)
                    {
                        const Vec4 cr{inner.x + float(c) * (cell_w + gap), cy, cell_w, row_h};
                        layoutSubtree(world, children[r * (size_t)cols + (size_t)c], inner, child_clip, &cr);
                    }
                    cy += row_h + gap;
                }
            }
        }

        std::string resolveUITexture(const Engine *engine, const std::string &path)
        {
            if (path.empty()) return {};
            if (ResourceIO::fileExists(path)) return path;
            if (engine)
            {
                if (!engine->packageRoot().empty())
                {
                    const std::string p = ResourceIO::joinPath(engine->packageRoot(), path);
                    if (ResourceIO::fileExists(p)) return p;
                }
                if (!engine->config().asset_dir.empty())
                {
                    const std::string p = ResourceIO::joinPath(engine->config().asset_dir, path);
                    if (ResourceIO::fileExists(p)) return p;
                }
            }
            return path;
        }

        void drawFittedText(Render::CommandBuffer &cb, const Text::Font *font, const std::string &text,
                            const Vec4 &box, float size, const Color &color, Text::TextAlign align,
                            float pad_x = 8.0f)
        {
            if (text.empty() || box.z <= 1.0f || box.w <= 1.0f) return;
            if (!std::isfinite(size) || size <= 0.0f) size = 18.0f;
            const Vec2 em = font ? font->measure(text, 1.0f) : Vec2(0.0f, 1.0f);
            const float avail_w = std::max(0.0f, box.z - pad_x * 2.0f);
            const float avail_h = std::max(0.0f, box.w - 4.0f);
            if (em.x > 0.0f && avail_w > 0.0f) size = std::min(size, avail_w / em.x);
            if (em.y > 0.0f && avail_h > 0.0f) size = std::min(size, avail_h / em.y);
            if (size < 6.0f) return;
            const float text_h = (em.y > 0.0f ? em.y : 1.0f) * size;
            const float ty = box.y + (box.w - text_h) * 0.5f;
            float tx = box.x + pad_x;
            if (align == Text::TextAlign::Center) tx = box.x + box.z * 0.5f;
            else if (align == Text::TextAlign::Right) tx = box.x + box.z - pad_x;
            cb.drawText(text, tx, ty, size, color, align, 0.12f, Color(0.0f, 0.0f, 0.0f, 0.85f));
        }

        void emitWidgetDraw(const Engine *engine, Render::RenderSystem &render, Render::CommandBuffer &cb,
                            const UILayoutComponent &l, const UIWidgetComponent &w, float caret_time)
        {
            const Vec4 &r = l.rect;
            if (r.z <= 0.5f || r.w <= 0.5f) return;
            const Text::Font *font = render.font();

            switch (w.kind)
            {
            case UIWidgetKind::Panel:
                if (w.bg_color.a > 0.0f) cb.drawRect(r.x, r.y, r.z, r.w, w.bg_color);
                if (w.border_width > 0.0f && w.border_color.a > 0.0f)
                    cb.drawRectOutline(r.x, r.y, r.z, r.w, w.border_color, w.border_width);
                break;

            case UIWidgetKind::Label:
                drawFittedText(cb, font, w.text, r, w.font_size, w.text_color, w.align, 4.0f);
                break;

            case UIWidgetKind::Button:
            {
                Color fill = w.hovered ? w.hover_color : w.bg_color;
                if (w.pressed) fill = Color(fill.r * 0.78f, fill.g * 0.78f, fill.b * 0.78f, fill.a);
                if (!w.interactable) fill = Color(fill.r * 0.55f, fill.g * 0.55f, fill.b * 0.55f, fill.a * 0.7f);
                const Color border = w.hovered ? w.accent_color : w.border_color;
                cb.drawRect(r.x, r.y, r.z, r.w, fill);
                if (w.border_width > 0.0f)
                    cb.drawRectOutline(r.x, r.y, r.z, r.w, border, w.hovered ? w.border_width + 0.8f : w.border_width);
                drawFittedText(cb, font, w.text, r, w.font_size, w.text_color, Text::TextAlign::Center, 8.0f);
                break;
            }

            case UIWidgetKind::Image:
            {
                const std::string resolved = resolveUITexture(engine, w.texture);
                if (resolved.empty())
                {
                    cb.drawRect(r.x, r.y, r.z, r.w, w.bg_color);
                    break;
                }
                Vec4 dst = r;
                if (w.preserve_aspect)
                {
                    const auto tex = render.scene().textures().acquirePath(resolved, false);
                    if (tex.valid() && tex.texture->width() > 0 && tex.texture->height() > 0)
                    {
                        const float aspect = float(tex.texture->width()) / float(tex.texture->height());
                        const float box_aspect = r.z / std::max(1.0f, r.w);
                        if (box_aspect > aspect)
                        {
                            dst.z = r.w * aspect;
                            dst.x = r.x + (r.z - dst.z) * 0.5f;
                        }
                        else
                        {
                            dst.w = r.z / aspect;
                            dst.y = r.y + (r.w - dst.w) * 0.5f;
                        }
                    }
                }
                cb.drawTexture(resolved, dst.x, dst.y, dst.z, dst.w, w.uv_min, w.uv_max, w.text_color,
                               Render::Blend2D::Alpha, 0.0f, false);
                if (w.border_width > 0.0f && w.border_color.a > 0.0f)
                    cb.drawRectOutline(dst.x, dst.y, dst.z, dst.w, w.border_color, w.border_width);
                break;
            }

            case UIWidgetKind::ProgressBar:
            {
                const float ratio = normalizedRatio(w.value, w.min_value, w.max_value);
                cb.drawRect(r.x, r.y, r.z, r.w, w.bg_color);
                const float inset = std::min(2.0f, std::min(r.z, r.w) * 0.25f);
                if (ratio > 0.0f)
                    cb.drawRect(r.x + inset, r.y + inset, std::max(0.0f, (r.z - inset * 2.0f) * ratio),
                                std::max(1.0f, r.w - inset * 2.0f), w.accent_color);
                if (w.border_width > 0.0f)
                    cb.drawRectOutline(r.x, r.y, r.z, r.w, w.border_color, w.border_width);
                if (!w.text.empty())
                    drawFittedText(cb, font, w.text, r, std::min(w.font_size, std::max(11.0f, r.w - 6.0f)),
                                   w.text_color, Text::TextAlign::Center, 6.0f);
                break;
            }

            case UIWidgetKind::Toggle:
            {
                const Color row_bg = w.hovered ? Color(w.hover_color.r, w.hover_color.g, w.hover_color.b, 0.35f)
                                               : Color(w.bg_color.r, w.bg_color.g, w.bg_color.b, w.bg_color.a * 0.5f);
                if (row_bg.a > 0.0f) cb.drawRect(r.x, r.y, r.z, r.w, row_bg);
                const float sw_h = std::clamp(r.w * 0.58f, 16.0f, 24.0f);
                const float sw_w = sw_h * 1.85f;
                const float sx = r.x + 6.0f;
                const float sy = r.y + (r.w - sw_h) * 0.5f;
                cb.drawRect(sx, sy, sw_w, sw_h, w.checked ? w.accent_color : Color(0.18f, 0.22f, 0.30f, 0.96f));
                cb.drawRectOutline(sx, sy, sw_w, sw_h, w.hovered ? w.accent_color : w.border_color, 1.5f);
                const float knob = std::max(8.0f, sw_h - 6.0f);
                const float kx = w.checked ? (sx + sw_w - knob - 3.0f) : (sx + 3.0f);
                cb.drawRect(kx, sy + 3.0f, knob, knob, Color::white());
                const Vec4 text_box{sx + sw_w + 10.0f, r.y, std::max(0.0f, r.z - (sw_w + 20.0f)), r.w};
                drawFittedText(cb, font, w.text, text_box, w.font_size, w.text_color, Text::TextAlign::Left, 0.0f);
                break;
            }

            case UIWidgetKind::Slider:
            {
                const float ratio = normalizedRatio(w.value, w.min_value, w.max_value);
                if (w.bg_color.a > 0.0f) cb.drawRect(r.x, r.y, r.z, r.w, w.bg_color);
                const bool has_label = !w.text.empty();
                const float track_h = std::clamp(r.w * 0.24f, 6.0f, 10.0f);
                const float track_x = r.x + 10.0f;
                const float track_w = std::max(1.0f, r.z - 20.0f);
                const float track_y = has_label ? (r.y + r.w - track_h - 9.0f) : (r.y + (r.w - track_h) * 0.5f);
                if (has_label)
                {
                    char val_buf[32];
                    std::snprintf(val_buf, sizeof(val_buf), "%.0f", w.value);
                    const Vec4 top_box{r.x + 8.0f, r.y + 2.0f, std::max(0.0f, r.z - 16.0f), std::max(14.0f, track_y - r.y - 4.0f)};
                    drawFittedText(cb, font, w.text, top_box, std::min(w.font_size, 15.0f), w.text_color, Text::TextAlign::Left, 0.0f);
                    drawFittedText(cb, font, val_buf, top_box, std::min(w.font_size, 15.0f), w.accent_color, Text::TextAlign::Right, 0.0f);
                }
                cb.drawRect(track_x, track_y, track_w, track_h, Color(0.16f, 0.20f, 0.28f, 0.96f));
                if (ratio > 0.0f) cb.drawRect(track_x, track_y, track_w * ratio, track_h, w.accent_color);
                cb.drawRectOutline(track_x, track_y, track_w, track_h, w.border_color, 1.0f);
                const float thumb_w = 12.0f, thumb_h = track_h + 8.0f;
                const float thumb_x = track_x + track_w * ratio - thumb_w * 0.5f;
                const float thumb_y = track_y + (track_h - thumb_h) * 0.5f;
                cb.drawRect(thumb_x, thumb_y, thumb_w, thumb_h, (w.hovered || w.dragging) ? Color::white() : Color(0.86f, 0.93f, 1.0f, 1.0f));
                cb.drawRectOutline(thumb_x, thumb_y, thumb_w, thumb_h, w.accent_color, 1.5f);
                break;
            }

            case UIWidgetKind::TextInput:
            {
                const Color fill = w.focused ? w.hover_color : w.bg_color;
                const Color border = w.focused ? w.accent_color : (w.hovered ? Color(0.65f, 0.80f, 1.0f, 0.95f) : w.border_color);
                cb.drawRect(r.x, r.y, r.z, r.w, fill);
                cb.drawRectOutline(r.x, r.y, r.z, r.w, border, w.focused ? 2.2f : w.border_width);
                const bool empty = w.text.empty();
                const std::string &shown = empty ? w.placeholder : w.text;
                const Color ink = empty ? Color(w.text_color.r, w.text_color.g, w.text_color.b, 0.45f) : w.text_color;
                drawFittedText(cb, font, shown, r, w.font_size, ink, Text::TextAlign::Left, 10.0f);
                if (w.focused && std::fmod(caret_time, 1.0f) < 0.55f)
                {
                    const float em_w = (!empty && font) ? font->measure(w.text, 1.0f).x : 0.0f;
                    float sz = (!std::isfinite(w.font_size) || w.font_size <= 0.0f) ? 18.0f : w.font_size;
                    const float avail_w = std::max(0.0f, r.z - 20.0f);
                    if (em_w > 0.0f && avail_w > 0.0f) sz = std::min(sz, avail_w / em_w);
                    const float cx = std::min(r.x + r.z - 8.0f, r.x + 10.0f + em_w * sz + 2.0f);
                    cb.drawRect(cx, r.y + 7.0f, 2.0f, std::max(8.0f, r.w - 14.0f), w.accent_color);
                }
                break;
            }
            }
        }

        void drawSubtree(const Engine *engine, const World &world, Render::RenderSystem &render,
                         Render::CommandBuffer &cb, Entity e, const Vec4 &active_clip, bool clip_active,
                         float caret_time)
        {
            const auto *l = world.getComponent<UILayoutComponent>(e);
            if (!l || !l->layout_visible || l->clip_rect.z <= 0.5f || l->clip_rect.w <= 0.5f) return;

            if (const auto *w = world.getComponent<UIWidgetComponent>(e))
                emitWidgetDraw(engine, render, cb, *l, *w, caret_time);

            const bool push_clip = l->clip_children || l->scrollable;
            const Vec4 next_clip = push_clip ? intersectRect(active_clip, l->inner_rect) : active_clip;
            const auto children = sortedUIChildren(world, e);
            if (!children.empty() && next_clip.z > 0.5f && next_clip.w > 0.5f)
            {
                if (push_clip) cb.setScissor(next_clip.x, next_clip.y, next_clip.z, next_clip.w);
                for (Entity ch : children)
                    drawSubtree(engine, world, render, cb, ch, next_clip, clip_active || push_clip, caret_time);
                if (push_clip)
                {
                    if (clip_active) cb.setScissor(active_clip.x, active_clip.y, active_clip.z, active_clip.w);
                    else cb.resetScissor();
                }
            }

            // Draw vertical scrollbar indicator on scrollable containers when content overflows.
            if (l->scrollable && l->content_height > l->inner_rect.w + 1.0f && l->rect.z > 12.0f && l->rect.w > 16.0f)
            {
                const float track_w = 5.0f;
                const float track_x = l->rect.x + l->rect.z - track_w - 3.0f;
                const float track_y = l->inner_rect.y;
                const float track_h = l->inner_rect.w;
                const float thumb_ratio = std::clamp(track_h / l->content_height, 0.12f, 1.0f);
                const float thumb_h = std::max(16.0f, track_h * thumb_ratio);
                const float max_scroll = std::max(1.0f, l->content_height - track_h);
                const float thumb_y = track_y + (track_h - thumb_h) * std::clamp(l->scroll_y / max_scroll, 0.0f, 1.0f);
                cb.drawRect(track_x, track_y, track_w, track_h, Color(0.06f, 0.09f, 0.14f, 0.55f));
                cb.drawRect(track_x, thumb_y, track_w, thumb_h, Color(0.42f, 0.68f, 0.96f, 0.85f));
            }
        }
    } // namespace

    bool hasUICanvas(const World &world)
    {
        const auto *pool = world.pool<UILayoutComponent>();
        return pool && pool->count() > 0;
    }

    void computeUILayout(World &world, Vec2 screen)
    {
        auto *pool = world.pool<UILayoutComponent>();
        if (!pool || !pool->count()) return;
        for (auto &l : pool->components())
        {
            l.layout_visible = false;
            l.rect = l.inner_rect = l.clip_rect = {0, 0, 0, 0};
        }
        if (screen.x <= 0.0f || screen.y <= 0.0f) return;
        const Vec4 root_rect{0.0f, 0.0f, screen.x, screen.y};
        for (Entity root : sortedUIRoots(world))
            layoutSubtree(world, root, root_rect, root_rect, nullptr);
    }

    std::vector<Entity> collectUIPaintOrder(const World &world)
    {
        std::vector<Entity> order;
        std::function<void(Entity)> visit = [&](Entity e) {
            const auto *l = world.getComponent<UILayoutComponent>(e);
            if (!l || !l->layout_visible) return;
            order.push_back(e);
            for (Entity ch : sortedUIChildren(world, e)) visit(ch);
        };
        for (Entity root : sortedUIRoots(world)) visit(root);
        return order;
    }

    std::vector<UISnapshotWidget> collectUIWidgets(const World &world)
    {
        std::vector<UISnapshotWidget> out;
        for (Entity e : collectUIPaintOrder(world))
        {
            const auto *l = world.getComponent<UILayoutComponent>(e);
            const auto *w = world.getComponent<UIWidgetComponent>(e);
            if (!l || !l->layout_visible || l->clip_rect.z <= 0.5f || l->clip_rect.w <= 0.5f) continue;
            if (!w && !l->scrollable) continue;
            UISnapshotWidget s;
            s.entity_id = e.id;
            s.id = (w && !w->id.empty()) ? w->id : world.entityName(e);
            s.kind = w ? uiWidgetKindName(w->kind) : "scroll_view";
            s.label = w ? w->text : world.entityName(e);
            s.x = l->clip_rect.x;
            s.y = l->clip_rect.y;
            s.w = l->clip_rect.z;
            s.h = l->clip_rect.w;
            s.scrollable = l->scrollable;
            s.scroll_y = l->scroll_y;
            s.content_height = l->content_height;
            if (w)
            {
                s.hovered = w->hovered;
                s.clicked = w->clicked;
                s.changed = w->changed;
                s.submitted = w->submitted;
                s.checked = w->checked;
                s.focused = w->focused;
                s.value = w->value;
                s.min_value = w->min_value;
                s.max_value = w->max_value;
                s.text = w->text;
            }
            out.push_back(std::move(s));
        }
        return out;
    }

    Entity findUIEntity(const World &world, const std::string &id_or_name)
    {
        if (id_or_name.empty()) return nullEntity();
        if (const auto *pool = world.pool<UIWidgetComponent>())
        {
            const auto &ids = pool->entities();
            const auto &comps = pool->components();
            for (size_t i = 0; i < comps.size(); ++i)
                if (comps[i].id == id_or_name) return world.entityFromId(ids[i]);
        }
        return world.findEntity(id_or_name);
    }

    void UIInputSystem::update(World &world, float /*dt*/)
    {
        if (!hasUICanvas(world)) return;
        const Vec2 screen = render_ ? Vec2(float(render_->logicalWidth()), float(render_->logicalHeight()))
                                    : Vec2(1280.0f, 720.0f);
        computeUILayout(world, screen);

        bool pointer_active = false;
        Vec2 mouse{-1.0f, -1.0f};
        bool mouse_down = false, mouse_pressed = false;
        float wheel = 0.0f;
        if (engine_ && engine_->hasGameUI() &&
            engine_->gameUI().viewportInputOverride(pointer_active, mouse, mouse_down, mouse_pressed, wheel))
        {
            if (!pointer_active) { mouse = {-1.0f, -1.0f}; mouse_down = mouse_pressed = false; wheel = 0.0f; }
        }
        else if (input_ && !input_->ui_wants_mouse)
        {
            pointer_active = true;
            mouse = input_->mousePosition();
            mouse_down = input_->mouseDown(0);
            mouse_pressed = input_->mousePressed(0);
            wheel = input_->wheelDelta();
        }

        const auto order = collectUIPaintOrder(world);
        // Reset per-frame edge flags while preserving persistent focus & slider drag.
        world.each<UIWidgetComponent>([](Entity, UIWidgetComponent &w) {
            w.hovered = false;
            w.pressed = false;
            w.clicked = false;
            w.changed = false;
            w.submitted = false;
        });

        // Wheel scrolls the top-most hovered scrollable container.
        if (pointer_active && std::abs(wheel) > 1e-4f)
        {
            for (auto it = order.rbegin(); it != order.rend(); ++it)
            {
                auto *l = world.getComponent<UILayoutComponent>(*it);
                if (!l || !l->scrollable || !pointInRect(mouse, l->clip_rect)) continue;
                const float max_scroll = std::max(0.0f, l->content_height - l->inner_rect.w);
                l->scroll_y = std::clamp(l->scroll_y - wheel * 36.0f, 0.0f, max_scroll);
                if (input_) input_->ui_captured_mouse_this_frame = true;
                computeUILayout(world, screen);
                break;
            }
        }

        // Identify top-most interactive widget under the cursor.
        Entity top_hit = nullEntity();
        if (pointer_active)
        {
            for (auto it = order.rbegin(); it != order.rend(); ++it)
            {
                const auto *l = world.getComponent<UILayoutComponent>(*it);
                const auto *w = world.getComponent<UIWidgetComponent>(*it);
                if (!l || !w || !w->interactable) continue;
                if (w->kind == UIWidgetKind::Panel || w->kind == UIWidgetKind::Label ||
                    w->kind == UIWidgetKind::Image || w->kind == UIWidgetKind::ProgressBar)
                    continue;
                if (pointInRect(mouse, l->clip_rect))
                {
                    top_hit = *it;
                    break;
                }
            }
        }

        bool captured = top_hit.valid();
        auto updateSliderFromMouse = [&](const UILayoutComponent &l, UIWidgetComponent &w) {
            const float track_x = l.rect.x + 10.0f;
            const float track_w = std::max(1.0f, l.rect.z - 20.0f);
            const float t = std::clamp((mouse.x - track_x) / track_w, 0.0f, 1.0f);
            const float next = quantizeValue(w.min_value + (w.max_value - w.min_value) * t,
                                             w.min_value, w.max_value, w.step);
            if (std::abs(next - w.value) > 1e-5f)
            {
                w.value = next;
                w.changed = true;
            }
        };

        // Continue active slider drag even if cursor moves slightly outside the box.
        world.each<UIWidgetComponent>([&](Entity e, UIWidgetComponent &w) {
            if (w.kind != UIWidgetKind::Slider || !w.dragging) return;
            if (!mouse_down || !pointer_active || !w.interactable)
            {
                w.dragging = false;
                return;
            }
            if (const auto *l = world.getComponent<UILayoutComponent>(e))
            {
                w.hovered = true;
                w.pressed = true;
                updateSliderFromMouse(*l, w);
                captured = true;
            }
        });

        if (mouse_pressed)
        {
            world.each<UIWidgetComponent>([&](Entity e, UIWidgetComponent &w) {
                if (w.kind == UIWidgetKind::TextInput) w.focused = (e == top_hit);
            });
        }

        if (top_hit.valid())
        {
            auto *l = world.getComponent<UILayoutComponent>(top_hit);
            auto *w = world.getComponent<UIWidgetComponent>(top_hit);
            if (l && w)
            {
                w->hovered = true;
                w->pressed = mouse_down;
                if (w->kind == UIWidgetKind::Button && mouse_pressed)
                {
                    w->clicked = true;
                }
                else if (w->kind == UIWidgetKind::Toggle && mouse_pressed)
                {
                    w->checked = !w->checked;
                    w->clicked = true;
                    w->changed = true;
                }
                else if (w->kind == UIWidgetKind::Slider && mouse_pressed)
                {
                    w->dragging = true;
                    w->clicked = true;
                    updateSliderFromMouse(*l, *w);
                }
                else if (w->kind == UIWidgetKind::TextInput && mouse_pressed)
                {
                    w->focused = true;
                    w->clicked = true;
                    if (SDL_WasInit(SDL_INIT_VIDEO) && !SDL_IsTextInputActive()) SDL_StartTextInput();
                }
            }
        }

        // Keyboard & UTF-8 text entry for the focused TextInput widget.
        if (input_ && !input_->ui_wants_keyboard)
        {
            world.each<UIWidgetComponent>([&](Entity e, UIWidgetComponent &w) {
                if (w.kind != UIWidgetKind::TextInput || !w.focused || !w.interactable) return;
                const auto *l = world.getComponent<UILayoutComponent>(e);
                if (!l || !l->layout_visible) { w.focused = false; return; }
                if (!input_->textInput().empty())
                {
                    const std::string before = w.text;
                    appendPrintableUtf8(w.text, input_->textInput(), w.max_length);
                    if (w.text != before) w.changed = true;
                }
                if (input_->keyPressed(SDL_SCANCODE_BACKSPACE) && !w.text.empty())
                {
                    popUtf8Char(w.text);
                    w.changed = true;
                }
                if (input_->keyPressed(SDL_SCANCODE_RETURN) || input_->keyPressed(SDL_SCANCODE_KP_ENTER))
                {
                    w.submitted = true;
                }
                if (input_->keyPressed(SDL_SCANCODE_ESCAPE))
                {
                    w.focused = false;
                }
            });
        }

        if (captured && input_) input_->ui_captured_mouse_this_frame = true;
    }

    void UIRenderSystem::update(World &world, float dt)
    {
        auto *cb = render_ ? &render_->beginUICanvas() : nullptr;
        if (!hasUICanvas(world)) return;
        caret_time_ += std::clamp(dt, 0.0f, 0.1f);
        const Vec2 screen = render_ ? Vec2(float(render_->logicalWidth()), float(render_->logicalHeight()))
                                    : Vec2(1280.0f, 720.0f);
        computeUILayout(world, screen);
        if (!cb || render_->suppressPresentOverlays()) return;
        const Vec4 root_clip{0.0f, 0.0f, screen.x, screen.y};
        for (Entity root : sortedUIRoots(world))
            drawSubtree(engine_, world, *render_, *cb, root, root_clip, false, caret_time_);
    }
}
