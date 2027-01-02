#include "config.hh"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;

namespace config {

// Set once at startup by platforms whose answer cannot come from the
// environment; see the declaration in config.hh. Plain globals on purpose:
// written before any thread exists, read-only afterwards.
static fs::path g_platform_config_dir;
static fs::path g_platform_download_dir;
static fs::path g_platform_home_dir;

void set_platform_dirs(const fs::path &config_dir, const fs::path &download_dir,
                       const fs::path &home_dir) {
    g_platform_config_dir   = config_dir;
    g_platform_download_dir = download_dir;
    g_platform_home_dir     = home_dir;
}

fs::path home_dir() {
    if (!g_platform_home_dir.empty()) return g_platform_home_dir;
#ifdef _WIN32
    if (const char *p = std::getenv("USERPROFILE")) return fs::path(p);
#else
    if (const char *p = std::getenv("HOME")) return fs::path(p);
#endif
    return fs::path(".");
}

static fs::path config_dir() {
    if (!g_platform_config_dir.empty()) return g_platform_config_dir;
#ifdef _WIN32
    const char *p = std::getenv("APPDATA");
    if (p) return fs::path(p) / "streamer";
    p = std::getenv("USERPROFILE");
    if (p) return fs::path(p) / "AppData" / "Roaming" / "streamer";
    return fs::path(".");
#else
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg) return fs::path(xdg) / "streamer";
    const char *home = std::getenv("HOME");
    if (home) return fs::path(home) / ".config" / "streamer";
    return fs::path(".");
#endif
}

fs::path config_path() { return config_dir() / "config.toml"; }

#ifndef _WIN32
// XDG user-dir lookup: the desktop convention for the user's Music folder.
// Order: XDG_MUSIC_DIR in the environment, then user-dirs.dirs (the spec's
// source of truth), then the xdg-user-dir helper if installed, then the
// hard-coded ~/Music fallback. The directory does not have to exist yet;
// downloads create it when needed.
static std::string expand_xdg_home(std::string value, const char *home) {
    if (!home) return value;
    const std::string h = home;
    auto replace_prefix = [&](const std::string &prefix) {
        if (value.rfind(prefix, 0) == 0) {
            value = h + value.substr(prefix.size());
            return true;
        }
        return false;
    };
    replace_prefix("${HOME}");
    if (!value.empty() && value[0] == '$') replace_prefix("$HOME");
    if (!value.empty() && value[0] == '~' && (value.size() == 1 || value[1] == '/'))
        value = h + value.substr(1);
    return value;
}

static std::string music_dir_from_user_dirs(const char *home) {
    const char *cfg = std::getenv("XDG_CONFIG_HOME");
    fs::path file;
    if (cfg && *cfg) file = fs::path(cfg) / "user-dirs.dirs";
    else if (home && *home) file = fs::path(home) / ".config" / "user-dirs.dirs";
    else return {};
    std::ifstream f(file);
    if (!f) return {};
    std::string line;
    while (std::getline(f, line)) {
        size_t k = 0;
        while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) ++k;
        if (line.compare(k, 12, "XDG_MUSIC_DIR") != 0) continue;
        k += 12;
        while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) ++k;
        if (k >= line.size() || line[k] != '=') continue;
        ++k;
        while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) ++k;
        std::string value = line.substr(k);
        while (!value.empty() && (value.back() == '\r' || value.back() == '\n' ||
                                  value.back() == ' ' || value.back() == '\t'))
            value.pop_back();
        if (value.size() >= 2 &&
            ((value.front() == '"' && value.back() == '"') ||
             (value.front() == '\'' && value.back() == '\'')))
            value = value.substr(1, value.size() - 2);
        if (value.empty()) return {};
        return expand_xdg_home(value, home);
    }
    return {};
}

static std::string music_dir_from_xdg_tool() {
    FILE *pipe = popen("xdg-user-dir MUSIC 2>/dev/null", "r");
    if (!pipe) return {};
    char buf[1024];
    std::string out;
    if (std::fgets(buf, sizeof buf, pipe)) out = buf;
    int status = pclose(pipe);
    if (status != 0) return {};
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' ||
                            out.back() == ' ' || out.back() == '\t'))
        out.pop_back();
    return out;
}
#endif

