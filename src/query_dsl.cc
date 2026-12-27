#include "query_dsl.hh"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

#include "duration.hh"

namespace query_dsl {

// ── Text: UTF-8 <-> codepoints, and the folding used to compare names ─────────
// Matching never looks at bytes: a name is decoded, lower-cased, stripped of accents (Latin-1, Latin Extended-A,
// and the usual special letters ø æ œ ß ð þ), and every non-letter/digit becomes a space. So "Luísa Sonza", "LUISA
// SONZA" and "luisa  sonza" are the same, "Jay-Z" is "jay z", "Guns N' Roses" is "guns n roses". A second, packed
// form without spaces lets "acdc" find "AC/DC". Display and storage are never touched.

namespace {

std::u32string Utf8Decode(const std::string& s) {
    std::u32string out;
    out.reserve(s.size());
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char b0 = (unsigned char)s[i];
        char32_t cp; int len;
        if (b0 < 0x80)      { cp = b0; len = 1; }
        else if ((b0 & 0xE0) == 0xC0) { cp = b0 & 0x1F; len = 2; }
        else if ((b0 & 0xF0) == 0xE0) { cp = b0 & 0x0F; len = 3; }
        else if ((b0 & 0xF8) == 0xF0) { cp = b0 & 0x07; len = 4; }
        else { ++i; continue; } // invalid lead byte: skip
        if (i + (size_t)len > n) break;
        bool ok = true;
        for (int k = 1; k < len; ++k) {
            unsigned char bk = (unsigned char)s[i + (size_t)k];
            if ((bk & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (bk & 0x3F);
        }
        if (!ok) { ++i; continue; }
        out.push_back(cp);
        i += (size_t)len;
    }
    return out;
}

std::string Utf8Encode(const std::u32string& s) {
    std::string out;
    out.reserve(s.size());
    for (char32_t cp : s) {
        if (cp < 0x80) {
            out += (char)cp;
        } else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

// Base letter of every Latin Extended-A codepoint U+0100..U+017F (both cases).
const char kLatinExtA[] =
    "aaaaaacccccccc" "dd"           // 0100-010F
    "dd" "eeeeeeeeee" "gggg"        // 0110-011F
    "gggg" "hhhh" "iiiiiiii"        // 0120-012F
    "iiii" "jj" "kkk" "lllllll"     // 0130-013F
    "lll" "nnnnnnnnn" "oooo"        // 0140-014F
    "oooo" "rrrrrr" "ssssss"        // 0150-015F
    "ss" "tttttt" "uuuuuuuu"        // 0160-016F
    "uuuu" "ww" "yy" "y" "zzzzzz" "s"; // 0170-017F

bool IsPunctuationCp(char32_t c) {
    if (c < 0x80) return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
    if (c < 0xC0) return true;                                      // Latin-1 symbols and punctuation
    if (c == 0xD7 || c == 0xF7) return true;                        // x and division sign
    if (c >= 0x2000 && c <= 0x2BFF) return true;                    // general punctuation, symbols, arrows
    if (c >= 0x3000 && c <= 0x303F) return true;                    // CJK punctuation
    if (c >= 0xFE00 && c <= 0xFE0F) return true;                    // variation selectors
    if (c >= 0xFF00 && c <= 0xFF0F) return true;                    // full-width punctuation
    if (c >= 0x1F000 && c <= 0x1FAFF) return true;                  // emoji
    return false;
}

bool IsAlnumCp(char32_t c) { return !IsPunctuationCp(c); }

// Appends the folded form of one codepoint: lower-case ASCII letters/digits, a space for anything that separates.
void FoldCp(char32_t c, std::u32string& out) {
    if (c < 0x80) {
        if (c >= 'A' && c <= 'Z') out += (char32_t)(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
        else out += U' ';
        return;
    }
    switch (c) {
        case 0xC6: case 0xE6: case 0x152: case 0x153: out += (c == 0x152 || c == 0x153) ? U"oe" : U"ae"; return;
        case 0xDF: out += U"ss"; return;
        case 0xDE: case 0xFE: out += U"th"; return;
        case 0xD0: case 0xF0: out += U'd'; return;
        case 0xD8: case 0xF8: out += U'o'; return;
        default: break;
    }
    if (c >= 0xC0 && c <= 0xFF) {
        if (c == 0xD7 || c == 0xF7) { out += U' '; return; }
        char32_t l = c < 0xE0 ? c + 0x20 : c;
        char32_t r = l;
        if (l >= 0xE0 && l <= 0xE5) r = U'a';
        else if (l == 0xE7) r = U'c';
        else if (l >= 0xE8 && l <= 0xEB) r = U'e';
        else if (l >= 0xEC && l <= 0xEF) r = U'i';
        else if (l == 0xF1) r = U'n';
        else if (l >= 0xF2 && l <= 0xF6) r = U'o';
        else if (l >= 0xF9 && l <= 0xFC) r = U'u';
        else if (l == 0xFD || l == 0xFF) r = U'y';
        out += r;
        return;
    }
    if (c >= 0x100 && c <= 0x17F) { out += (char32_t)(unsigned char)kLatinExtA[c - 0x100]; return; }
    if (IsPunctuationCp(c)) { out += U' '; return; }
    // Greek and Cyrillic: plain lower-casing is enough for matching.
    if (c >= 0x391 && c <= 0x3A9) c += 32;
    else if (c >= 0x410 && c <= 0x42F) c += 32;
    else if (c >= 0x400 && c <= 0x40F) c += 80;
    out += c;
}

struct Folded {
    std::u32string spaced;   // words separated by single spaces
    std::u32string packed;   // the same with no spaces at all
};

Folded Fold(const std::string& utf8) {
    std::u32string raw;
    for (char32_t c : Utf8Decode(utf8)) FoldCp(c, raw);
    Folded f;
    bool pending = false;
    for (char32_t c : raw) {
        if (c == U' ') { pending = !f.spaced.empty(); continue; }
        if (pending) { f.spaced += U' '; pending = false; }
        f.spaced += c;
        f.packed += c;
    }
    return f;
}

// Folded text as plain std::string, used for keyword tables ("más de" -> "mas de").
std::string FoldKey(const std::string& utf8) { return Utf8Encode(Fold(utf8).spaced); }

bool ContainsFolded(const Folded& h, const Folded& n) {
    if (n.spaced.empty()) return true;
    if (h.spaced.find(n.spaced) != std::u32string::npos) return true;
    return n.packed.size() >= 3 && h.packed.find(n.packed) != std::u32string::npos;
}

bool ContainsI(const std::string& haystack, const std::string& needle) {
    return ContainsFolded(Fold(haystack), Fold(needle));
}

bool EqualsI(const std::string& a, const std::string& b) {
    Folded x = Fold(a), y = Fold(b);
    return x.spaced == y.spaced || (!x.packed.empty() && x.packed == y.packed);
}

// ── Field and value names (English and Spanish, accents optional) ─────────────

// Canonical field for a name typed before ':', or "" when it is not a field at all.
std::string CanonicalField(const std::string& typed) {
    static const std::map<std::string, std::string> kFields = {
        {"artist", "artist"}, {"artista", "artist"}, {"interprete", "artist"}, {"performer", "artist"},
        {"title", "title"}, {"titulo", "title"}, {"track", "title"}, {"song", "title"}, {"cancion", "title"},
        {"tema", "title"},
        {"album", "album"}, {"disco", "album"},
        {"genre", "genre"}, {"genero", "genre"},
        {"label", "label"}, {"sello", "label"}, {"discografica", "label"},
        {"country", "country"}, {"pais", "country"},
        {"type", "type"}, {"tipo", "type"}, {"kind", "type"},
        {"year", "year"}, {"ano", "year"}, {"anio", "year"}, {"anno", "year"},
        {"duration", "duration"}, {"duracion", "duration"}, {"dur", "duration"}, {"length", "duration"},
        {"largo", "duration"},
        {"hires", "hires"}, {"hi res", "hires"}, {"alta res", "hires"}, {"altares", "hires"},
        {"explicit", "explicit"}, {"explicito", "explicit"}, {"explicita", "explicit"},
    };
    auto it = kFields.find(FoldKey(typed));
    return it == kFields.end() ? std::string() : it->second;
}

std::string NormalizeBool(const std::string& v) {
    std::string l = FoldKey(v);
    if (l == "true" || l == "yes" || l == "on" || l == "1" || l == "si" || l == "verdadero" || l == "verdad")
        return "true";
    if (l == "false" || l == "no" || l == "off" || l == "0" || l == "falso") return "false";
    return l;
}

std::string NormalizeType(const std::string& v) {
    std::string l = FoldKey(v);
    if (l == "album" || l == "albums" || l == "albumes") return "album";
    if (l == "track" || l == "tracks" || l == "song" || l == "songs" || l == "pista" || l == "pistas" ||
        l == "cancion" || l == "canciones") return "track";
    if (l == "artist" || l == "artists" || l == "artista" || l == "artistas") return "artist";
    if (l == "playlist" || l == "playlists" || l == "lista" || l == "listas") return "playlist";
    if (l == "all" || l == "todos" || l == "todo") return "all";
    return l;
}

bool IsTextField(const std::string& f) {
    return f == "artist" || f == "title" || f == "album" || f == "genre" || f == "label";
}

bool AllDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (c < '0' || c > '9') return false;
    return true;
}

bool IsYearWord(const std::string& w) {
    return w.size() == 4 && AllDigits(w) && (w[0] == '1' || w[0] == '2') && (w[1] == '9' || w[1] == '0');
}

// ── Tokenizer ────────────────────────────────────────────────────────────────

enum class TokKind { Word, Quoted, Colon, Gt, Lt, Gte, Lte, Dash, Eq,
                     And, Or, Not, LParen, RParen, Eof };

struct Token {
    TokKind kind;
    std::string val;
    bool sym = false;   // the operator was written as a symbol (&& || ! -), so it can never be part of a name
};

bool IsSpaceCp(char32_t c) { return c == U' ' || c == U'\t' || c == U'\n' || c == U'\r'; }

bool IsWordCp(char32_t c) {
    return c == U'_' || c == U'.' || c == U'/' || IsAlnumCp(c);
}

std::vector<Token> Tokenize(const std::u32string& input) {
    std::vector<Token> toks;
    size_t i = 0, n = input.size();

    // A joiner keeps punctuation inside a word when letters or digits sit on both sides: Jay-Z, N', P!nk, R&B,
    // 2000-2010, 1,5h. Anywhere else it is an operator or noise.
    auto joiner = [&](size_t k) {
        char32_t j = input[k];
        if (k == 0 || k + 1 >= n) return false;
        char32_t p = input[k - 1], q = input[k + 1];
        if (j == U',') return p >= U'0' && p <= U'9' && q >= U'0' && q <= U'9';
        if (j == U'-' || j == U'\'' || j == 0x2019 || j == U'!' || j == U'&' || j == U'+')
            return IsAlnumCp(p) && IsAlnumCp(q);
        return false;
    };

    while (i < n) {
        while (i < n && IsSpaceCp(input[i])) ++i;
        if (i >= n) break;
        char32_t c = input[i];

        if (c == U'"') {
            ++i;
            std::u32string s;
            while (i < n && input[i] != U'"') {
                if (input[i] == U'\\' && i + 1 < n) ++i;
                s += input[i++];
            }
            if (i < n) ++i; // closing quote
            toks.push_back({TokKind::Quoted, Utf8Encode(s)});
            continue;
        }

        if (c == U':') { toks.push_back({TokKind::Colon,  ":"}); ++i; continue; }
        if (c == U'(') { toks.push_back({TokKind::LParen, "("}); ++i; continue; }
        if (c == U')') { toks.push_back({TokKind::RParen, ")"}); ++i; continue; }
        if (c == U'=') { toks.push_back({TokKind::Eq,     "="}); ++i; continue; }

        if (c == U'-') {
            // "-live" or "-explicit:true" at the start of a word excludes it; elsewhere it is a range dash.
            bool atStart = i == 0 || IsSpaceCp(input[i - 1]) || input[i - 1] == U'(';
            if (atStart && i + 1 < n && IsWordCp(input[i + 1]) && !(input[i + 1] >= U'0' && input[i + 1] <= U'9')) {
                toks.push_back({TokKind::Not, "NOT", true}); ++i; continue;
            }
            toks.push_back({TokKind::Dash, "-"}); ++i; continue;
        }

        if (c == U'>') {
            if (i + 1 < n && input[i+1] == U'=') { toks.push_back({TokKind::Gte, ">="}); i += 2; }
            else                                    { toks.push_back({TokKind::Gt,  ">"});  ++i; }
            continue;
        }
        if (c == U'<') {
            if (i + 1 < n && input[i+1] == U'=') { toks.push_back({TokKind::Lte, "<="}); i += 2; }
            else                                    { toks.push_back({TokKind::Lt,  "<"});  ++i; }
            continue;
        }
        if (c == U'&' && i + 1 < n && input[i+1] == U'&') { toks.push_back({TokKind::And, "AND", true}); i += 2; continue; }
        if (c == U'|' && i + 1 < n && input[i+1] == U'|') { toks.push_back({TokKind::Or,  "OR", true});  i += 2; continue; }
        if (c == U'!' && i + 1 < n && IsWordCp(input[i + 1])) { toks.push_back({TokKind::Not, "NOT", true}); ++i; continue; }

        if (IsWordCp(c)) {
            std::u32string w;
            while (i < n && (IsWordCp(input[i]) || joiner(i))) w += input[i++];
            std::string key = FoldKey(Utf8Encode(w));
            if (key == "and" || key == "y") toks.push_back({TokKind::And, Utf8Encode(w)});
            else if (key == "or" || key == "o") toks.push_back({TokKind::Or, Utf8Encode(w)});
            else if (key == "not") toks.push_back({TokKind::Not, Utf8Encode(w)});
            else toks.push_back({TokKind::Word, Utf8Encode(w)});
            continue;
        }

        ++i; // anything else (stray punctuation, a lone '&', commas) only separates words
    }

    toks.push_back({TokKind::Eof, ""});
    return toks;
}

// ── Natural phrases, rewritten into the explicit syntax before parsing ────────
// "más de 3 min" becomes  duration:>"3 min";  "entre 3 y 5 min"  becomes  duration:"3"-"5 min";  "desde 2010" becomes
// year:>=2010;  "hires" becomes  hires:true.  Only whole, unmistakable phrases are rewritten, and never inside quotes
// or in the value of a field.

enum class Accepts { Duration, Year, Both };
struct Phrase { const char* words; const char* op; Accepts accepts; };

const Phrase kPhrases[] = {
    {"mas de", ">", Accepts::Duration}, {"mas que", ">", Accepts::Duration}, {"mayor de", ">", Accepts::Duration},
    {"mayor que", ">", Accepts::Duration}, {"mayor a", ">", Accepts::Duration},
    {"superior a", ">", Accepts::Duration}, {"over", ">", Accepts::Duration}, {"more than", ">", Accepts::Duration},
    {"longer than", ">", Accepts::Duration}, {"above", ">", Accepts::Duration},
    {"greater than", ">", Accepts::Duration},
    {"al menos", ">=", Accepts::Duration}, {"at least", ">=", Accepts::Duration}, {"minimo de", ">=", Accepts::Duration},
    {"menos de", "<", Accepts::Duration}, {"menos que", "<", Accepts::Duration}, {"menor de", "<", Accepts::Duration},
    {"menor que", "<", Accepts::Duration}, {"menor a", "<", Accepts::Duration},
    {"inferior a", "<", Accepts::Duration}, {"under", "<", Accepts::Duration}, {"less than", "<", Accepts::Duration},
    {"shorter than", "<", Accepts::Duration}, {"below", "<", Accepts::Duration},
    {"como maximo", "<=", Accepts::Duration}, {"maximo de", "<=", Accepts::Duration},
    {"at most", "<=", Accepts::Duration},
    {"cerca de", ":", Accepts::Duration}, {"alrededor de", ":", Accepts::Duration}, {"aprox", ":", Accepts::Duration},
    {"aproximadamente", ":", Accepts::Duration}, {"about", ":", Accepts::Duration},
    {"around", ":", Accepts::Duration}, {"approx", ":", Accepts::Duration},
    {"approximately", ":", Accepts::Duration},
    {"desde", ">=", Accepts::Year}, {"since", ">=", Accepts::Year}, {"from", ">=", Accepts::Year},
    {"despues de", ">", Accepts::Year}, {"after", ">", Accepts::Year},
    {"antes de", "<", Accepts::Year}, {"before", "<", Accepts::Year},
    {"hasta", "<=", Accepts::Both}, {"until", "<=", Accepts::Both}, {"up to", "<=", Accepts::Both},
};

bool IsValueKind(TokKind k) {
    return k == TokKind::Colon || k == TokKind::Gt || k == TokKind::Lt || k == TokKind::Gte || k == TokKind::Lte ||
           k == TokKind::Eq || k == TokKind::Dash;
}

// Words that name a unit when they follow a number ("3 min", "2 horas"). Single letters are not accepted spaced.
bool IsUnitWord(const std::string& w) { return w.size() >= 2 && duration::unit_seconds(w) > 0; }

// A number glued to its unit: 3m, 3min, 1h30m, 1.5h, 90s.
bool IsCompactTime(const std::string& w) {
    if (w.empty() || w[0] < '0' || w[0] > '9') return false;
    duration::Parsed p;
    return duration::parse(w, p) && p.has_unit && w.find(':') == std::string::npos;
}

bool IsNumberWord(const std::string& w) {
    if (w.empty()) return false;
    bool dot = false;
    for (char c : w) {
        if (c >= '0' && c <= '9') continue;
        if ((c == '.' || c == ',') && !dot) { dot = true; continue; }
        return false;
    }
    return w[0] != '.' && w[0] != ',' && w.back() != '.' && w.back() != ',';
}

// Reads a time value at tokens[i]: "3m", "1h30m", "3 min", "1 hora 30 minutos". `allowBare` also accepts a lone
// number ("3" in "entre 3 y 5 min"). Returns how many tokens it used (0 = none) and the text to hand to duration::parse.
size_t ReadTime(const std::vector<Token>& t, size_t i, bool allowBare, std::string& value) {
    auto word = [&](size_t k) -> const Token* { return k < t.size() && t[k].kind == TokKind::Word ? &t[k] : nullptr; };
    const Token* a = word(i);
    if (!a) return 0;
    size_t used = 0;
    value.clear();
    if (IsCompactTime(a->val)) {
        value = a->val;
        used = 1;
        while (word(i + used) && IsCompactTime(t[i + used].val)) { value += " " + t[i + used].val; ++used; }
        return used;
    }
    if (IsNumberWord(a->val)) {
        const Token* u = word(i + 1);
        if (u && IsUnitWord(u->val)) {
            value = a->val + " " + u->val;
            used = 2;
            for (;;) {
                size_t k = i + used;
                if (k < t.size() && t[k].kind == TokKind::And && !t[k].sym) ++k;   // "1 hora y 30 minutos"
                const Token* n2 = word(k);
                const Token* u2 = word(k + 1);
                if (n2 && u2 && IsNumberWord(n2->val) && IsUnitWord(u2->val)) {
                    value += " " + n2->val + " " + u2->val;
                    used = k + 2 - i;
                } else break;
            }
            return used;
        }
        if (allowBare) { value = a->val; return 1; }
    }
    return 0;
}

std::vector<Token> Rewrite(const std::vector<Token>& in) {
    std::vector<Token> out;
    const size_t n = in.size();
    size_t i = 0;

    auto key = [&](size_t k) -> std::string {
        return (k < n && in[k].kind == TokKind::Word) ? FoldKey(in[k].val) : std::string();
    };
    auto emit = [&](const std::string& field, const std::string& op, const std::string& value) {
        out.push_back({TokKind::Word, field});
        out.push_back({TokKind::Colon, ":"});
        if (op == ">") out.push_back({TokKind::Gt, ">"});
        else if (op == ">=") out.push_back({TokKind::Gte, ">="});
        else if (op == "<") out.push_back({TokKind::Lt, "<"});
        else if (op == "<=") out.push_back({TokKind::Lte, "<="});
        out.push_back({value.find(' ') == std::string::npos ? TokKind::Word : TokKind::Quoted, value});
    };
    auto emitRange = [&](const std::string& field, const std::string& a, const std::string& b) {
        out.push_back({TokKind::Word, field});
        out.push_back({TokKind::Colon, ":"});
        out.push_back({TokKind::Quoted, a});
        out.push_back({TokKind::Dash, "-"});
        out.push_back({TokKind::Quoted, b});
    };

    while (i < n) {
        const Token& t = in[i];
        const bool plainWord = t.kind == TokKind::Word && !(!out.empty() && IsValueKind(out.back().kind)) &&
                               !(i + 1 < n && in[i + 1].kind == TokKind::Colon);
        if (!plainWord) { out.push_back(t); ++i; continue; }

        // Phrase + value: "más de 3 min", "since 2010", "hasta 90 segundos"
        bool done = false;
        for (const Phrase& p : kPhrases) {
            std::vector<std::string> pw;
            for (const char* q = p.words;;) {
                const char* sp = q;
                while (*sp && *sp != ' ') ++sp;
                pw.emplace_back(q, sp - q);
                if (!*sp) break;
                q = sp + 1;
            }
            bool ok = true;
            for (size_t w = 0; w < pw.size(); ++w) if (key(i + w) != pw[w]) { ok = false; break; }
            if (!ok) continue;
            const size_t j = i + pw.size();
            std::string value;
            if (p.accepts != Accepts::Year) {
                if (size_t used = ReadTime(in, j, false, value)) {
                    emit("duration", p.op, value);
                    i = j + used;
                    done = true;
                    break;
                }
            }
            if (p.accepts != Accepts::Duration && j < n && in[j].kind == TokKind::Word && IsYearWord(in[j].val)) {
                emit("year", p.op, in[j].val);
                i = j + 1;
                done = true;
                break;
            }
        }
        if (done) continue;

        // "entre 3 y 5 min", "between 2000 and 2010"
        const std::string k0 = key(i);
        if (k0 == "entre" || k0 == "between") {
            const size_t j = i + 1;
            std::string v1;
            size_t u1 = ReadTime(in, j, true, v1);
            size_t k = j + u1;
            bool conn = u1 && k < n && ((in[k].kind == TokKind::And && !in[k].sym) ||
                                        (in[k].kind == TokKind::Word && (key(k) == "a" || key(k) == "to")));
            if (conn) {
                ++k;
                if (IsYearWord(v1) && k < n && in[k].kind == TokKind::Word && IsYearWord(in[k].val)) {
                    emitRange("year", v1, in[k].val);
                    i = k + 1;
                    continue;
                }
                std::string v2;
                size_t u2 = ReadTime(in, k, false, v2);
                if (u2) {
                    emitRange("duration", v1, v2);
                    i = k + u2;
                    continue;
                }
            }
        }

        // A time on its own: "3 min", "3m", "1h30m" mean "about that long". A bare "90s" is left alone: "80s", "90s"
        // are decades of music.
        {
            std::string value;
            if (size_t used = ReadTime(in, i, false, value)) {
                bool seconds_only = used == 1 && !value.empty() && value.back() == 's' && AllDigits(value.substr(0, value.size() - 1));
                if (!seconds_only) {
                    emit("duration", ":", value);
                    i += used;
                    continue;
                }
            }
        }

        // Flags
        const std::string k1 = key(i);
        if (k1 == "hires" || k1 == "hi res" || k1 == "altares" || (k1 == "alta" && key(i + 1) == "resolucion")) {
            emit("hires", ":", "true");
            i += (k1 == "alta") ? 2 : 1;
            continue;
        }
        if (k1 == "explicit" || k1 == "explicito" || k1 == "explicita" || k1 == "explicitos") {
            emit("explicit", ":", "true");
            ++i;
            continue;
        }

        out.push_back(t);
        ++i;
    }
    return out;
}

// ── Recursive-descent parser ─────────────────────────────────────────────────
//   expr    := or_expr
//   or_expr := and_expr (OR and_expr)*
//   and_expr:= not_expr (AND? not_expr)*     AND is implicit between neighbours
//   not_expr:= NOT not_expr | atom
//   atom    := '(' expr ')' | filter | term
//   filter  := FIELD ':' op? value (value-words...)? (range)?
//              a text value keeps taking plain words until the next field, a symbol operator, a parenthesis or the end

struct Parser {
    std::vector<Token> toks;
    size_t pos = 0;
    int depth = 0;   // nesting of '(' and chained NOTs; beyond kMaxDepth they are plain separators

    static constexpr int kMaxDepth = 64;

    Token& cur() { return toks[pos]; }
    Token consume() { return toks[pos++]; }
    bool at(TokKind k) { return cur().kind == k; }
    bool atValue() { return at(TokKind::Word) || at(TokKind::Quoted); }
    bool atAtomStart() {
        return at(TokKind::Word) || at(TokKind::Quoted) || at(TokKind::LParen) || at(TokKind::Not);
    }
    // toks[k] is a field name followed by ':'.
    bool fieldAt(size_t k) const {
        return k + 1 < toks.size() && toks[k].kind == TokKind::Word && toks[k + 1].kind == TokKind::Colon &&
               !CanonicalField(toks[k].val).empty();
    }

    std::unique_ptr<QueryNode> parseExpr() { return parseOr(); }

    std::unique_ptr<QueryNode> parseOr() {
        auto node = parseAnd();
        while (at(TokKind::Or)) {
            consume();
            auto rhs = parseAnd();
            auto n = std::make_unique<QueryNode>();
            n->kind = NodeKind::Or;
            n->left = std::move(node);
            n->right = std::move(rhs);
            node = std::move(n);
        }
        return node;
    }

    std::unique_ptr<QueryNode> parseAnd() {
        auto node = parseNot();
        while (!at(TokKind::Eof) && !at(TokKind::Or) && !at(TokKind::RParen)) {
            if (at(TokKind::And)) consume();
            // Stray operators and dashes ("Artist - Title") only separate words.
            while (IsValueKind(cur().kind) && !at(TokKind::Eof)) consume();
            if (!atAtomStart()) break;
            auto rhs = parseNot();
            auto n = std::make_unique<QueryNode>();
            n->kind = NodeKind::And;
            n->left = std::move(node);
            n->right = std::move(rhs);
            node = std::move(n);
        }
        return node;
    }

    std::unique_ptr<QueryNode> parseNot() {
        if (at(TokKind::Not)) {
            consume();
            if (depth >= kMaxDepth) return parseAtom();   // absurdly many NOTs in a row: stop nesting
            ++depth;
            auto n = std::make_unique<QueryNode>();
            n->kind = NodeKind::Not;
            n->left = parseNot();
            --depth;
            return n;
        }
        return parseAtom();
    }

    // Takes the plain words that continue a text value: "artist:Miles Davis year:1959" -> "Miles Davis". The words
    // y / and / or / o / not stay part of a name ("Simon y Garfunkel") unless they lead into another field.
    void absorbWords(std::string& value) {
        for (;;) {
            if (at(TokKind::Word) && !fieldAt(pos)) {
                value += " " + consume().val;
                continue;
            }
            bool connector = (at(TokKind::And) || at(TokKind::Or) || at(TokKind::Not)) && !cur().sym;
            if (connector && pos + 1 < toks.size() && toks[pos + 1].kind == TokKind::Word && !fieldAt(pos + 1)) {
                value += " " + consume().val;
                value += " " + consume().val;
                continue;
            }
            break;
        }
    }

    std::unique_ptr<QueryNode> parseAtom() {
        if (at(TokKind::LParen)) {
            consume();
            if (depth >= kMaxDepth) return std::make_unique<QueryNode>();   // too deep: the parenthesis only separates
            ++depth;
            auto n = parseExpr();
            --depth;
            if (at(TokKind::RParen)) consume();
            return n;
        }

        if (at(TokKind::Word) && pos + 1 < toks.size() && toks[pos + 1].kind == TokKind::Colon) {
            const std::string field = CanonicalField(cur().val);
            if (field.empty()) {
                // "Star Wars: A New Hope": a colon after a word that is not a field is just text.
                auto n = std::make_unique<QueryNode>();
                n->kind = NodeKind::Term;
                n->term = consume().val;
                consume(); // the colon
                return n;
            }
            consume(); // field
            consume(); // colon

            auto n = std::make_unique<QueryNode>();
            n->kind = NodeKind::Filter;
            n->filter.field = field;

            if (at(TokKind::Gt))       { n->filter.op = ">";  consume(); }
            else if (at(TokKind::Lt))  { n->filter.op = "<";  consume(); }
            else if (at(TokKind::Gte)) { n->filter.op = ">="; consume(); }
            else if (at(TokKind::Lte)) { n->filter.op = "<="; consume(); }
            else if (at(TokKind::Eq))  { n->filter.op = "=";  consume(); }
            else                        { n->filter.op = ":"; }

            const bool numeric = field == "year" || field == "duration";
            // "year:-2010" means up to 2010.
            if (numeric && n->filter.op == ":" && at(TokKind::Dash) && pos + 1 < toks.size() &&
                toks[pos + 1].kind == TokKind::Word) {
                consume();
                n->filter.op = "<=";
            }

            if (atValue()) {
                const bool quoted = at(TokKind::Quoted);
                n->filter.value = consume().val;
                if (!quoted) {
                    if (IsTextField(field)) {
                        absorbWords(n->filter.value);
                    } else if (field == "duration") {
                        // duration:3:30  and  duration:1:02:03
                        auto lastPartDigits = [&]() {
                            size_t c = n->filter.value.rfind(':');
                            return AllDigits(n->filter.value.substr(c == std::string::npos ? 0 : c + 1));
                        };
                        for (int k = 0; k < 2 && lastPartDigits() && at(TokKind::Colon) && pos + 1 < toks.size() &&
                                        toks[pos + 1].kind == TokKind::Word && AllDigits(toks[pos + 1].val); ++k) {
                            consume();
                            n->filter.value += ":" + consume().val;
                        }
                    }
                }
                // "duration:>5 min": a unit written after a space belongs to the number.
                if (field == "duration" && !quoted && at(TokKind::Word) && IsUnitWord(cur().val) &&
                    IsNumberWord(n->filter.value)) {
                    n->filter.value += " " + consume().val;
                }
                // A range written in one word: 2000-2010, 2000..2010, 3-5m.
                if (numeric && n->filter.op == ":" && !quoted) {
                    std::string& v = n->filter.value;
                    size_t cut = v.find("..");
                    size_t cutLen = 2;
                    if (cut == std::string::npos) { cut = v.find('-', 1); cutLen = 1; }
                    if (cut != std::string::npos && cut + cutLen < v.size()) {
                        n->filter.value2 = v.substr(cut + cutLen);
                        v = v.substr(0, cut);
                        n->filter.op = "-";
                    }
                }
                if (numeric && at(TokKind::Dash) && n->filter.op != "-") {
                    consume();
                    if (atValue()) {
                        n->filter.value2 = consume().val;
                        n->filter.op = "-";
                    } else if (n->filter.op == ":") {
                        n->filter.op = ">=";   // "year:2000-" means 2000 and later
                    }
                }
            }
            return n;
        }

        if (atValue()) {
            auto n = std::make_unique<QueryNode>();
            n->kind = NodeKind::Term;
            n->term = consume().val;
            return n;
        }

        // Nothing that can start an atom: consume one token so the caller always advances.
        auto n = std::make_unique<QueryNode>();
        n->kind = NodeKind::Term;
        if (!at(TokKind::Eof) && !at(TokKind::RParen) && !at(TokKind::Or) && !at(TokKind::And)) consume();
        return n;
    }
};

// ── Matching ─────────────────────────────────────────────────────────────────

// The unit text of "5 min" / "5m" ("min" / "m"), or "" when the value has no single trailing unit.
std::string TrailingUnit(const std::string& v) {
    size_t i = 0;
    while (i < v.size() && ((v[i] >= '0' && v[i] <= '9') || v[i] == '.' || v[i] == ',' || v[i] == ' ')) ++i;
    std::string unit = v.substr(i);
    for (char c : unit) if (c >= '0' && c <= '9') return "";
    return unit;
}

bool MatchDuration(const FilterNode& f, int d) {
    duration::Parsed a, b;
    if (f.op == "-") {
        if (!duration::parse(f.value2, b)) return true;
        std::string v1 = f.value;
        if (AllDigits(v1) && b.has_unit) {
            std::string unit = TrailingUnit(f.value2);
            if (!unit.empty()) v1 += " " + unit;   // "3-5 min": the minutes apply to both ends
        }
        if (!duration::parse(v1, a)) return true;
        int lo = std::min(a.secs, b.secs), hi = std::max(a.secs, b.secs);
        return d >= lo && d <= hi;
    }
    if (!duration::parse(f.value, a)) return true;   // not understood: do not hide everything
    if (f.op == ">")  return d >  a.secs;
    if (f.op == "<")  return d <  a.secs;
    if (f.op == ">=") return d >= a.secs;
    if (f.op == "<=") return d <= a.secs;
    if (f.op == ":" && a.has_unit) {                  // "about 3 minutes"
        int tol = std::max(15, a.secs / 10);
        return std::abs(d - a.secs) <= tol;
    }
    return d == a.secs;
}

int ToInt(const std::string& s, bool& ok) {
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    ok = end != s.c_str() && *end == '\0';
    return static_cast<int>(v);
}

bool MatchFilter(const FilterNode& f, const SearchResult& r) {
    const std::string& field = f.field;

    if (field == "title")  return f.op == "=" ? EqualsI(r.title,  f.value) : ContainsI(r.title,  f.value);
    if (field == "artist") return f.op == "=" ? EqualsI(r.artist, f.value) : ContainsI(r.artist, f.value);
    if (field == "album")  return f.op == "=" ? EqualsI(r.album,  f.value) : ContainsI(r.album,  f.value);
    if (field == "genre")  return f.op == "=" ? EqualsI(r.genre,  f.value) : ContainsI(r.genre,  f.value);
    if (field == "label")  return f.op == "=" ? EqualsI(r.label,  f.value) : ContainsI(r.label,  f.value);
    if (field == "type")   return f.op == "=" ? EqualsI(r.type, NormalizeType(f.value))
                                                : ContainsI(r.type, NormalizeType(f.value));
    // `country:` is primarily a *routing* term: SearchController reads it via ExtractCountryHint to pick which
    // account(s) to ask, and tags each row with the account that served it. It also filters here, which makes
    // `country:NZ` meaningful against a multi-country result set. `country:all` means "every account" and passes all.
    if (field == "country") {
        if (EqualsI(f.value, "all")) return true;
        return f.op == "=" ? EqualsI(r.country, f.value) : ContainsI(r.country, f.value);
    }
    if (field == "hires")    return r.hires     == (NormalizeBool(f.value) == "true");
    if (field == "explicit") return r.explicit_ == (NormalizeBool(f.value) == "true");

    if (field == "duration") return MatchDuration(f, r.duration);
    if (field == "year") {
        bool ok1 = false, ok2 = false;
        int a = ToInt(f.value, ok1);
        if (f.op == "-") {
            int b = ToInt(f.value2, ok2);
            if (!ok1 || !ok2) return true;
            return r.year >= std::min(a, b) && r.year <= std::max(a, b);
        }
        if (!ok1) return true;
        if (f.op == ">")  return r.year >  a;
        if (f.op == "<")  return r.year <  a;
        if (f.op == ">=") return r.year >= a;
        if (f.op == "<=") return r.year <= a;
        return r.year == a;
    }
    return true; // unknown field: pass
}

bool TermMatches(const std::string& term, const SearchResult& r) {
    Folded n = Fold(term);
    return ContainsFolded(Fold(r.title), n) || ContainsFolded(Fold(r.artist), n) || ContainsFolded(Fold(r.album), n);
}

// ── Terms for the remote search ─────────────────────────────────────────────

// Every way the query can be satisfied, as lists of name words: AND multiplies the alternatives, OR adds them, NOT
// contributes nothing. "(miles or coltrane) hires" gives {miles} and {coltrane}. Capped so a pathological query stays cheap.
using Alternatives = std::vector<std::vector<std::string>>;
constexpr size_t kMaxAlternatives = 8;

Alternatives Branches(const QueryNode& node) {
    switch (node.kind) {
    case NodeKind::Term:
        return {node.term.empty() ? std::vector<std::string>{} : std::vector<std::string>{node.term}};
    case NodeKind::Filter: {
        const auto& f = node.filter.field;
        if ((f == "artist" || f == "title" || f == "album") && !node.filter.value.empty())
            return {{node.filter.value}};
        return {{}};
    }
    case NodeKind::Not:
        return {{}};
    case NodeKind::Or: {
        Alternatives out = node.left ? Branches(*node.left) : Alternatives{{}};
        Alternatives r = node.right ? Branches(*node.right) : Alternatives{{}};
        out.insert(out.end(), r.begin(), r.end());
        if (out.size() > kMaxAlternatives) out.resize(kMaxAlternatives);
        return out;
    }
    case NodeKind::And: {
        Alternatives a = node.left ? Branches(*node.left) : Alternatives{{}};
        Alternatives b = node.right ? Branches(*node.right) : Alternatives{{}};
        Alternatives out;
        for (const auto& x : a)
            for (const auto& y : b) {
                if (out.size() >= kMaxAlternatives) break;
                std::vector<std::string> m = x;
                m.insert(m.end(), y.begin(), y.end());
                out.push_back(std::move(m));
            }
        return out;
    }
    }
    return {{}};
}

void CollectTypeHints(const QueryNode& node, std::vector<std::string>& out) {
    if (node.kind == NodeKind::Filter && node.filter.field == "type") {
        out.push_back(NormalizeType(node.filter.value));
        return;
    }
    if (node.left)  CollectTypeHints(*node.left,  out);
    if (node.right) CollectTypeHints(*node.right, out);
}

void CollectCountryHints(const QueryNode& node, std::vector<std::string>& out) {
    if (node.kind == NodeKind::Filter && node.filter.field == "country") {
        out.push_back(node.filter.value);
        return;
    }
    if (node.left)  CollectCountryHints(*node.left,  out);
    if (node.right) CollectCountryHints(*node.right, out);
}

// ── Describe ─────────────────────────────────────────────────────────────────

std::string Quote(const std::string& s) { return "\"" + s + "\""; }

std::string DescribeDuration(const std::string& v) {
    duration::Parsed p;
    return duration::parse(v, p) ? duration::format(p.secs) : v;
}

std::string DescribeFilter(const FilterNode& f) {
    const std::string& field = f.field;
    if (field == "hires")    return NormalizeBool(f.value) == "true" ? "hi-res" : "not hi-res";
    if (field == "explicit") return NormalizeBool(f.value) == "true" ? "explicit" : "not explicit";
    if (field == "duration" || field == "year") {
        const bool dur = field == "duration";
        auto show = [&](const std::string& v) { return dur ? DescribeDuration(v) : v; };
        if (f.op == "-") {
            std::string v1 = f.value;
            if (dur && AllDigits(v1)) {
                std::string unit = TrailingUnit(f.value2);
                if (!unit.empty()) v1 += " " + unit;
            }
            return field + " " + show(v1) + " to " + show(f.value2);
        }
        duration::Parsed p;
        const bool about = dur && f.op == ":" && duration::parse(f.value, p) && p.has_unit;
        std::string op = about ? "~" : (f.op == ":" ? "=" : f.op);
        return field + " " + op + " " + show(f.value);
    }
    if (field == "country" || field == "type") return field + " " + f.value;
    return field + (f.op == "=" ? " = " : " ") + Quote(f.value);
}

void FlattenAnd(const QueryNode& n, std::vector<const QueryNode*>& items) {
    if (n.kind == NodeKind::And && n.left && n.right) { FlattenAnd(*n.left, items); FlattenAnd(*n.right, items); }
    else items.push_back(&n);
}

std::string Render(const QueryNode& n) {
    switch (n.kind) {
    case NodeKind::Term:   return n.term.empty() ? "" : Quote(n.term);
    case NodeKind::Filter: return DescribeFilter(n.filter);
    case NodeKind::Not:    return n.left ? "not " + Render(*n.left) : "";
    case NodeKind::Or: {
        std::string a = n.left ? Render(*n.left) : "", b = n.right ? Render(*n.right) : "";
        if (a.empty()) return b;
        if (b.empty()) return a;
        return a + " or " + b;
    }
    case NodeKind::And: {
        std::vector<const QueryNode*> items;
        FlattenAnd(n, items);
        std::vector<std::string> parts;
        std::string words;            // consecutive plain words read as one phrase
        auto flush = [&]() { if (!words.empty()) { parts.push_back(Quote(words)); words.clear(); } };
        for (const QueryNode* it : items) {
            if (it->kind == NodeKind::Term) {
                if (!it->term.empty()) words += (words.empty() ? "" : " ") + it->term;
                continue;
            }
            flush();
            std::string s = Render(*it);
            if (!s.empty()) parts.push_back(s);
        }
        flush();
        std::string out;
        for (const std::string& p : parts) out += (out.empty() ? "" : " \xC2\xB7 ") + p;
        return out;
    }
    }
    return "";
}

} // namespace

// ── Public API ──────────────────────────────────────────────────────────────

QueryNode Parse(const std::string& input) {
    if (input.empty()) { QueryNode n; n.kind = NodeKind::Term; return n; }
    // A search box never needs more than this; the cap keeps the recursive walks over the tree shallow.
    constexpr size_t kMaxQueryBytes = 2048;
    Parser p;
    p.toks = Rewrite(Tokenize(Utf8Decode(input.size() > kMaxQueryBytes ? input.substr(0, kMaxQueryBytes) : input)));
    auto root = p.parseExpr();
    if (root) return std::move(*root);
    QueryNode n; n.kind = NodeKind::Term; return n;
}

bool Match(const QueryNode& node, const SearchResult& r) {
    switch (node.kind) {
    case NodeKind::Term:
        if (node.term.empty()) return true;
        return TermMatches(node.term, r);
    case NodeKind::Filter:
        return MatchFilter(node.filter, r);
    case NodeKind::And:
        return node.left && node.right && Match(*node.left, r) && Match(*node.right, r);
    case NodeKind::Or:
        return node.left && node.right && (Match(*node.left, r) || Match(*node.right, r));
    case NodeKind::Not:
        return node.left && !Match(*node.left, r);
    }
    return true;
}

std::vector<std::string> ExtractSearchTerms(const QueryNode& node) {
    std::vector<std::string> out;
    std::set<std::u32string> seenBranch;
    for (const auto& parts : Branches(node)) {
        std::string joined;
        std::set<std::u32string> seen;
        for (const std::string& p : parts) {
            if (!seen.insert(Fold(p).spaced).second) continue;   // the same words twice add nothing
            joined += (joined.empty() ? "" : " ") + p;
        }
        if (joined.empty() || !seenBranch.insert(Fold(joined).spaced).second) continue;
        out.push_back(joined);
        if (out.size() == 4) break;
    }
    return out;
}

std::string ExtractBaseTerm(const QueryNode& node) {
    auto t = ExtractSearchTerms(node);
    return t.empty() ? "" : t.front();
}

std::string ExtractTypeHint(const QueryNode& node) {
    std::vector<std::string> hints;
    CollectTypeHints(node, hints);
    return hints.empty() ? "" : hints[0];
}

std::string ExtractCountryHint(const QueryNode& node) {
    std::vector<std::string> hints;
    CollectCountryHints(node, hints);
    return hints.empty() ? "" : hints[0];
}

int Score(const QueryNode& node, const SearchResult& r) {
    switch (node.kind) {
    case NodeKind::Term: {
        if (node.term.empty()) return 0;
        Folded n = Fold(node.term);
        if (ContainsFolded(Fold(r.title), n) || ContainsFolded(Fold(r.artist), n)) return 2;
        return ContainsFolded(Fold(r.album), n) ? 1 : 0;
    }
    case NodeKind::Filter:
        return MatchFilter(node.filter, r) ? 1 : 0;
    case NodeKind::And:
    case NodeKind::Or:
        return (node.left ? Score(*node.left, r) : 0) + (node.right ? Score(*node.right, r) : 0);
    case NodeKind::Not:
        return 0;
    }
    return 0;
}

std::string Describe(const QueryNode& node) { return Render(node); }

} // namespace query_dsl
