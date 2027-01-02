#include "library_store.hh"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

#include <api/service.hh>
#include <arc/sha256.hh>
#include <core/credentials.hh>

#ifndef STREAMER_VERSION
#define STREAMER_VERSION "0.1.0"
#endif

namespace fs = std::filesystem;

namespace library_store {

namespace {

std::string read_file(const fs::path &path, bool binary = true) {
    std::ifstream f(path, binary ? (std::ios::binary | std::ios::in) : std::ios::in);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool is_reserved_windows_name(const std::string &stem) {
    std::string u;
    for (char c : stem) u += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u == "CON" || u == "PRN" || u == "AUX" || u == "NUL") return true;
    if (u.size() == 4 && (u.rfind("COM", 0) == 0 || u.rfind("LPT", 0) == 0) &&
        u[3] >= '1' && u[3] <= '9')
        return true;
    return false;
}

void append_utf8_truncated(std::string &out, const std::string &in, size_t max_bytes) {
    size_t end = 0;
    while (end < in.size()) {
        unsigned char c = static_cast<unsigned char>(in[end]);
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (end + len > in.size()) break;
        if (out.size() + len > max_bytes) break;
        out.append(in, end, len);
        end += len;
    }
}

std::string html_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 32);
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c; break;
        }
    }
    return out;
}

bool looks_like_html(const std::string &s) {
    bool has_tag = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '<') {
            // A plausible tag or closing tag; stray comparison symbols are left
            // to the plain-text branch.
            if (i + 1 < s.size() && (std::isalpha(static_cast<unsigned char>(s[i + 1])) ||
                                     s[i + 1] == '/'))
                has_tag = true;
        }
        if (s[i] == '&') {
            size_t j = i + 1;
            while (j < s.size() && std::isalnum(static_cast<unsigned char>(s[j]))) ++j;
            if (j < s.size() && s[j] == ';' && j > i + 1) has_tag = true;
        }
    }
    return has_tag;
}

std::string make_lrc(const arc::json::Value &doc, const std::string &title,
                     const std::string &artist) {
    std::string out;
    if (!title.empty()) out += "[ti:" + title + "]\n";
    if (!artist.empty()) out += "[ar:" + artist + "]\n";
    out += "[by:Streamer / Qobuz]\n";
    const arc::json::Value *lines = doc.find("lines");
    if (!lines || !lines->is_array()) return out;
    for (const arc::json::Value &ln : *lines) {
        if (!ln.is_object()) continue;
        std::string text = ln.value("line", "");
        std::optional<int64_t> start;
        const arc::json::Value *sv = ln.find("start");
        if (sv && sv->is_number()) start = sv->as_int64();
        if (!start) {
            const arc::json::Value *words = ln.find("words");
            if (words && words->is_array() && !words->empty()) {
                const arc::json::Value &w = words->at(0);
                const arc::json::Value *ws = w.find("start");
                if (ws && ws->is_number()) start = ws->as_int64();
            }
        }
        if (start && *start >= 0) {
            int64_t ms = *start;
            int64_t minutes = ms / 60000;
            int64_t seconds = (ms / 1000) % 60;
            int64_t cs = (ms / 10) % 100;
            char ts[32];
            std::snprintf(ts, sizeof ts, "[%02lld:%02lld.%02lld]",
                          static_cast<long long>(minutes),
                          static_cast<long long>(seconds),
                          static_cast<long long>(cs));
            out += ts;
            out += text;
            out += '\n';
        } else {
            out += text;
            out += '\n';
        }
    }
    return out;
}

} // namespace

std::string streamer_version() { return STREAMER_VERSION; }

std::string now_iso8601() {
    std::time_t now = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    return buf;
}

std::string sanitize_component(const std::string &name, const std::string &fallback) {
    std::string clean;
    clean.reserve(name.size());
    for (unsigned char c : name) {
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            clean.push_back('_');
        } else {
            clean.push_back(static_cast<char>(c));
        }
    }
    // Trim leading/trailing ASCII spaces and trailing dots (Windows hostile).
    while (!clean.empty() && (clean.front() == ' ' || clean.front() == '\t')) clean.erase(clean.begin());
    while (!clean.empty() && (clean.back() == ' ' || clean.back() == '\t' || clean.back() == '.')) clean.pop_back();
    if (clean.empty()) clean = fallback;
    if (clean.front() == '.') clean.insert(clean.begin(), '_');
    std::string stem = clean.substr(0, clean.find('.'));
    if (is_reserved_windows_name(stem)) clean.insert(clean.begin(), '_');
    if (clean.size() > 160) {
        std::string prefix;
        append_utf8_truncated(prefix, clean, 150);
        std::string hash = arc::sha256_hex(clean).substr(0, 8);
        clean = prefix + "~" + hash;
    }
    return clean.empty() ? fallback : clean;
}

