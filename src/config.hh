#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace config {

struct Account {
    std::string country;
    std::string email;
    // Legacy web-player credentials; kept for config/backup compatibility.
    // QobuzApi now uses the fixed official application pair, and the GUI no
    // longer asks for these fields.
    std::string app_id;
    std::string app_secret;
    std::string user_id;
    std::string auth_token;
    // OAuth refresh state from the current Qobuz protocol. Optional for
    // accounts that only ever stored a short-lived auth_token; when present,
    // QobuzApi refreshes the access token reactively instead of forcing the
    // user to sign in again. token_expires_at is Unix epoch seconds (0 =
    // unknown).
    std::string refresh_token;
    int64_t     token_expires_at = 0;

    // Health, written back by account::Pool so a dead token costs its 401
    // once rather than on every run. Unix epoch seconds; 0 means "never".
    // These only ever reorder candidates at selection time — the order of
    // [[accounts]] in config.toml is never rewritten, because the GUI and
    // user scripts address accounts positionally (`--account N`) and an
    // index that silently changes meaning between runs is a trap.
    int64_t     last_ok   = 0;
    int64_t     last_fail = 0;
    std::string fail_reason;   // "auth" | "unavailable" | "" — why last_fail
};

struct Settings {
    std::filesystem::path download_dir;
    std::string  quality             = "flac";
    uint32_t     requests_per_minute = 0;
    uint32_t     concurrency         = 8;
    std::string  language;
};

struct Config {
    std::vector<Account> accounts;
    Settings settings;
};

// Where config.toml lives, and where downloads go when config.toml has no
// opinion. Both are normally answered by the environment (APPDATA on Windows,
// XDG_CONFIG_HOME/HOME elsewhere). Android sets neither, and its working
// directory is "/", which is not writable — so on that platform the values
// come down from Java (getFilesDir(), getExternalStorageDirectory()) through
// this, before anything reads or writes a file.
//
// Call once, at startup, before any other thread exists. Empty paths mean
// "ask the environment", which is what every desktop build does.
// `home_dir` is the user's home directory (used for backup/readable files);
// on Android it is the shared external "home" folder, so the tree mirrors
// Linux (~/.config/streamer, ~/Music, ~/streamer-backup.db).
void set_platform_dirs(const std::filesystem::path &config_dir,
                       const std::filesystem::path &download_dir,
                       const std::filesystem::path &home_dir = {});

// The user's home directory: platform-supplied when set (Android), otherwise
// $HOME / %USERPROFILE%, falling back to ".".
std::filesystem::path home_dir();

std::filesystem::path config_path();
Config load();
void   save(const Config &cfg);

// Reload config.toml, write app_id/app_secret into *every* account, save back.
// These are global Qobuz web-player credentials shared by all accounts, not
// per-account secrets. Reload-modify-save rather than mutating a caller's
// Config so a refresh landing on a download worker thread cannot clobber
// unrelated edits; serialized internally, safe to call from any thread.
void persist_app_credentials(const std::string &app_id, const std::string &app_secret);

// Reload-modify-save of one account's health fields (see Account::last_ok).
// Identified by `country` — its stable identity here, the same key --country
// and select_account use — rather than a vector index, because the reload
// hands back a fresh vector whose indices need not line up with the caller's.
// Falls back to `user_id` for an account with no country yet; a no-op when
// both are empty. Same threading contract as persist_app_credentials: the
// account::Pool calls it from whichever thread hit the failure.
void persist_account_health(const std::string &country, const std::string &user_id,
                            int64_t last_ok, int64_t last_fail,
                            const std::string &fail_reason);

// Reload-modify-save of one account's OAuth tokens after a reactive refresh
// or a successful password login (so a rotated refresh token is not lost).
// Matching rule and threading contract are the same as persist_account_health.
void persist_account_tokens(const std::string &country, const std::string &user_id,
                            const std::string &auth_token,
                            const std::string &refresh_token,
                            int64_t token_expires_at);

// Export/import to an arbitrary path (Settings screen's Export/Import
// Accounts) — same TOML shape as the main config file, just not read from
// or written to config_path().
Config load(const std::filesystem::path &path);
void   save(const Config &cfg, const std::filesystem::path &path);

} // namespace config
