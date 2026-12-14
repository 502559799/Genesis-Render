#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "game/game_ui.hpp"
#include "text/font.hpp"

#include <map>

using namespace Genesis;

TEST_GPU(dynamic_font, unicode_cache_pages_and_reload)
{
    gpu_test::TestEngine env;
    if (!env.init(320, 120)) return;
    auto &render = env.engine.render();
    const auto path = gpu_test::assetPath("fonts/DejaVuSans.ttf");
    // Exercise page boundaries with a small atlas; previous UVs must stay valid.
    CHECK(render.reloadFont(path, 256, 40.0f));
    auto *font = render.font();
    CHECK(font != nullptr);
    if (!font) return;
    CHECK(font->pageCount() > 1);
    auto *first = font->atlas();
    const auto count = font->glyphCount();
    std::string text = "← ↑ → ↓  123";
#if defined(__APPLE__) || defined(_WIN32)
    text += "  暂停  跳跃";
#endif
    const auto layout = font->layout(text, 19, Text::TextAlign::Left, Text::TextAnchor::Top, true);
    CHECK(font->glyphCount() >= count + 4);
    CHECK_EQ(font->missingGlyphCount(), 0u);
    CHECK(!layout.quads.empty());
    CHECK(font->atlas() == first);
    for (const auto &q : layout.quads) CHECK(font->atlas(q.page) != nullptr);
    const auto warm = font->glyphCount();
    CHECK_EQ(font->measure(text, 19).x, layout.size.x);
    CHECK_EQ(font->glyphCount(), warm);

    auto &ui = env.engine.gameUI();
    ui.begin();
    ui.panel(0, 0, 320, 120, Math::Color(0, 0, 0, 1));
    ui.label(text, 10, 20, 19);
    ui.label("A Latin + Greek: Ω", 10, 64, 20);
    gpu_test::Image image;
    CHECK(env.capture(image));
    CHECK(image.valid());
    CHECK(image.averageLuminance() > 0.003f);
    static std::map<RHI::BackendType, gpu_test::Image> captures;
    for (const auto &entry : captures) CHECK(image.meanAbsDifference(entry.second) < 0.003f);
    captures[gpu_test::g_backend] = image;

    font->measure("\xf4\x8f\xbf\xbf", 18); // Unassigned U+10FFFF, negative cache.
    font->measure("\xf4\x8f\xbf\xbf", 18);
    CHECK_EQ(font->missingGlyphCount(), 1u);
    CHECK(render.reloadFont(path));
    CHECK_EQ(render.font()->missingGlyphCount(), 0u);
    CHECK(env.capture(image));
    CHECK(image.averageLuminance() > 0.003f);
    env.engine.shutdown();
}
