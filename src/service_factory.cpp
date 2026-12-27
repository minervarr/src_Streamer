#include "service_factory.hh"

namespace qobuz {

// Written once at startup, read-only afterwards; see the header.
static std::string g_ca_bundle_path;

void set_ca_bundle_path(const std::string &path) { g_ca_bundle_path = path; }

kb::Result<kb::QobuzApiService> make_service(const config::Account &account,
                                             bool authenticate) {
    kb::QobuzApiService::Config cfg;
    cfg.app_id        = account.app_id;
    cfg.app_secret    = account.app_secret;
    cfg.ca_bundle_path = g_ca_bundle_path;

    auto res = kb::QobuzApiService::with_credentials(cfg);
    if (!res.ok()) return res.error();

    auto service = res.take();
    // Fires from whichever thread hit the stale secret, download workers
    // included; persist_app_credentials is safe there.
    service.set_credentials_listener(
        [](const std::string &app_id, const std::string &app_secret) {
            config::persist_app_credentials(app_id, app_secret);
        });

    if (authenticate && !account.auth_token.empty()) {
        auto login = service.login_with_token(account.user_id, account.auth_token);
        if (!login.ok()) return login.error();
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
    if (account.app_id.empty() || account.app_secret.empty())
        return kb::auth_error("app_id/app_secret must be set for this account before logging in.");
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

    account.email      = mail;
    account.user_id    = uid;
    account.auth_token = token;
    account.country    = verified.value();
    return {};
}

} // namespace qobuz