std::string detect_image_extension(const std::string &bytes) {
    auto starts = [&](const char *sig, size_t n) {
        return bytes.size() >= n && bytes.compare(0, n, sig, n) == 0;
    };
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xD8 &&
        static_cast<unsigned char>(bytes[2]) == 0xFF)
        return ".jpg";
    if (bytes.size() >= 8 && static_cast<unsigned char>(bytes[0]) == 0x89 &&
        bytes.compare(1, 3, "PNG") == 0)
        return ".png";
    if (starts("GIF8", 4)) return ".gif";
    if (bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 &&
        bytes.compare(8, 4, "WEBP") == 0)
        return ".webp";
    return ".img";
}

std::string html_for_description(const std::string &raw) {
    if (raw.empty()) return raw;
    if (looks_like_html(raw)) return raw;
    return "<!doctype html>\n<html><head><meta charset=\"utf-8\"></head>"
           "<body><pre style=\"white-space: pre-wrap; font-family: sans-serif;\">" +
           html_escape(raw) + "</pre></body></html>\n";
}

std::vector<VersionedAsset> scan_versioned_assets(const fs::path &dir, const std::string &kind) {
    std::vector<VersionedAsset> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    const std::string prefix = kind + ".";
    for (const auto &entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        std::string name = entry.path().filename().u8string();
        if (name.size() < 5 || name[0] != 'v') continue;
        size_t i = 1;
        while (i < name.size() && std::isdigit(static_cast<unsigned char>(name[i]))) ++i;
        if (i == 1 || i >= name.size() || name[i] != '_' || name.compare(i + 1, prefix.size(), prefix) != 0)
            continue;
        int version = 0;
        try { version = std::stoi(name.substr(1, i - 1)); } catch (...) { continue; }
        std::string bytes = read_file(entry.path());
        VersionedAsset a;
        a.version = version;
        a.file = name;
        a.sha256 = arc::sha256_hex(bytes);
        out.push_back(std::move(a));
    }
    std::sort(out.begin(), out.end(), [](const VersionedAsset &a, const VersionedAsset &b) {
        if (a.version != b.version) return a.version < b.version;
        return a.file < b.file;
    });
    return out;
}

VersionedAsset store_versioned_asset(const fs::path &dir, const std::string &kind,
                                     const std::string &extension, const std::string &bytes) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::string hash = arc::sha256_hex(bytes);
    auto existing = scan_versioned_assets(dir, kind);
    for (const auto &a : existing) {
        if (a.sha256 == hash) return a;
    }
    int next = 1;
    if (!existing.empty()) next = existing.back().version + 1;
    std::string ext = extension.empty() ? ".bin" : extension;
    for (;;) {
        char name[512];
        std::snprintf(name, sizeof name, "v%03d_%s%s", next, kind.c_str(), ext.c_str());
        fs::path dest = dir / fs::u8path(name);
        if (fs::exists(dest, ec)) { ++next; continue; }
        if (!write_text_file(dest, bytes, true))
            return VersionedAsset{};
        VersionedAsset out;
        out.version = next;
        out.file = name;
        out.sha256 = hash;
        return out;
    }
}

bool load_json_file(const fs::path &path, arc::json::Value &out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = arc::json::Value::parse(ss.str(), false);
    return !out.is_discarded() && out.is_object();
}

bool write_text_file(const fs::path &path, const std::string &text, bool binary) {
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, binary ? (std::ios::binary | std::ios::trunc) : std::ios::trunc);
        if (!f) return false;
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!f) { f.close(); fs::remove(tmp, ec); return false; }
    }
    ec.clear();
    fs::rename(tmp, path, ec);
    if (ec) {
        // Windows refuses rename over an existing file; fall back to remove+rename.
        std::error_code remove_ec;
        fs::remove(path, remove_ec);
        ec.clear();
        fs::rename(tmp, path, ec);
    }
    if (ec) { fs::remove(tmp, ec); return false; }
    return true;
}

bool write_json_file(const fs::path &path, const arc::json::Value &value) {
    return write_text_file(path, value.dump(2) + "\n", false);
}

arc::json::Value generated_by() {
    arc::json::Value g = arc::json::Value::object();
    g["app"] = std::string("Streamer");
    g["version"] = streamer_version();
    g["qobuz_protocol"] = std::string("Qobuz Android ") + kb::kOfficialAppVersion +
                          " (versionCode 26122209)";
    g["qobuz_api_base"] = std::string(kb::kOfficialBaseUrl);
    return g;
}

