#include "fonts.hh"

#include "font_assets.hh"
#include "platform.hh"
#include "renderer.hh"
#include "text_atlas.hh"

#include <cstdio>

RasterFont g_text;
bool       g_text_ok = false;

namespace {
constexpr const char* kFontRegular = "fonts/NewCM10-Book.otf";
constexpr const char* kFontBold    = "fonts/NewCM10-Bold.otf";
constexpr const char* kFontItalic  = "fonts/NewCM10-BookItalic.otf";

// NewCM10 only covers Latin + math, so search queries/results in Chinese,
// Japanese or Korean render blank without these. Tried in this order because
// FandolHei/HaranoAjiGothic both carry the common CJK Unified Ideographs
// block — whichever loads first would win them — so Han goes to Fandol
// (Simplified Chinese shapes) and HaranoAji only fills what's left (Kana,
// Japanese-specific forms); Hangul has no overlap so order doesn't matter.
// Matched CJK chains (serif, like the primary face): Chinese, Japanese, Korean; the bold chain serves bold text.
constexpr const char* kFallbacksRegular[] = {
    "fonts/FandolSong-Regular.otf",
    "fonts/HaranoAjiMincho-Regular.otf",
    "fonts/UnBatang.ttf",
};
constexpr const char* kFallbacksBold[] = {
    "fonts/FandolSong-Bold.otf",
    "fonts/HaranoAjiMincho-Bold.otf",
    "fonts/UnBatangBold.ttf",
};
}  // namespace

void init_fonts(AssetReader& assets) {
    VfeAssets loader(assets);
    g_text_ok = g_text.open(loader, kFontRegular);
    if (!g_text_ok) {
        std::fprintf(stderr, "[!] text font unavailable — no text will be drawn\n");
        return;
    }
    g_text.addStyle(loader, kFontBold, FontStyle::Bold);
    g_text.addStyle(loader, kFontItalic, FontStyle::Italic);
    for (const char* f : kFallbacksRegular) g_text.addFallback(loader, f);
    for (const char* f : kFallbacksBold)    g_text.addFallback(loader, f, FontStyle::Bold);
}

void upload_text(Renderer& r) {
    if (!g_text_ok) return;
    vce::uploadTextAtlas(r, g_text);
}