static fs::path default_download_dir() {
    if (!g_platform_download_dir.empty()) return g_platform_download_dir;
#ifdef _WIN32
    const char *p = std::getenv("USERPROFILE");
    if (p) return fs::path(p) / "Music";
    return fs::path(".");
#else
    const char *home = std::getenv("HOME");
    const fs::path home_music = home ? fs::path(home) / "Music" : fs::path(".");
    if (const char *env = std::getenv("XDG_MUSIC_DIR"); env && *env) {
        fs::path p = fs::u8path(expand_xdg_home(env, home));
        if (!p.empty()) return p;
    }
    std::string from_file = music_dir_from_user_dirs(home);
    if (!from_file.empty()) return fs::u8path(from_file);
    std::string from_tool = music_dir_from_xdg_tool();
    if (!from_tool.empty()) {
        if (!home || from_tool != std::string(home)) return fs::u8path(from_tool);
    }
    return home_music;
#endif
}

namespace {

std::string trim_copy(std::string_view s) {
    size_t begin = 0, end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r'))
        ++begin;
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r'))
        --end;
    return std::string(s.substr(begin, end - begin));
}

// Removes a TOML comment while leaving '#' inside quoted strings alone.
std::string strip_toml_comment(const std::string &line) {
    bool basic = false, literal = false, escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (basic) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') basic = false;
        } else if (literal) {
            if (c == '\'') literal = false;
        } else {
            if (c == '"') basic = true;
            else if (c == '\'') literal = true;
            else if (c == '#') return line.substr(0, i);
        }
    }
    return line;
}

void append_utf8(std::string &out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool parse_basic_string(std::string_view s, size_t &i, std::string &out,
                        std::string &err) {
    ++i;  // opening quote
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (i >= s.size()) {
            err = "unterminated string escape";
            return false;
        }
        const char esc = s[i++];
        switch (esc) {
            case 'b': out.push_back('\b'); break;
            case 't': out.push_back('\t'); break;
            case 'n': out.push_back('\n'); break;
            case 'f': out.push_back('\f'); break;
            case 'r': out.push_back('\r'); break;
            case '"': out.push_back('"');  break;
            case '\\': out.push_back('\\'); break;
            case 'u':
            case 'U': {
                const int digits = (esc == 'u') ? 4 : 8;
                if (i + static_cast<size_t>(digits) > s.size()) {
                    err = "short unicode escape";
                    return false;
                }
                uint32_t cp = 0;
                for (int k = 0; k < digits; ++k) {
                    const char h = s[i++];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                    else {
                        err = "invalid unicode escape";
                        return false;
                    }
                }
                if (cp > 0x10FFFFu) {
                    err = "unicode escape out of range";
                    return false;
                }
                append_utf8(out, cp);
                break;
            }
            default:
                err = "invalid string escape";
                return false;
        }
    }
    err = "unterminated string";
    return false;
}

bool parse_literal_string(std::string_view s, size_t &i, std::string &out,
                          std::string &err) {
    ++i;  // opening quote
    const size_t end = s.find('\'', i);
    if (end == std::string_view::npos) {
        err = "unterminated string";
        return false;
    }
    out.append(s.substr(i, end - i));
    i = end + 1;
    return true;
}

struct TomlValue {
    enum class Kind { String, Integer, Other };
    Kind kind = Kind::Other;
    std::string text;
    int64_t integer = 0;
};

