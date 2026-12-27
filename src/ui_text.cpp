#include "ui_text.hh"

#include <cstdio>

#include "i18n.hh"

namespace ui {

namespace {
struct Row { const char* en; const char* es; };
const Row kRows[] = {
#define X(name, en, es) {en, es},
    STREAMER_UI_TEXTS(X)
#undef X
};
static_assert(sizeof(kRows) / sizeof(kRows[0]) == static_cast<size_t>(Text::Count_), "text table out of step");
} // namespace

const char* text_in(Text t, bool spanish) {
    const size_t i = static_cast<size_t>(t);
    if (i >= static_cast<size_t>(Text::Count_)) return "";
    return spanish ? kRows[i].es : kRows[i].en;
}

const char* text(Text t) { return text_in(t, i18n::is_spanish()); }

std::string fmt(Text t, int a) {
    char buf[256];
    std::snprintf(buf, sizeof buf, text(t), a);
    return buf;
}

std::string fmt(Text t, int a, int b) {
    char buf[256];
    std::snprintf(buf, sizeof buf, text(t), a, b);
    return buf;
}

std::string count_kind(const std::string& type, int n) {
    const bool es = i18n::is_spanish();
    const char* one = "item"; const char* many = "items";
    if (type == "track")         { one = es ? "pista" : "track";      many = es ? "pistas" : "tracks"; }
    else if (type == "album")    { one = es ? "\xC3\xA1lbum" : "album"; many = es ? "\xC3\xA1lbumes" : "albums"; }
    else if (type == "artist")   { one = es ? "artista" : "artist";   many = es ? "artistas" : "artists"; }
    else if (type == "playlist") { one = es ? "lista" : "playlist";   many = es ? "listas" : "playlists"; }
    else                         { one = es ? "elemento" : "item";    many = es ? "elementos" : "items"; }
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

} // namespace ui
