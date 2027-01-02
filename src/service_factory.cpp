#include "service_factory.hh"

#include <ctime>

namespace qobuz {

// Written once at startup, read-only afterwards; see the header.
static std::string g_ca_bundle_path;

static int64_t now_epoch() {
    return static_cast<int64_t>(std::time(nullptr));
}

void set_ca_bundle_path(const std::string &path) { g_ca_bundle_path = path; }

kb::Result<kb::QobuzApiService> make_service(const config::Account &account,
                                             bool authenticate) {
    kb::QobuzApiService::Config cfg;
    // Empty credential fields make QobuzApi use the official application
    // credentials recovered from Qobuz Android 10.4.0.0. Older configs may
    // still carry app_id/app_secret values from the web-player scrape; they
    // are intentionally ignored so the protocol generation stays consistent.
    cfg.ca_bundle_path = g_ca_bundle_path;

    auto res = kb::QobuzApiService::with_credentials(cfg);
    if (!res.ok()) return res.error();

    auto service = res.take();
    // Fires if the library ever has to replace stale application credentials;
    // persist_app_credentials is safe from whichever thread triggered it.
    service.set_credentials_listener(
        [](const std::string &app_id, const std::string &app_secret) {
            config::persist_app_credentials(app_id, app_secret);
        });

    if (authenticate && !account.auth_token.empty()) {
        if (!account.refresh_token.empty()) {
            kb::OAuthTokens tokens;
            tokens.token_type = "Bearer";
            tokens.access_token = account.auth_token;
            tokens.refresh_token = account.refresh_token;
            if (account.token_expires_at > 0) {
                const int64_t left = account.token_expires_at - now_epoch();
                tokens.expires_in = left > 0 ? left : 0;
            }
            service.set_tokens(tokens);
        }

        auto login = service.login_with_token(account.user_id, account.auth_token);
        if (!login.ok()) return login.error();

        // login_with_token() also runs the reactive refresh path when the
        // stored access token has expired. Write a rotated token pair back to
        // config.toml so the next process keeps the refreshed session.
        if (auto tokens = service.tokens()) {
            // Only write when the pair actually rotated (for example after a
            // reactive refresh); the remaining lifetime shrinks on every
            // launch and is not itself a change worth rewriting config.toml
            // for.
            if (tokens->access_token != account.auth_token ||
                tokens->refresh_token != account.refresh_token) {
                const int64_t expires_at =
                    tokens->expires_in && *tokens->expires_in > 0
                        ? now_epoch() + *tokens->expires_in
                        : 0;
                config::persist_account_tokens(account.country, account.user_id,
                                               tokens->access_token,
                                               tokens->refresh_token, expires_at);
            }
        }
    }
    return service;
}

kb::Result<void> login_with_password(config::Account &account, const std::string &email,
                                     const std::string &password) {
    auto trim = [](std::string s) {
        const char *ws = " \t\r\n";
        const size_t a = s.find_first_not_of(ws);
        if (a == std::string::npos) return std::string();
        return s.substr(a, s.find_last_not_of(ws) - a + 1);
    };
    const std::string mail = trim(email);
    if (mail.empty() || mail.find('@') == std::string::npos)
        return kb::auth_error("Enter the e-mail of the account.");
    if (password.empty())
        return kb::auth_error("Enter the password of the account.");

    // authenticate=false: this is a fresh sign-in, not a refresh of the stored token.
    auto made = make_service(account, /*authenticate=*/false);
    if (!made.ok()) return made.error();
    auto svc = made.take();

    auto res = svc.login(mail, password);
    if (!res.ok()) return res.error();
    const std::string token = res.value().first;
    const std::string uid   = std::to_string(res.value().second);

    auto verified = svc.login_with_token(uid, token);
    if (!verified.ok()) return verified.error();

    std::string refresh;
    int64_t expires_at = 0;
    if (auto tokens = svc.tokens()) {
        refresh = tokens->refresh_token;
        if (tokens->expires_in && *tokens->expires_in > 0)
            expires_at = now_epoch() + *tokens->expires_in;
    }

    account.email            = mail;
    account.user_id          = uid;
    account.auth_token       = token;
    account.refresh_token    = refresh;
    account.token_expires_at = expires_at;
    account.country          = verified.value();
    // Keep the legacy config fields in sync with the official application
    // pair so old tools/backups see the credentials actually in use.
    account.app_id           = svc.app_id();
    account.app_secret       = svc.app_secret();
    return {};
}

} // namespace qobuz
