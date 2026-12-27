#include "duration.hh"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace duration {

namespace {

// ASCII lower-case with the accents a user may type on the unit words folded away ("mín" -> "min").
std::string fold_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == 0xC3 && i + 1 < s.size()) {   // Latin-1 letters in UTF-8: only the vowels matter for unit words
            unsigned char d = static_cast<unsigned char>(s[i + 1]);
            char r = 0;
            if (d >= 0xA0 && d <= 0xA5) r = 'a';
            else if (d >= 0xA8 && d <= 0xAB) r = 'e';
            else if (d >= 0xAC && d <= 0xAF) r = 'i';
            else if (d >= 0xB2 && d <= 0xB6) r = 'o';
            else if (d >= 0xB9 && d <= 0xBC) r = 'u';
            if (r) { out += r; ++i; continue; }
        }
        out += static_cast<char>(std::tolower(c));
    }
    return out;
}

bool fail(std::string *error, const std::string &msg) {
    if (error) *error = msg;
    return false;
}

bool all_digits(const std::string &s) {
    if (s.empty()) return false;
    for (char c : s) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

} // namespace

int unit_seconds(std::string_view word) {
    const std::string w = fold_ascii(word);
    if (w == "h" || w == "hr" || w == "hrs" || w == "hora" || w == "horas" || w == "hour" || w == "hours") return 3600;
    if (w == "m" || w == "min" || w == "mins" || w == "minuto" || w == "minutos" || w == "minute" || w == "minutes")
        return 60;
    if (w == "s" || w == "sec" || w == "secs" || w == "seg" || w == "segs" || w == "segundo" || w == "segundos" ||
        w == "second" || w == "seconds")
        return 1;
    return 0;
}

std::string format(int secs) {
    if (secs < 0) secs = 0;
    const int h = secs / 3600, m = (secs % 3600) / 60, s = secs % 60;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", h, m, s);
    else       std::snprintf(buf, sizeof buf, "%d:%02d", m, s);
    return buf;
}

bool parse(std::string_view text, Parsed &out, std::string *error) {
    out = Parsed{};
    const std::string s = fold_ascii(text);
    const std::string shown(text);

    // m:ss and h:mm:ss
    if (s.find(':') != std::string::npos) {
        std::vector<std::string> parts;
        std::string cur;
        for (char c : s) {
            if (c == ':') { parts.push_back(cur); cur.clear(); }
            else if (c != ' ') cur += c;
        }
        parts.push_back(cur);
        if (parts.size() < 2 || parts.size() > 3) return fail(error, "invalid duration: " + shown);
        long total = 0;
        for (const std::string &p : parts) {
            if (!all_digits(p) || p.size() > 6) return fail(error, "invalid duration: " + shown);
            total = total * 60 + std::atol(p.c_str());
        }
        out.secs = static_cast<int>(total);
        out.has_unit = true;
        return true;
    }

    // Number-and-unit pairs: "1h30m", "1 hora 30 minutos", "3,5 min", "3m30".
    double total = 0;
    int last_unit = 0;       // seconds per the previous unit, 0 before the first pair
    bool any = false;
    size_t i = 0;
    const size_t n = s.size();
    auto skip_sep = [&]() {
        for (;;) {
            while (i < n && (s[i] == ' ' || s[i] == ',' || s[i] == '+')) {
                // a comma between digits is a decimal comma, handled by the number reader, never here
                ++i;
            }
            // connector words: "y", "and", "e"
            size_t j = i;
            while (j < n && std::isalpha(static_cast<unsigned char>(s[j]))) ++j;
            const std::string w = s.substr(i, j - i);
            if ((w == "y" || w == "and" || w == "e") && j < n && (s[j] == ' ' || std::isdigit(static_cast<unsigned char>(s[j])))) {
                i = j;
                continue;
            }
            break;
        }
    };

    while (true) {
        skip_sep();
        if (i >= n) break;
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return fail(error, "invalid duration: " + shown);

        std::string num;
        bool dot = false;
        while (i < n) {
            const char c = s[i];
            if (std::isdigit(static_cast<unsigned char>(c))) { num += c; ++i; }
            else if ((c == '.' || c == ',') && !dot && i + 1 < n && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
                num += '.'; dot = true; ++i;
            } else break;
        }
        const double value = std::atof(num.c_str());
        while (i < n && s[i] == ' ') ++i;

        size_t j = i;
        while (j < n && std::isalpha(static_cast<unsigned char>(s[j]))) ++j;
        const std::string word = s.substr(i, j - i);

        int mult = 0;
        if (word.empty()) {
            // A bare number: seconds when it is alone, otherwise the unit below the previous one.
            if (!any) mult = 1;
            else if (last_unit == 3600) mult = 60;
            else if (last_unit == 60) mult = 1;
            else return fail(error, "trailing number without unit: " + shown);
        } else {
            mult = unit_seconds(word);
            if (mult == 0) return fail(error, "unknown unit '" + word + "' in: " + shown);
            out.has_unit = true;
            i = j;
        }
        total += value * mult;
        last_unit = mult;
        any = true;
    }

    if (!any) return fail(error, "invalid duration: " + shown);
    out.secs = static_cast<int>(std::llround(total));
    return true;
}

} // namespace duration