arc::json::Value make_asset_entry(const VersionedAsset &asset,
                                  const arc::json::Value *old_assets,
                                  const arc::json::Value *extra) {
    arc::json::Value entry = arc::json::Value::object();
    if (old_assets && old_assets->is_array()) {
        for (const auto &o : *old_assets) {
            if (o.is_object() && o.value("file", "") == asset.file) {
                entry = o;
                break;
            }
        }
    }
    entry["version"] = static_cast<int64_t>(asset.version);
    entry["file"] = asset.file;
    entry["sha256"] = asset.sha256;
    if (extra && extra->is_object()) {
        for (const auto &[k, v] : extra->members()) entry[k] = v;
    }
    return entry;
}

namespace {

bool manifest_owner_matches(const fs::path &dir, const char *manifest_name,
                            const char *id_key, const std::string &id_value) {
    arc::json::Value m;
    if (!load_json_file(dir / manifest_name, m)) return false;
    const arc::json::Value *v = m.find(id_key);
    if (!v) return false;
    std::string got;
    if (v->is_string()) got = v->as_string();
    else if (v->is_number()) got = v->dump();
    return got == id_value;
}

} // namespace

fs::path choose_artist_dir(const fs::path &country_dir, const std::string &artist_name, int artist_id) {
    std::string base = sanitize_component(artist_name, artist_id > 0 ? "Unknown Artist" : "Unknown Artist");
    fs::path dir = country_dir / fs::u8path(base);
    std::string id = std::to_string(artist_id);
    std::error_code ec;
    if (!fs::exists(dir, ec) || (artist_id > 0 && manifest_owner_matches(dir, "artist.json", "artist_id", id)))
        return dir;
    for (int n = 1; n < 1000; ++n) {
        std::string suffix = " [" + id + (n == 1 ? "" : "-" + std::to_string(n)) + "]";
        fs::path alt = country_dir / fs::u8path(base + suffix);
        if (!fs::exists(alt, ec)) return alt;
        if (artist_id > 0 && manifest_owner_matches(alt, "artist.json", "artist_id", id)) return alt;
    }
    return dir;
}

fs::path choose_release_dir(const fs::path &artist_dir, const std::string &title,
                            const std::optional<std::string> &version, const std::string &album_id) {
    std::string full = title.empty() ? std::string("Untitled Release") : title;
    if (version && !version->empty()) full += " (" + *version + ")";
    std::string base = sanitize_component(full, "Untitled Release");
    fs::path dir = artist_dir / fs::u8path(base);
    std::error_code ec;
    auto matches = [&](const fs::path &p) {
        return manifest_owner_matches(p, "release.json", "album_id", album_id);
    };
    if (!fs::exists(dir, ec) || matches(dir)) return dir;
    fs::path alt = artist_dir / fs::u8path(base + " [" + sanitize_component(album_id, "release") + "]");
    if (!fs::exists(alt, ec) || matches(alt)) return alt;
    for (int n = 2; n < 1000; ++n) {
        fs::path p = artist_dir / fs::u8path(base + " [" + sanitize_component(album_id, "release") +
                                             "-" + std::to_string(n) + "]");
        if (!fs::exists(p, ec) || matches(p)) return p;
    }
    return dir;
}

std::string track_stem(const kb::Album &album, const kb::Track &track) {
    int disc = track.media_number.value_or(1);
    int media_count = album.media_count.value_or(1);
    int num = track.track_number.value_or(0);
    std::string prefix;
    if (disc > 1 || media_count > 1) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%02d-%02d", disc, num);
        prefix = buf;
    } else if (num > 0) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%02d", num);
        prefix = buf;
    } else {
        prefix = "T" + std::to_string(track.id.value_or(0));
    }
    std::string title = track.title.value_or("Track " + std::to_string(track.id.value_or(0)));
    if (track.version && !track.version->empty()) title += " (" + *track.version + ")";
    std::string clean = sanitize_component(title, "Track " + std::to_string(track.id.value_or(0)));
    std::string stem = prefix + " - " + clean;
    if (stem.size() > 180) {
        std::string shortened;
        append_utf8_truncated(shortened, stem, 170);
        stem = shortened + "~" + arc::sha256_hex(stem).substr(0, 8);
    }
    return stem;
}

