#include "config.hh"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include <toml++/toml.hpp>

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

Config load() { return load(config_path()); }

Config load(const fs::path &path) {
    Config cfg;
    cfg.settings.download_dir = default_download_dir();

    if (!fs::exists(path)) return cfg;

    try {
        auto tbl = toml::parse_file(path.u8string());

        if (auto *arr = tbl.get_as<toml::array>("accounts")) {
            for (auto &elem : *arr) {
                if (auto *t = elem.as_table()) {
                    Account a;
                    a.country    = (*t)["country"   ].value<std::string>().value_or("");
                    a.email      = (*t)["email"      ].value<std::string>().value_or("");
                    a.app_id     = (*t)["app_id"     ].value<std::string>().value_or("");
                    a.app_secret = (*t)["app_secret" ].value<std::string>().value_or("");
                    a.user_id    = (*t)["user_id"    ].value<std::string>().value_or("");
                    a.auth_token = (*t)["auth_token" ].value<std::string>().value_or("");
                    a.refresh_token = (*t)["refresh_token"].value<std::string>().value_or("");
                    a.token_expires_at = (*t)["token_expires_at"].value<int64_t>().value_or(0);
                    // Absent on every config written before failover existed;
                    // 0/"" is the correct "no history yet" state, not an error.
                    a.last_ok     = (*t)["last_ok"    ].value<int64_t>().value_or(0);
                    a.last_fail   = (*t)["last_fail"  ].value<int64_t>().value_or(0);
                    a.fail_reason = (*t)["fail_reason"].value<std::string>().value_or("");
                    cfg.accounts.push_back(std::move(a));
                }
            }
        }

        if (auto *s = tbl.get_as<toml::table>("settings")) {
            std::string dir = (*s)["download_dir"].value<std::string>().value_or("");
            if (!dir.empty()) {
                while (!dir.empty() && (dir.front() == '\'' || dir.front() == '"'))
                    dir.erase(dir.begin());
                while (!dir.empty() && (dir.back()  == '\'' || dir.back()  == '"'))
                    dir.pop_back();
                if (!dir.empty()) cfg.settings.download_dir = fs::u8path(dir);
            }
            cfg.settings.quality             = (*s)["quality"            ].value<std::string>().value_or("flac");
            cfg.settings.requests_per_minute = static_cast<uint32_t>((*s)["requests_per_minute"].value<int64_t>().value_or(0));
            cfg.settings.concurrency         = static_cast<uint32_t>((*s)["concurrency"        ].value<int64_t>().value_or(4));
            cfg.settings.language            = (*s)["language"           ].value<std::string>().value_or("");
        }
    } catch (const toml::parse_error &e) {
        std::fprintf(stderr, "Warning: config parse error: %s\n", e.what());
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