bool parse_toml_value(std::string_view s, TomlValue &value, std::string &err) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (i >= s.size()) {
        err = "missing value";
        return false;
    }

    if (s[i] == '"') {
        if (!parse_basic_string(s, i, value.text, err)) return false;
        value.kind = TomlValue::Kind::String;
    } else if (s[i] == '\'') {
        if (!parse_literal_string(s, i, value.text, err)) return false;
        value.kind = TomlValue::Kind::String;
    } else {
        const size_t start = i;
        while (i < s.size() && s[i] != ' ' && s[i] != '\t') ++i;
        const std::string token(s.substr(start, i - start));
        // Bare decimals (with optional sign and TOML underscores) are the
        // only scalar values this file format stores besides strings.
        bool numeric = !token.empty();
        size_t k = 0;
        if (k < token.size() && (token[k] == '+' || token[k] == '-')) ++k;
        bool has_digit = false;
        for (; k < token.size(); ++k) {
            if (std::isdigit(static_cast<unsigned char>(token[k]))) {
                has_digit = true;
            } else if (token[k] != '_') {
                numeric = false;
                break;
            }
        }
        if (numeric && has_digit) {
            std::string clean;
            for (char c : token)
                if (c != '_') clean.push_back(c);
            try {
                size_t used = 0;
                const long long n = std::stoll(clean, &used, 10);
                if (used == clean.size()) {
                    value.kind = TomlValue::Kind::Integer;
                    value.integer = static_cast<int64_t>(n);
                }
            } catch (const std::exception &) {
                // Out-of-range numeric: leave as Other so typed readers
                // fall back to their defaults, like a wrong-typed TOML value.
            }
        }
        // Booleans, floats, arrays, etc. stay "Other" and are ignored by the
        // keys this config knows about.
    }

    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (i != s.size()) {
        err = "unexpected text after value";
        return false;
    }
    return true;
}

bool parse_toml_key(std::string_view raw, std::string &key, std::string &err) {
    const std::string trimmed = trim_copy(raw);
    if (trimmed.empty()) {
        err = "missing key";
        return false;
    }
    if (trimmed.front() == '"' || trimmed.front() == '\'') {
        std::string_view view(trimmed);
        size_t i = 0;
        const bool ok = trimmed.front() == '"'
            ? parse_basic_string(view, i, key, err)
            : parse_literal_string(view, i, key, err);
        if (!ok) return false;
        while (i < view.size() && (view[i] == ' ' || view[i] == '\t')) ++i;
        if (i != view.size()) {
            err = "unexpected text after key";
            return false;
        }
        return true;
    }
    for (char c : trimmed) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '_' || c == '-')) {
            err = "invalid key";
            return false;
        }
    }
    key = trimmed;
    return true;
}

void apply_account_value(Account &a, const std::string &key, const TomlValue &v) {
    auto str = [&](std::string &dst) {
        if (v.kind == TomlValue::Kind::String) dst = v.text;
    };
    auto integer = [&](int64_t &dst) {
        if (v.kind == TomlValue::Kind::Integer) dst = v.integer;
    };
    if (key == "country")             str(a.country);
    else if (key == "email")          str(a.email);
    else if (key == "app_id")         str(a.app_id);
    else if (key == "app_secret")     str(a.app_secret);
    else if (key == "user_id")        str(a.user_id);
    else if (key == "auth_token")     str(a.auth_token);
    else if (key == "refresh_token")  str(a.refresh_token);
    else if (key == "token_expires_at") integer(a.token_expires_at);
    else if (key == "last_ok")        integer(a.last_ok);
    else if (key == "last_fail")      integer(a.last_fail);
    else if (key == "fail_reason")    str(a.fail_reason);
}

void apply_setting_value(Settings &s, const std::string &key, const TomlValue &v) {
    if (key == "download_dir") {
        if (v.kind != TomlValue::Kind::String) return;
        std::string dir = v.text;
        while (!dir.empty() && (dir.front() == '\'' || dir.front() == '"'))
            dir.erase(dir.begin());
        while (!dir.empty() && (dir.back() == '\'' || dir.back() == '"'))
            dir.pop_back();
        if (!dir.empty()) s.download_dir = fs::u8path(dir);
    } else if (key == "quality") {
        if (v.kind == TomlValue::Kind::String) s.quality = v.text;
    } else if (key == "requests_per_minute") {
        if (v.kind == TomlValue::Kind::Integer)
            s.requests_per_minute = static_cast<uint32_t>(v.integer);
    } else if (key == "concurrency") {
        if (v.kind == TomlValue::Kind::Integer)
            s.concurrency = static_cast<uint32_t>(v.integer);
    } else if (key == "language") {
        if (v.kind == TomlValue::Kind::String) s.language = v.text;
    }
}