void update_library_manifest(const fs::path &root, const std::string &country,
                             const std::string &email, const std::string &user_id) {
    fs::path file = root / "streamer-library.json";
    arc::json::Value doc;
    if (!load_json_file(file, doc)) doc = arc::json::Value::object();
    if (!doc.contains("created_at")) doc["created_at"] = now_iso8601();
    doc["updated_at"] = now_iso8601();
    doc["schema"] = std::string("streamer.library.v1");
    doc["generated_by"] = generated_by();

    arc::json::Value layout = arc::json::Value::object();
    layout["version"] = static_cast<int64_t>(1);
    layout["country_directories"] = std::string("<country-code>/ (e.g. GB, FR, US)");
    layout["artist_files"] = std::string("artist.json, vNNN_artist-photo.<ext>, vNNN_artist-bio.html");
    layout["release_files"] = std::string(
        "release.json, vNNN_release-artwork.<ext>, vNNN_release-description.html, "
        "vNNN_booklet.pdf, <track> - <title>.<ext> (or <disc>-<track> - <title>.<ext> "
        "on multi-disc releases), <same-stem>.lrc, <same-stem>.json");
    layout["versioning"] = std::string(
        "vNNN prefix; ascending; content-hash deduplicated; existing versions are never overwritten");
    layout["metadata"] = std::string(
        "full Qobuz metadata (including raw API JSON) lives in artist.json/release.json; "
        "audio tags carry only track-level fields to avoid repeating album metadata in every file");
    layout["lyrics"] = std::string(
        "<same stem as audio>.lrc (standard timed lyrics) and <same stem as audio>.json (complete raw Qobuz lyrics document)");
    layout["catalog"] = std::string(".streamer/library.db (internal SQLite index; rebuildable from manifests)");
    layout["internal_structure"] = std::string(
        ".streamer/ holds Streamer's SQLite catalog only (.streamer/library.db); "
        "artist.json and release.json are the preserved source of truth and "
        "'streamer library scan' rebuilds the catalog offline from them");
    doc["layout"] = layout;

    arc::json::Value security = arc::json::Value::object();
    security["authentication"] = std::string(
        "Qobuz OAuth2: signed oauth2/login sends the password as MD5 hex and never stores it; "
        "access token + refresh token are used as Bearer credentials");
    security["token_storage"] = std::string(
        "tokens live in Streamer's config.toml outside this library and are intentionally not written here");
    security["request_signing"] = std::string(
        "MD5-signed canonical request parameters (request_ts/request_sig) with the Qobuz Android application secret");
    security["download_encryption"] = std::string(
        "Qobuz DASH segments are AES-CTR encrypted; the media key is AES-CBC encrypted and "
        "decrypted with the HKDF-SHA256 session key derived from session/start infos");
    security["transport"] = std::string(
        "HTTPS with TLS certificate verification (Android uses the bundled CA bundle)");
    doc["security"] = security;

    arc::json::Value countries;
    const arc::json::Value *existing = doc.find("countries");
    if (existing && existing->is_object()) countries = *existing;
    else countries = arc::json::Value::object();
    if (!country.empty()) {
        arc::json::Value c = arc::json::Value::object();
        const arc::json::Value *old = countries.find(country);
        if (old && old->is_object()) c = *old;
        c["country"] = country;
        if (!email.empty()) c["email"] = email;
        if (!user_id.empty()) c["user_id"] = user_id;
        c["path"] = country + "/";
        countries[country] = c;
    }
    doc["countries"] = countries;
    write_json_file(file, doc);
}

std::optional<LyricsSaved> fetch_and_save_lyrics(const kb::QobuzApiService &svc,
                                                 int track_id,
                                                 const fs::path &release_dir,
                                                 const std::string &stem,
                                                 const std::string &track_title,
                                                 const std::string &artist_name) {
    auto url = svc.get_lyrics_url(track_id);
    if (!url.ok()) return std::nullopt;
    auto raw = svc.cdn_get(url.value().lyrics_url);
    if (!raw.ok() || raw.value().status < 200 || raw.value().status >= 300) return std::nullopt;
    const std::string &body = raw.value().body;
    if (body.empty()) return std::nullopt;
    arc::json::Value doc = arc::json::Value::parse(body, false);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;

    std::string json_name = stem + ".json";
    if (!write_text_file(release_dir / fs::u8path(json_name), body, true)) return std::nullopt;

    LyricsSaved out;
    out.ok = true;
    out.json_file = json_name;
    const arc::json::Value *original = doc.find("original");
    const arc::json::Value *translation = doc.find("translation");
    const arc::json::Value *selected = nullptr;
    if (original && original->is_object()) selected = original;
    else if (translation && translation->is_object()) selected = translation;
    if (selected) {
        out.type = selected->value("type", "");
        out.language = selected->value("lang", "");
        std::string lrc = make_lrc(*selected, track_title, artist_name);
        std::string lrc_name = stem + ".lrc";
        if (write_text_file(release_dir / fs::u8path(lrc_name), lrc, false))
            out.lrc_file = lrc_name;
    }
    if (const arc::json::Value *langs = doc.find("translation_langs"); langs && langs->is_array()) {
        for (const auto &l : *langs)
            if (l.is_string()) out.translation_langs.push_back(l.as_string());
    }
    out.writers = doc.value("writers", "");
    if (const arc::json::Value *p = doc.find("publishers"); p && p->is_array())
        out.publishers = *p;
    return out;
}

} // namespace library_store
