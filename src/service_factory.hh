#pragma once

// One place to build a kb::QobuzApiService from a stored account. Everything
// that talks to Qobuz — the CLI, the GUI's search, settings and download
// paths — goes through here so they all get the same credential-refresh
// wiring: when Qobuz rejects a rotated app_secret, the service re-scrapes the
// web player and this factory's listener writes the new pair back to
// config.toml.

#include "config.hh"

#include <api/service.hh>

// Namespaced `qobuz` rather than `svc` because `svc` is the conventional
// local variable name for a service throughout this codebase.
namespace qobuz {

// Builds a service for `account` with the credential-refresh listener
// installed. When `authenticate` is true (the default) and the account has a
// stored token, also performs the token login; a login failure is returned as
// an error.
kb::Result<kb::QobuzApiService> make_service(const config::Account &account,
                                             bool authenticate = true);

// Signs in with an e-mail and a password and fills `account` (email, user_id, auth_token, country).
// The account must already carry app_id/app_secret. The password is used for this one request and is
// never stored: only the token that comes back is kept. The token is verified with a second call before
// it is accepted, so a half-valid answer never reaches config.toml. On failure `account` is untouched.
kb::Result<void> login_with_password(config::Account &account, const std::string &email,
                                     const std::string &password);

// PEM bundle every service built here verifies certificates against. Only
// Android needs it: libcurl is built there with CURL_CA_BUNDLE=none, because
// an app cannot read the system trust store, so without a bundle on disk every
// HTTPS request fails verification and nothing works at all. Desktop leaves it
// empty and uses the trust store libcurl was configured with.
//
// Call once at startup, before any other thread exists.
void set_ca_bundle_path(const std::string &path);

} // namespace qobuz