// Minimal TOML reader for config.toml / exported account files: the format
// only uses [[accounts]] array tables, a [settings] table, quoted strings and
// decimal integers. Keeping it local avoids fetching a full TOML library.
bool parse_config_toml(const std::string &text, Config &cfg, std::string &err) {
    enum class Section { Root, Accounts, Settings, Other };
    Section section = Section::Root;

    size_t pos = 0;
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }

    size_t lineno = 0;
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        std::string line = nl == std::string::npos
            ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        ++lineno;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        line = trim_copy(strip_toml_comment(line));
        if (line.empty()) continue;

        if (line.front() == '[') {
            if (line.size() >= 4 && line.compare(0, 2, "[[") == 0 &&
                line.compare(line.size() - 2, 2, "]]") == 0) {
                const std::string name =
                    trim_copy(std::string_view(line).substr(2, line.size() - 4));
                if (name == "accounts") {
                    section = Section::Accounts;
                    cfg.accounts.emplace_back();
                } else {
                    section = Section::Other;
                }
            } else if (line.back() == ']') {
                const std::string name =
                    trim_copy(std::string_view(line).substr(1, line.size() - 2));
                if (name == "settings") {
                    section = Section::Settings;
                    // Same defaults toml++ produced when [settings] exists
                    // but a key is absent.
                    cfg.settings.quality = "flac";
                    cfg.settings.requests_per_minute = 0;
                    cfg.settings.concurrency = 4;
                    cfg.settings.language.clear();
                } else {
                    section = Section::Other;
                }
            } else {
                err = "line " + std::to_string(lineno) + ": malformed table header";
                return false;
            }
            continue;
        }

        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            err = "line " + std::to_string(lineno) + ": expected key = value";
            return false;
        }
        std::string key, sub_err;
        if (!parse_toml_key(std::string_view(line).substr(0, eq), key, sub_err)) {
            err = "line " + std::to_string(lineno) + ": " + sub_err;
            return false;
        }
        TomlValue value;
        if (!parse_toml_value(std::string_view(line).substr(eq + 1), value, sub_err)) {
            err = "line " + std::to_string(lineno) + ": " + sub_err;
            return false;
        }
        if (section == Section::Accounts && !cfg.accounts.empty())
            apply_account_value(cfg.accounts.back(), key, value);
        else if (section == Section::Settings)
            apply_setting_value(cfg.settings, key, value);
    }
    return true;
}

}  // namespace

Config load() { return load(config_path()); }

Config load(const fs::path &path) {
    Config cfg;
    cfg.settings.download_dir = default_download_dir();

    if (!fs::exists(path)) return cfg;

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "Warning: config parse error: cannot open %s\n",
                     path.u8string().c_str());
        return cfg;
    }
    std::ostringstream ss;
    ss << f.rdbuf();

    std::string err;
    if (!parse_config_toml(ss.str(), cfg, err)) {
        std::fprintf(stderr, "Warning: config parse error: %s\n", err.c_str());
        Config defaults;
        defaults.settings.download_dir = default_download_dir();
        return defaults;
    }
    return cfg;
}

// Quote a string as a TOML basic string.
static std::string toml_str(const std::string &s) {
    std::string r = "\"";
    for (char c : s) {
        if      (c == '"')  r += "\\\"";
        else if (c == '\\') r += "\\\\";
        else if (c == '\n') r += "\\n";
        else if (c == '\r') r += "\\r";
        else                r += c;
    }
    r += '"';
    return r;
}

void save(const Config &cfg) { save(cfg, config_path()); }

void save(const Config &cfg, const fs::path &path) {
    fs::create_directories(path.parent_path());

    std::ostringstream out;
    for (const auto &a : cfg.accounts) {
        out << "[[accounts]]\n";
        out << "country = "    << toml_str(a.country)    << "\n";
        out << "email = "      << toml_str(a.email)      << "\n";
        out << "app_id = "     << toml_str(a.app_id)     << "\n";
        out << "app_secret = " << toml_str(a.app_secret) << "\n";
        out << "user_id = "    << toml_str(a.user_id)    << "\n";
        out << "auth_token = " << toml_str(a.auth_token) << "\n";
        if (!a.refresh_token.empty())
            out << "refresh_token = " << toml_str(a.refresh_token) << "\n";
        if (a.token_expires_at > 0)
            out << "token_expires_at = " << a.token_expires_at << "\n";
        // Omitted while still at their defaults so a config the user has
        // never had a failure on stays as short as it was before.
        if (a.last_ok)   out << "last_ok = "   << a.last_ok   << "\n";
        if (a.last_fail) out << "last_fail = " << a.last_fail << "\n";
        if (!a.fail_reason.empty())
            out << "fail_reason = " << toml_str(a.fail_reason) << "\n";
        out << "\n";
    }
    out << "[settings]\n";
    out << "download_dir = "        << toml_str(cfg.settings.download_dir.u8string()) << "\n";
    out << "quality = "             << toml_str(cfg.settings.quality)               << "\n";
    out << "requests_per_minute = " << cfg.settings.requests_per_minute             << "\n";
    out << "concurrency = "         << cfg.settings.concurrency                     << "\n";
    if (!cfg.settings.language.empty())
        out << "language = " << toml_str(cfg.settings.language) << "\n";

    std::ofstream f(path);
    if (!f) throw std::runtime_error("Cannot write config: " + path.u8string());
    f << out.str();
}

void persist_app_credentials(const std::string &app_id, const std::string &app_secret) {
    static std::mutex mu;
    std::lock_guard<std::mutex> lock(mu);

    Config cfg = load();
    if (cfg.accounts.empty()) cfg.accounts.push_back({});
    for (auto &a : cfg.accounts) {
        a.app_id     = app_id;
        a.app_secret = app_secret;
    }

    try {
        save(cfg);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "Warning: could not persist refreshed credentials: %s\n",
                     e.what());
    }
}

void persist_account_tokens(const std::string &country, const std::string &user_id,
                            const std::string &auth_token,
                            const std::string &refresh_token,
                            int64_t token_expires_at) {
    if (country.empty() && user_id.empty()) return;

    static std::mutex mu;
    std::lock_guard<std::mutex> lock(mu);

    Config cfg = load();
    for (auto &a : cfg.accounts) {
        bool match = country.empty() ? (a.user_id == user_id) : (a.country == country);
        if (!match) continue;
        if (a.auth_token == auth_token && a.refresh_token == refresh_token &&
            a.token_expires_at == token_expires_at)
            return;
        a.auth_token = auth_token;
        a.refresh_token = refresh_token;
        a.token_expires_at = token_expires_at;
        try {
            save(cfg);
        } catch (const std::exception &e) {
            std::fprintf(stderr, "Warning: could not persist account tokens: %s\n", e.what());
        }
        return;
    }
}

void persist_account_health(const std::string &country, const std::string &user_id,
                            int64_t last_ok, int64_t last_fail,
                            const std::string &fail_reason) {
    if (country.empty() && user_id.empty()) return;

    static std::mutex mu;
    std::lock_guard<std::mutex> lock(mu);

    Config cfg = load();
    for (auto &a : cfg.accounts) {
        bool match = country.empty() ? (a.user_id == user_id) : (a.country == country);
        if (!match) continue;
        a.last_ok     = last_ok;
        a.last_fail   = last_fail;
        a.fail_reason = fail_reason;
        try {
            save(cfg);
        } catch (const std::exception &e) {
            // Health is an optimisation, never correctness — a read-only
            // config must not take the whole run down with it.
            std::fprintf(stderr, "Warning: could not persist account health: %s\n", e.what());
        }
        return;
    }
}

} // namespace config
