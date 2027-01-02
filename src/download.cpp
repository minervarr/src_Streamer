#include "download.hh"
#include "url.hh"
#include "history.hh"
#include "i18n.hh"
#include "library.hh"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <api/service.hh>
#include <config.hh>
#include <core/credentials.hh>
#include <core/json.hh>
#include <core/models.hh>
#include <download/download.hh>
#include <library_store.hh>
#include <metadata/config.hh>

namespace fs = std::filesystem;

namespace dl {

int quality_to_format_id(const std::string &quality) {
    if (quality == "mp3")        return kb::quality::MP3_320;
    if (quality == "flac")       return kb::quality::FLAC_16_44;
    if (quality == "flac-hi")    return kb::quality::FLAC_24_96;
    if (quality == "flac-ultra") return kb::quality::FLAC_24_192;
    return kb::quality::FLAC_16_44;
}

std::string format_id_to_quality(int fmt) {
    switch (fmt) {
        case kb::quality::MP3_320:    return "mp3";
        case kb::quality::FLAC_16_44: return "flac";
        case kb::quality::FLAC_24_96: return "flac-hi";
        case kb::quality::FLAC_24_192:return "flac-ultra";
        default: return "flac";
    }
}

std::string upgrade_cover_url(std::string url) {
    // Only rewrite a genuine trailing size suffix: "_<digits>" at the end of
    // the filename (before the extension, or at the end if extensionless),
    // ignoring any query/fragment. A "600" elsewhere in the path, id, hash or
    // filename is never modified.
    const size_t query = url.find_first_of("?#");
    const size_t end = query == std::string::npos ? url.size() : query;
    if (end == 0) return url;
    const size_t slash = url.rfind('/', end - 1);
    const size_t nameStart = slash == std::string::npos ? 0 : slash + 1;
    if (end <= nameStart) return url;

    size_t dot = url.rfind('.', end - 1);
    if (dot == std::string::npos || dot < nameStart) dot = end;

    size_t us = std::string::npos;
    if (dot > nameStart) us = url.rfind('_', dot - 1);
    if (us == std::string::npos || us < nameStart || us + 1 >= dot) return url;
    for (size_t i = us + 1; i < dot; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(url[i]))) return url;
    }
    return url.substr(0, us + 1) + "org" + url.substr(dot);
}

// ── Progress reporting ──────────────────────────────────────────────────────
// Downloads are big and can be slow when the CDN edge is cold, so the line has
// to keep moving on its own — a counter that only ticks when a whole track
// lands looks identical to a hung process for minutes at a time.

using Clock = std::chrono::steady_clock;

static std::string format_bytes(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ull * 1024 * 1024)
        std::snprintf(buf, sizeof(buf), "%.1f GB", bytes / 1073741824.0);
    else
        std::snprintf(buf, sizeof(buf), "%.1f MB", bytes / 1048576.0);
    return buf;
}

static std::string format_eta(double seconds) {
    if (!(seconds > 0) || seconds > 86400) return "--:--";
    int total = static_cast<int>(seconds + 0.5);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    return buf;
}

namespace {

// Human-readable metadata for one track of a multi-track job, keyed by its
// Qobuz id. Built before the transfer starts (the release manifest already has
// the titles) so progress can say "Track 3 of 12 -- So What" instead of only a
// percentage.
struct TrackProgressInfo {
    int number = 0;          // 1-based position within the job
    std::string title;
};

// Shared by both progress callbacks. Speed is an EWMA over a few seconds
// rather than a cumulative average, so the number reflects what the transfer
// is doing now instead of what it averaged since it started.
struct ProgressMeter {
    std::mutex mtx;
    std::unordered_map<int, std::pair<uint64_t, uint64_t>> per_track;  // id -> {done,total}
    std::unordered_set<int> finished;
    int track_count = 0;
    std::unordered_map<int, TrackProgressInfo> track_info;
    int current_track = 0;
    std::string current_track_title;

    Clock::time_point started = Clock::now();
    Clock::time_point last_sample = Clock::now();
    Clock::time_point last_draw{};
    uint64_t last_bytes = 0;
    double speed = 0.0;      // bytes/sec, smoothed
    bool done_printed = false;

    // With concurrent track workers several tracks are in flight at once.
    // Show the lowest-numbered unfinished track that has already reported, so
    // the label advances in album order instead of flickering with every chunk.
    void refresh_current_track_locked() {
        int best_number = 0;
        const TrackProgressInfo* best = nullptr;
        for (const auto& [id, info] : track_info) {
            if (per_track.find(id) == per_track.end()) continue;
            if (finished.find(id) != finished.end()) continue;
            if (!best || info.number < best_number) {
                best = &info;
                best_number = info.number;
            }
        }
        if (best) {
            current_track = best->number;
            current_track_title = best->title;
        }
    }

    uint64_t downloaded_locked() const {
        uint64_t sum = 0;
        for (const auto &[id, p] : per_track) sum += p.first;
        return sum;
    }

    // Album byte totals are only known for tracks that have started, so scale
    // what is known up to the full track count. Flagged approximate in output.
    uint64_t estimated_total_locked() const {
        uint64_t known = 0;
        size_t seen = 0;
        for (const auto &[id, p] : per_track) {
            if (p.second > 0) { known += p.second; ++seen; }
        }
        if (seen == 0) return 0;
        if (track_count <= 0 || seen >= static_cast<size_t>(track_count)) return known;
        return static_cast<uint64_t>(static_cast<double>(known) / seen * track_count);
    }

    void sample_speed_locked(uint64_t now_bytes) {
        auto now = Clock::now();
        double dt = std::chrono::duration<double>(now - last_sample).count();
        if (dt < 0.25) return;
        double instant = (now_bytes - last_bytes) / dt;
        // ~5s time constant: chunked transfers hand bytes over in burstier
        // clumps than one long stream did, so a shorter window just jitters.
        double alpha = 1.0 - std::exp(-dt / 5.0);
        speed = (speed <= 0.0) ? instant : speed + alpha * (instant - speed);
        last_sample = now;
        last_bytes = now_bytes;
    }

    // Bytes per second over the whole transfer. This is what to print when a
    // download finishes: the live EWMA at that instant is measuring the last
    // few KB dribbling in, which reads as "0.1 MB/s" on an album that just
    // averaged twenty times that.
    double average_speed_locked(uint64_t done_bytes) const {
        double elapsed = std::chrono::duration<double>(Clock::now() - started).count();
        return elapsed > 0 ? done_bytes / elapsed : 0.0;
    }

    // An ETA needs both a settled speed estimate and enough of the transfer
    // done for the extrapolated total to mean anything. "ETA 13:51" on an
    // album that finished seconds later is worse than printing nothing.
    bool eta_is_meaningful_locked(uint64_t done_bytes, uint64_t est_total) const {
        double elapsed = std::chrono::duration<double>(Clock::now() - started).count();
        return elapsed >= 5.0 && speed > 0 && est_total > 0 &&
               done_bytes * 10 >= est_total;   // at least 10% in
    }

    bool should_draw_locked() {
        auto now = Clock::now();
        if (std::chrono::duration<double>(now - last_draw).count() < 0.2) return false;
        last_draw = now;
        return true;
    }
};

// The GUI's sink, if any. Read on every progress callback (i.e. from the
// download worker threads), written once at startup before any download
// exists — the mutex is what makes that "once" safe rather than assumed.
std::mutex g_sink_mtx;
dl::ProgressSink g_sink;

dl::ProgressSink current_sink() {
    std::lock_guard<std::mutex> lk(g_sink_mtx);
    return g_sink;
}

} // namespace

void set_progress_sink(ProgressSink sink) {
    std::lock_guard<std::mutex> lk(g_sink_mtx);
    g_sink = std::move(sink);
}

// Hands a failure to the front end. stderr still gets it too: the CLI is a
// terminal program and this must not change what it prints.
static void report_error(const std::string& what, const std::string& message) {
    std::fprintf(stderr, "%s %s\n", what.c_str(), message.c_str());
    if (auto sink = current_sink()) {
        Progress p;
        p.label = message;
        p.error = message;
        sink(p);
    }
}

// Single track: percentage plus live speed, so a stalled transfer is visible.
static kb::TrackProgressFn single_track_progress(std::string label, std::string title) {
    auto m = std::make_shared<ProgressMeter>();
    m->track_count = 1;
    m->current_track = 1;
    m->current_track_title = title.empty() ? label : title;
    return [m, label](int track_id, uint64_t dl, uint64_t tot) {
        std::lock_guard<std::mutex> lk(m->mtx);
        m->per_track[track_id] = {dl, tot};
        m->sample_speed_locked(dl);
        bool complete = tot > 0 && dl >= tot;
        if (!complete && !m->should_draw_locked()) return;

        if (auto sink = current_sink()) {
            dl::Progress p;
            p.label        = label;
            p.done_tracks  = complete ? 1 : 0;
            p.total_tracks = 1;
            p.current_track = m->current_track;
            p.current_track_title = m->current_track_title;
            p.bytes        = dl;
            p.total_bytes  = tot;
            // The live EWMA at the finish line is measuring the last few KB
            // dribbling in; the average is what actually happened.
            p.speed_bps    = complete ? m->average_speed_locked(dl) : m->speed;
            if (!complete && m->eta_is_meaningful_locked(dl, tot) && m->speed > 0 && tot > dl)
                p.eta_seconds = static_cast<double>(tot - dl) / m->speed;
            p.complete     = complete;
            sink(p);
            return;
        }

        int pct = tot > 0 ? static_cast<int>(dl * 100 / tot) : 0;
        if (complete) {
            std::printf("\r  %3d%%  %s  %.1f MB/s average        ", pct,
                        format_bytes(dl).c_str(), m->average_speed_locked(dl) / 1048576.0);
        } else {
            double remaining = (m->speed > 0 && tot > dl) ? (tot - dl) / m->speed : 0;
            bool show_eta = m->eta_is_meaningful_locked(dl, tot);
            std::printf("\r  %3d%%  %s  %.1f MB/s  ETA %s   ", pct, format_bytes(dl).c_str(),
                        m->speed / 1048576.0,
                        show_eta ? format_eta(remaining).c_str() : "--:--");
        }
        std::fflush(stdout);
        if (complete && !m->done_printed) {
            m->done_printed = true;
            std::printf("\n");
        }
    };
}

// Album: aggregate bytes across every concurrent track, with speed and ETA.
static kb::TrackProgressFn album_progress(int total_tracks, std::string label,
                                          std::unordered_map<int, TrackProgressInfo> track_info) {
    auto m = std::make_shared<ProgressMeter>();
    m->track_count = total_tracks;
    m->track_info = std::move(track_info);
    return [m, label](int track_id, uint64_t dl, uint64_t tot) {
        std::lock_guard<std::mutex> lk(m->mtx);
        m->per_track[track_id] = {dl, tot};
        if (tot > 0 && dl >= tot) m->finished.insert(track_id);
        m->refresh_current_track_locked();

        uint64_t done_bytes = m->downloaded_locked();
        m->sample_speed_locked(done_bytes);

        int n = static_cast<int>(m->finished.size());
        bool complete = n >= m->track_count;
        if (!complete && !m->should_draw_locked()) return;

        uint64_t est = m->estimated_total_locked();

        if (auto sink = current_sink()) {
            dl::Progress p;
            p.label        = label;
            p.done_tracks  = n;
            p.total_tracks = m->track_count;
            p.current_track = m->current_track;
            p.current_track_title = m->current_track_title;
            p.bytes        = done_bytes;
            p.total_bytes  = est;
            p.speed_bps    = complete ? m->average_speed_locked(done_bytes) : m->speed;
            if (!complete && m->eta_is_meaningful_locked(done_bytes, est) &&
                m->speed > 0 && est > done_bytes)
                p.eta_seconds = static_cast<double>(est - done_bytes) / m->speed;
            p.complete     = complete;
            sink(p);
            return;
        }

        if (complete) {
            std::printf("\r  [%2d/%d]  %s  %.1f MB/s average        ", n, m->track_count,
                        format_bytes(done_bytes).c_str(),
                        m->average_speed_locked(done_bytes) / 1048576.0);
        } else {
            double remaining =
                (m->speed > 0 && est > done_bytes) ? (est - done_bytes) / m->speed : 0;
            bool show_eta = m->eta_is_meaningful_locked(done_bytes, est);
            std::printf("\r  [%2d/%d]  %s/%s  %.1f MB/s  ETA %s   ", n, m->track_count,
                        format_bytes(done_bytes).c_str(), format_bytes(est).c_str(),
                        m->speed / 1048576.0,
                        show_eta ? format_eta(remaining).c_str() : "--:--");
        }
        std::fflush(stdout);
        if (complete && !m->done_printed) {
            m->done_printed = true;
            std::printf("\n");
        }
    };
}

static kb::DownloadOptions base_opts(int concurrency, bool embed_metadata,
                                     const std::atomic<bool>* cancel = nullptr) {
    kb::DownloadOptions opts;
    opts.concurrency = concurrency;
    opts.cancel = cancel;
    if (embed_metadata) {
        // The release manifest is the complete metadata record. Track files
        // keep only track-level tags instead of repeating album-level fields
        // (album title, label, genre, dates, UPC, cover...) in every file.
        kb::MetadataConfig meta;
        meta.set(kb::MetadataField::Album, false);
        meta.set(kb::MetadataField::AlbumArtist, false);
        meta.set(kb::MetadataField::Genre, false);
        meta.set(kb::MetadataField::ReleaseDate, false);
        meta.set(kb::MetadataField::ReleaseYear, false);
        meta.set(kb::MetadataField::Label, false);
        meta.set(kb::MetadataField::MediaType, false);
        meta.set(kb::MetadataField::TrackTotal, false);
        meta.set(kb::MetadataField::DiscTotal, false);
        meta.set(kb::MetadataField::CoverArt, false);
        meta.set(kb::MetadataField::Comment, false);
        meta.set(kb::MetadataField::Upc, false);
        meta.set(kb::MetadataField::Url, false);
        opts.metadata = meta;
    }
    return opts;
}

namespace {

arc::json::Value copy_without_key(const arc::json::Value &obj, const char *skip) {
    arc::json::Value out = arc::json::Value::object();
    if (!obj.is_object()) return out;
    for (const auto &[k, v] : obj.members()) {
        if (k == skip) continue;
        out[k] = v;
    }
    return out;
}

std::string raw_name(const arc::json::Value &obj) {
    const auto *n = obj.find("name");
    if (!n) return {};
    if (n->is_string()) return n->as_string();
    if (n->is_object()) {
        const auto *d = n->find("display");
        if (d && d->is_string()) return d->as_string();
        const auto *nn = n->find("name");
        if (nn && nn->is_string()) return nn->as_string();
    }
    return {};
}

std::string raw_image_url(const arc::json::Value &image) {
    if (!image.is_object()) return {};
    for (const char *key : {"mega", "extralarge", "extra_large", "large", "medium", "small", "thumbnail", "url"}) {
        const auto *v = image.find(key);
        if (v && v->is_string() && !v->as_string().empty())
            return upgrade_cover_url(v->as_string());
    }
    return {};
}

arc::json::Value build_asset_group(const fs::path &dir, const char *kind, const char *group,
                                   const arc::json::Value *old_manifest,
                                   const std::map<std::string, arc::json::Value> &meta) {
    const arc::json::Value *old_group = nullptr;
    if (old_manifest && old_manifest->is_object()) {
        const auto *assets = old_manifest->find("assets");
        if (assets && assets->is_object()) {
            const auto *g = assets->find(group);
            if (g && g->is_array()) old_group = g;
        }
    }
    arc::json::Value arr = arc::json::Value::array();
    for (const auto &asset : library_store::scan_versioned_assets(dir, kind)) {
        const arc::json::Value *extra = nullptr;
        auto it = meta.find(asset.file);
        if (it != meta.end()) extra = &it->second;
        arr.push_back(library_store::make_asset_entry(asset, old_group, extra));
    }
    return arr;
}

void collect_asset_records(const arc::json::Value &group, const fs::path &dir,
                           const char *kind, std::vector<library::AssetRecord> &out) {
    if (!group.is_array()) return;
    std::error_code ec;
    for (const auto &e : group) {
        if (!e.is_object()) continue;
        std::string file = e.value("file", "");
        if (file.empty()) continue;
        fs::path abs = dir / fs::u8path(file);
        if (fs::exists(abs, ec)) out.push_back({kind, abs.u8string()});
    }
}

std::string pick_artist_name(const kb::Album &album, const arc::json::Value &raw_album) {
    if (album.artist && album.artist->name && !album.artist->name->empty()) return *album.artist->name;
    if (raw_album.is_object()) {
        if (const auto *a = raw_album.find("artist"); a && a->is_object()) {
            std::string n = raw_name(*a);
            if (!n.empty()) return n;
        }
        if (const auto *a = raw_album.find("artist"); a && a->is_string()) return a->as_string();
    }
    return "Unknown Artist";
}

void save_artist_docs(kb::QobuzApiService &svc,
                      const fs::path &artist_dir,
                      int artist_id,
                      const std::string &fallback_name,
                      bool save_extras,
                      const arc::json::Value &release_entry,
                      std::vector<library::AssetRecord> &out_assets) {
    arc::json::Value old;
    const bool had_old = library_store::load_json_file(artist_dir / "artist.json", old);
    arc::json::Value raw_artist = arc::json::Value::object();
    bool have_raw = false;
    if (artist_id > 0) {
        auto r = svc.get_json("artist/get", {{"artist_id", std::to_string(artist_id)}});
        if (r.ok() && r.value().is_object()) {
            raw_artist = r.take();
            have_raw = true;
        } else if (had_old) {
            if (const auto *q = old.find("qobuz"); q && q->is_object()) {
                raw_artist = *q;
                have_raw = true;
            }
        }
    } else if (had_old) {
        if (const auto *q = old.find("qobuz"); q && q->is_object()) {
            raw_artist = *q;
            have_raw = true;
        }
    }

    std::map<std::string, arc::json::Value> photo_meta, bio_meta;
    if (save_extras && have_raw) {
        const arc::json::Value *bio = raw_artist.find("biography");
        std::string bio_text, bio_lang, bio_source, bio_field;
        if (bio && bio->is_object()) {
            bio_text = bio->value("content", "");
            if (!bio_text.empty()) bio_field = "biography.content";
            if (bio_text.empty()) { bio_text = bio->value("summary", ""); bio_field = "biography.summary"; }
            bio_lang = bio->value("language", "");
            bio_source = bio->value("source", "");
        }
        if (bio_text.empty()) {
            bio_text = raw_artist.value("information", "");
            if (!bio_text.empty()) bio_field = "information";
        }
        if (!bio_text.empty()) {
            std::string html = library_store::html_for_description(bio_text);
            auto asset = library_store::store_versioned_asset(artist_dir, "artist-bio", ".html", html);
            if (!asset.file.empty()) {
                arc::json::Value ex = arc::json::Value::object();
                if (!bio_lang.empty()) ex["language"] = bio_lang;
                if (!bio_source.empty()) ex["source"] = bio_source;
                if (!bio_field.empty()) ex["source_field"] = bio_field;
                ex["format"] = "html";
                bio_meta[asset.file] = ex;
            }
        }
        const arc::json::Value *img = raw_artist.find("image");
        std::string url = (img && img->is_object()) ? raw_image_url(*img) : std::string();
        if (!url.empty()) {
            auto res = svc.cdn_get(url);
            if (res.ok() && res.value().status >= 200 && res.value().status < 300 &&
                !res.value().body.empty()) {
                std::string ext = library_store::detect_image_extension(res.value().body);
                auto asset = library_store::store_versioned_asset(artist_dir, "artist-photo", ext,
                                                                  res.value().body);
                if (!asset.file.empty()) {
                    arc::json::Value ex = arc::json::Value::object();
                    ex["source_url"] = url;
                    photo_meta[asset.file] = ex;
                }
            } else {
                std::fprintf(stderr, "%s artist image: %s\n", i18n::t("warning_could_not_download"),
                             res.ok() ? "HTTP error" : res.error().message.c_str());
            }
        }
    }

    const arc::json::Value *old_ptr = had_old ? &old : nullptr;
    arc::json::Value assets = arc::json::Value::object();
    arc::json::Value photo = build_asset_group(artist_dir, "artist-photo", "photo", old_ptr, photo_meta);
    arc::json::Value biography = build_asset_group(artist_dir, "artist-bio", "biography", old_ptr, bio_meta);
    assets["photo"] = photo;
    assets["biography"] = biography;

    arc::json::Value doc = arc::json::Value::object();
    if (had_old && old.find("created_at")) doc["created_at"] = *old.find("created_at");
    else doc["created_at"] = library_store::now_iso8601();
    doc["updated_at"] = library_store::now_iso8601();
    doc["schema"] = std::string("streamer.artist.v1");
    doc["generated_by"] = library_store::generated_by();
    doc["artist_id"] = static_cast<int64_t>(artist_id);
    std::string name = have_raw ? raw_name(raw_artist) : std::string();
    if (name.empty() && had_old) name = old.value("name", "");
    if (name.empty()) name = fallback_name;
    doc["name"] = name;
    doc["assets"] = assets;

    arc::json::Value releases = arc::json::Value::array();
    if (had_old) {
        if (const auto *rs = old.find("releases"); rs && rs->is_array()) releases = *rs;
    }
    std::string rel_album_id = release_entry.value("album_id", "");
    bool found = false;
    if (!rel_album_id.empty()) {
        for (const auto &r : releases) {
            if (r.is_object() && r.value("album_id", "") == rel_album_id) { found = true; break; }
        }
        if (found) {
            arc::json::Value updated = arc::json::Value::array();
            for (const auto &r : releases) {
                if (r.is_object() && r.value("album_id", "") == rel_album_id) updated.push_back(release_entry);
                else updated.push_back(r);
            }
            releases = updated;
        } else {
            releases.push_back(release_entry);
        }
    }
    doc["releases"] = releases;
    if (have_raw) doc["qobuz"] = raw_artist;
    library_store::write_json_file(artist_dir / "artist.json", doc);

    collect_asset_records(photo, artist_dir, "artist_image", out_assets);
    collect_asset_records(biography, artist_dir, "artist_bio", out_assets);
    std::error_code ec;
    fs::path manifest_path = artist_dir / "artist.json";
    if (fs::exists(manifest_path, ec))
        out_assets.push_back({"artist_manifest", manifest_path.u8string()});
}

} // namespace

static bool download_release(kb::QobuzApiService &svc,
                             const std::string &album_id,
                             const std::optional<int> only_track,
                             const std::string &quality,
                             const std::string &output_dir,
                             const std::string &country,
                             int concurrency,
                             bool save_extras,
                             bool embed_metadata,
                             const std::atomic<bool>* cancel) {
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    int format_id = quality_to_format_id(quality);

    arc::json::Value raw_album;
    auto raw_album_res = svc.get_json("album/get", {{"album_id", album_id}, {"extra", "track_ids"}});
    bool have_raw_album = raw_album_res.ok() && raw_album_res.value().is_object();
    if (have_raw_album) raw_album = raw_album_res.take();

    kb::Album album;
    bool parsed = false;
    if (have_raw_album) {
        try { album = raw_album.get<kb::Album>(); parsed = true; } catch (...) {}
    }
    if (!parsed) {
        auto ar = svc.get_album(album_id, std::string("track_ids"));
        if (!ar.ok()) {
            report_error(i18n::t("error_download"), ar.error().message);
            return false;
        }
        album = ar.take();
    }
    if (!album.id) album.id = album_id;
    if (!have_raw_album) {
        raw_album = arc::json::Value::object();
        raw_album["id"] = album_id;
        if (album.title) raw_album["title"] = *album.title;
        if (album.version) raw_album["version"] = *album.version;
        if (album.duration) raw_album["duration"] = *album.duration;
        if (album.tracks_count) raw_album["tracks_count"] = *album.tracks_count;
    }

    std::vector<int> track_ids;
    if (const auto *ti = raw_album.find("track_ids"); ti && ti->is_array()) {
        for (const auto &v : *ti) if (v.is_number()) track_ids.push_back(static_cast<int>(v.as_int64()));
    }
    if (track_ids.empty()) {
        if (const auto *tr = raw_album.find("tracks"); tr && tr->is_object()) {
            if (const auto *items = tr->find("items"); items && items->is_array()) {
                for (const auto &it : *items) {
                    if (!it.is_object()) continue;
                    const auto *idv = it.find("id");
                    if (idv && idv->is_number()) track_ids.push_back(static_cast<int>(idv->as_int64()));
                }
            }
        }
    }
    if (track_ids.empty() && album.track_ids) track_ids = *album.track_ids;
    if (track_ids.empty() && album.tracks && album.tracks->items) {
        for (const auto &t : *album.tracks->items) if (t && t->id) track_ids.push_back(*t->id);
    }
    if (only_track && std::find(track_ids.begin(), track_ids.end(), *only_track) == track_ids.end())
        track_ids.push_back(*only_track);

    std::string country_clean = library_store::sanitize_component(country.empty() ? "Unknown" : country, "Unknown");
    fs::path root = fs::u8path(output_dir);
    fs::path country_dir = root / fs::u8path(country_clean);
    std::string artist_name = pick_artist_name(album, raw_album);
    int artist_id = (album.artist && album.artist->id) ? *album.artist->id : 0;
    // ID-addressed layout (schema v2): the folder names come from the Qobuz
    // ids, never from raw artist/title text. The manifests keep the names.
    fs::path artist_dir = country_dir / fs::u8path(
        library_store::artist_directory(artist_id, artist_name));
    std::error_code ec;
    fs::create_directories(artist_dir, ec);
    if (ec) {
        report_error(i18n::t("error_download"), "cannot create " + artist_dir.u8string());
        return false;
    }
    fs::path release_dir = artist_dir / fs::u8path(
        library_store::release_directory(album_id, album.title.value_or(""),
                                         album.version ? *album.version : std::string()));
    fs::create_directories(release_dir, ec);
    if (ec) {
        report_error(i18n::t("error_download"), "cannot create " + release_dir.u8string());
        return false;
    }

    arc::json::Value old_manifest;
    const bool had_old_manifest = library_store::load_json_file(release_dir / "release.json", old_manifest);
    std::map<int64_t, const arc::json::Value *> old_track_map;
    if (had_old_manifest) {
        if (const auto *ot = old_manifest.find("tracks"); ot && ot->is_array()) {
            for (const auto &t : *ot) {
                if (!t.is_object()) continue;
                int64_t id = t.value("id", 0LL);
                if (id > 0) old_track_map[id] = &t;
            }
        }
        // If the full album/get response was unavailable this time, keep the
        // previously preserved raw album object instead of overwriting it
        // with the minimal fallback built above.
        if (!have_raw_album) {
            if (const auto *q = old_manifest.find("qobuz"); q && q->is_object())
                raw_album = *q;
        }
    }

    struct TrackPlan {
        int id = 0;
        kb::Track typed;
        arc::json::Value raw_full;
        arc::json::Value raw_stripped;
        std::string stem;
        std::string file;
        int format_id = 0;
        std::string quality;
        std::optional<library_store::LyricsSaved> lyrics;
        bool download_needed = false;
    };
    std::vector<TrackPlan> plans;
    std::set<std::string> used_stems;

    for (int tid : track_ids) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return false;
        arc::json::Value raw_track;
        auto tr = svc.get_json("track/get", {{"track_id", std::to_string(tid)}});
        bool have_raw_track = tr.ok() && tr.value().is_object();
        if (have_raw_track) raw_track = tr.take();
        const arc::json::Value *old_track = nullptr;
        auto old_it = old_track_map.find(tid);
        if (old_it != old_track_map.end() && old_it->second &&
            old_it->second->is_object())
            old_track = old_it->second;
        if (!have_raw_track && old_track) {
            // Re-downloading from a cached/partial response must not discard
            // the complete raw track metadata preserved by the previous run.
            if (const auto *q = old_track->find("qobuz"); q && q->is_object()) {
                raw_track = *q;
                have_raw_track = true;
            }
        }
        kb::Track typed;
        bool parsed_track = false;
        if (have_raw_track) {
            try { typed = raw_track.get<kb::Track>(); parsed_track = true; } catch (...) {}
        }
        if (!parsed_track) {
            auto tt = svc.get_track(tid);
            if (!tt.ok()) continue;
            typed = tt.take();
            if (!have_raw_track) {
                raw_track = arc::json::Value::object();
                raw_track["id"] = tid;
                if (typed.title) raw_track["title"] = *typed.title;
                if (typed.track_number) raw_track["track_number"] = *typed.track_number;
                if (typed.media_number) raw_track["media_number"] = *typed.media_number;
            }
        }
        if (!typed.id) typed.id = tid;

        TrackPlan plan;
        plan.id = tid;
        plan.typed = typed;
        plan.raw_full = raw_track;
        plan.raw_stripped = copy_without_key(raw_track, "album");

        // Track files are named track<track_id>.<ext>; lyrics share the stem.
        plan.stem = library_store::track_stem(tid);
        used_stems.insert(plan.stem);
        if (plan.file.empty()) {
            for (const char *ext : {".m4a", ".flac", ".mp3", ".ogg"}) {
                fs::path candidate = release_dir / fs::u8path(plan.stem + ext);
                if (fs::exists(candidate, ec)) {
                    plan.file = candidate.filename().u8string();
                    plan.format_id = format_id;
                    plan.quality = quality;
                    if (old_track) {
                        std::string f = old_track->value("file", "");
                        if (f == plan.file) {
                            plan.format_id = static_cast<int>(old_track->value(
                                "format_id", static_cast<int64_t>(format_id)));
                            plan.quality = old_track->value("quality", quality);
                        }
                    }
                    break;
                }
            }
        }
        if (plan.file.empty() && (!only_track || plan.id == *only_track))
            plan.download_needed = true;
        plans.push_back(std::move(plan));
    }

    if (only_track) {
        bool found = false;
        for (const auto &p : plans) if (p.id == *only_track) found = true;
        if (!found) return false;
    }

    std::vector<TrackPlan *> to_download;
    for (auto &p : plans) if (p.download_needed) to_download.push_back(&p);

    std::string album_label = album.title.value_or("Album " + album_id);
    // Build track metadata before the transfers start. Progress can then name
    // the track inside an album/EP and use the real track title for a single.
    std::unordered_map<int, TrackProgressInfo> track_progress_info;
    for (size_t i = 0; i < to_download.size(); ++i) {
        TrackProgressInfo info;
        info.number = static_cast<int>(i) + 1;
        info.title = to_download[i]->typed.title.value_or("");
        track_progress_info[to_download[i]->id] = std::move(info);
    }
    std::string single_label = album_label;
    if (only_track || track_ids.size() == 1) {
        const int wanted = only_track ? *only_track : (plans.empty() ? 0 : plans.front().id);
        for (const auto& p : plans) {
            if (p.id == wanted && p.typed.title && !p.typed.title->empty()) {
                single_label = *p.typed.title;
                break;
            }
        }
    }
    kb::TrackProgressFn progress_cb =
        (only_track || track_ids.size() == 1)
            ? single_track_progress(single_label, single_label)
            : album_progress((int)std::max<size_t>(to_download.size(), 1), album_label,
                             std::move(track_progress_info));

    std::atomic<size_t> next_idx{0};
    std::atomic<int> failed{0};
    std::string first_error;
    std::mutex error_mtx;
    auto worker = [&]() {
        for (;;) {
            if (cancel && cancel->load(std::memory_order_relaxed)) return;
            size_t idx = next_idx.fetch_add(1);
            if (idx >= to_download.size()) return;
            TrackPlan &p = *to_download[idx];
            fs::path tmp = release_dir / fs::u8path(".streamer-tmp-" + std::to_string(p.id));
            std::error_code tec;
            fs::remove_all(tmp, tec);
            fs::create_directories(tmp, tec);
            kb::DownloadOptions opts = base_opts(1, embed_metadata, cancel);
            opts.progress = progress_cb;
            auto res = kb::download_track(svc, p.id, format_id, tmp.u8string(), opts);
            if (!res.ok()) {
                {
                    std::lock_guard<std::mutex> lk(error_mtx);
                    if (first_error.empty()) first_error = res.error().message;
                }
                ++failed;
                fs::remove_all(tmp, tec);
                continue;
            }
            fs::path src = fs::u8path(res.value());
            std::string ext = src.extension().u8string();
            if (ext.empty()) ext = ".m4a";
            fs::path dest = release_dir / fs::u8path(p.stem + ext);
            std::error_code rec;
            if (fs::exists(dest, rec)) {
                fs::remove(src, rec);
            } else {
                fs::rename(src, dest, rec);
                if (rec) {
                    std::error_code cec;
                    fs::copy_file(src, dest, fs::copy_options::overwrite_existing, cec);
                    if (cec) {
                        {
                            std::lock_guard<std::mutex> lk(error_mtx);
                            if (first_error.empty()) first_error = "cannot move track file: " + cec.message();
                        }
                        ++failed;
                        fs::remove_all(tmp, tec);
                        continue;
                    }
                    std::error_code ignore; fs::remove(src, ignore);
                }
            }
            fs::remove_all(tmp, tec);
            p.file = dest.filename().u8string();
            p.format_id = format_id;
            p.quality = quality;
        }
    };

    if (!to_download.empty()) {
        int workers = std::max(1, std::min(concurrency, (int)to_download.size()));
        std::vector<std::thread> threads;
        threads.reserve((size_t)workers);
        for (int i = 0; i < workers; ++i) threads.emplace_back(worker);
        for (auto &t : threads) t.join();
    }
    if (failed.load() > 0 && !first_error.empty())
        report_error(i18n::t("error_download"), first_error);

    for (auto &p : plans) {
        if (p.file.empty()) continue;
        bool has_lyrics = true;
        if (const auto *h = p.raw_full.find("has_lyrics"); h && h->is_boolean())
            has_lyrics = h->as_bool();
        if (!has_lyrics) continue;
        std::string performer = (p.typed.performer && p.typed.performer->name) ? *p.typed.performer->name : artist_name;
        auto ls = library_store::fetch_and_save_lyrics(svc, p.id, release_dir, p.stem,
                                                       p.typed.title.value_or(""), performer);
        if (!ls) {
            // Preserve the previous lyrics record when the lyrics endpoint is
            // temporarily unavailable and the referenced files are still here.
            const auto old_it = old_track_map.find(p.id);
            if (old_it != old_track_map.end() && old_it->second) {
                if (const auto *ly = old_it->second->find("lyrics"); ly && ly->is_object()) {
                    library_store::LyricsSaved saved;
                    saved.lrc_file = ly->value("lrc", "");
                    saved.json_file = ly->value("json", "");
                    std::error_code lec;
                    bool lrc_ok = saved.lrc_file.empty() ||
                                  fs::exists(release_dir / fs::u8path(saved.lrc_file), lec);
                    bool json_ok = saved.json_file.empty() ||
                                   fs::exists(release_dir / fs::u8path(saved.json_file), lec);
                    if ((!saved.lrc_file.empty() || !saved.json_file.empty()) &&
                        lrc_ok && json_ok) {
                        saved.ok = true;
                        saved.language = ly->value("language", "");
                        saved.type = ly->value("type", "");
                        saved.writers = ly->value("writers", "");
                        if (const auto *langs = ly->find("translation_langs");
                            langs && langs->is_array()) {
                            for (const auto &l : *langs)
                                if (l.is_string())
                                    saved.translation_langs.push_back(l.as_string());
                        }
                        if (const auto *pubs = ly->find("publishers");
                            pubs && pubs->is_array())
                            saved.publishers = *pubs;
                        ls = std::move(saved);
                    }
                }
            }
        }
        if (ls) p.lyrics = std::move(ls);
    }

    std::map<std::string, arc::json::Value> artwork_meta, desc_meta, booklet_meta;
    if (save_extras) {
        std::string desc;
        if (const auto *d = raw_album.find("description"); d && d->is_string()) desc = d->as_string();
        if (desc.empty() && album.description) desc = *album.description;
        if (!desc.empty()) {
            std::string html = library_store::html_for_description(desc);
            auto asset = library_store::store_versioned_asset(release_dir, "release-description", ".html", html);
            if (!asset.file.empty()) {
                arc::json::Value ex = arc::json::Value::object();
                ex["format"] = "html";
                ex["source"] = "Qobuz album/get description";
                desc_meta[asset.file] = ex;
            }
        }

        std::string art_url;
        if (const auto *img = raw_album.find("image"); img && img->is_object())
            art_url = raw_image_url(*img);
        if (art_url.empty() && album.image) {
            const kb::Image &im = *album.image;
            for (const auto *pc : {&im.mega, &im.extra_large, &im.large, &im.medium, &im.small}) {
                if (pc && pc->has_value()) { art_url = upgrade_cover_url(pc->value()); break; }
            }
            if (art_url.empty() && im.url) art_url = im.url.value();
        }
        if (!art_url.empty()) {
            auto res = svc.cdn_get(art_url);
            if (res.ok() && res.value().status >= 200 && res.value().status < 300 &&
                !res.value().body.empty()) {
                std::string ext = library_store::detect_image_extension(res.value().body);
                auto asset = library_store::store_versioned_asset(release_dir, "release-artwork", ext,
                                                                  res.value().body);
                if (!asset.file.empty()) {
                    arc::json::Value ex = arc::json::Value::object();
                    ex["source_url"] = art_url;
                    ex["role"] = "album artwork";
                    artwork_meta[asset.file] = ex;
                }
            } else {
                std::fprintf(stderr, "%s release artwork: %s\n", i18n::t("warning_could_not_download"),
                             res.ok() ? "HTTP error" : res.error().message.c_str());
            }
        }

        std::string goody_id, goody_name, goody_url;
        if (const auto *gs = raw_album.find("goodies"); gs && gs->is_array()) {
            for (const auto &g : *gs) {
                if (!g.is_object()) continue;
                std::string url = g.value("original_url", "");
                if (url.empty()) url = g.value("url", "");
                int fmt = static_cast<int>(g.value("file_format_id", int64_t(0)));
                bool is_pdf = (fmt == 21) || (url.size() >= 4 && url.compare(url.size() - 4, 4, ".pdf") == 0);
                if (!is_pdf || url.empty()) continue;
                if (const auto *idv = g.find("id"); idv && idv->is_number())
                    goody_id = std::to_string(idv->as_int64());
                goody_name = g.value("name", "");
                goody_url = url;
                break;
            }
        }
        if (!goody_url.empty()) {
            std::vector<uint8_t> pdf;
            bool have_pdf = false;
            if (!goody_id.empty()) {
                auto b = svc.download_booklet(album, goody_id, true);
                if (b.ok()) { pdf = b.value().pdf; have_pdf = true; }
            }
            if (!have_pdf) {
                auto res = svc.cdn_get(goody_url);
                if (res.ok() && res.value().status >= 200 && res.value().status < 300 &&
                    res.value().body.size() >= 5 && res.value().body.compare(0, 5, "%PDF-") == 0) {
                    pdf.assign(res.value().body.begin(), res.value().body.end());
                    have_pdf = true;
                }
            }
            if (have_pdf && !pdf.empty()) {
                std::string bytes(reinterpret_cast<const char *>(pdf.data()), pdf.size());
                auto asset = library_store::store_versioned_asset(release_dir, "booklet", ".pdf", bytes);
                if (!asset.file.empty()) {
                    arc::json::Value ex = arc::json::Value::object();
                    if (!goody_id.empty()) ex["goody_id"] = goody_id;
                    if (!goody_name.empty()) ex["name"] = goody_name;
                    ex["source_url"] = goody_url;
                    booklet_meta[asset.file] = ex;
                }
            } else {
                std::fprintf(stderr, "%s booklet\n", i18n::t("warning_could_not_download"));
            }
        }
    }

    const arc::json::Value *old_ptr = had_old_manifest ? &old_manifest : nullptr;
    arc::json::Value artwork = build_asset_group(release_dir, "release-artwork", "artwork", old_ptr, artwork_meta);
    arc::json::Value descriptions = build_asset_group(release_dir, "release-description", "description", old_ptr, desc_meta);
    arc::json::Value booklets = build_asset_group(release_dir, "booklet", "booklet", old_ptr, booklet_meta);
    arc::json::Value assets_obj = arc::json::Value::object();
    assets_obj["artwork"] = artwork;
    assets_obj["description"] = descriptions;
    assets_obj["booklet"] = booklets;

    std::vector<library::AssetRecord> album_assets;
    collect_asset_records(artwork, release_dir, "cover", album_assets);
    collect_asset_records(descriptions, release_dir, "description", album_assets);
    collect_asset_records(booklets, release_dir, "booklet", album_assets);
    for (const auto &p : plans) {
        if (!p.lyrics || !p.lyrics->ok) continue;
        if (!p.lyrics->lrc_file.empty())
            album_assets.push_back({"lyrics", (release_dir / fs::u8path(p.lyrics->lrc_file)).u8string()});
        if (!p.lyrics->json_file.empty())
            album_assets.push_back({"lyrics", (release_dir / fs::u8path(p.lyrics->json_file)).u8string()});
    }

    arc::json::Value doc = arc::json::Value::object();
    if (had_old_manifest && old_manifest.find("created_at")) doc["created_at"] = *old_manifest.find("created_at");
    else doc["created_at"] = library_store::now_iso8601();
    doc["updated_at"] = library_store::now_iso8601();
    doc["schema"] = std::string("streamer.release.v1");
    doc["generated_by"] = library_store::generated_by();
    doc["album_id"] = album_id;
    doc["country"] = country_clean;
    if (album.title) doc["title"] = *album.title;
    if (album.version) doc["version"] = *album.version;
    doc["artist"] = artist_name;
    if (album.release_type) doc["release_type"] = *album.release_type;
    if (album.product_type) doc["product_type"] = *album.product_type;
    if (album.release_date_original) doc["release_date_original"] = *album.release_date_original;
    if (album.label && album.label->name) doc["label"] = *album.label->name;
    if (album.genre && album.genre->name) doc["genre"] = *album.genre->name;
    doc["assets"] = assets_obj;
    if (const auto *rt = raw_album.find("tracks"); rt && rt->is_object()) {
        arc::json::Value tl = arc::json::Value::object();
        for (const char *key : {"total", "limit", "offset"}) {
            if (const auto *v = rt->find(key)) tl[key] = *v;
        }
        if (!tl.members().empty()) doc["track_list"] = tl;
    }
    arc::json::Value tracks_arr = arc::json::Value::array();
    for (const auto &p : plans) {
        arc::json::Value tj = arc::json::Value::object();
        tj["id"] = static_cast<int64_t>(p.id);
        if (p.typed.track_number) tj["track_number"] = *p.typed.track_number;
        if (p.typed.media_number) tj["media_number"] = *p.typed.media_number;
        tj["title"] = p.typed.title.value_or("");
        if (p.typed.version) tj["version"] = *p.typed.version;
        if (p.typed.composer && p.typed.composer->name) tj["composer"] = *p.typed.composer->name;
        if (p.typed.performer && p.typed.performer->name) tj["performer"] = *p.typed.performer->name;
        if (p.typed.performers) tj["performers"] = *p.typed.performers;
        if (p.typed.duration) tj["duration"] = *p.typed.duration;
        if (p.typed.isrc) tj["isrc"] = *p.typed.isrc;
        if (p.typed.parental_warning) tj["parental_warning"] = *p.typed.parental_warning;
        if (const auto *hl = p.raw_full.find("has_lyrics"); hl && hl->is_boolean())
            tj["has_lyrics"] = hl->as_bool();
        if (!p.file.empty()) {
            tj["file"] = p.file;
            tj["format_id"] = static_cast<int64_t>(p.format_id);
            tj["quality"] = p.quality;
        }
        if (p.lyrics && p.lyrics->ok) {
            arc::json::Value ly = arc::json::Value::object();
            if (!p.lyrics->lrc_file.empty()) ly["lrc"] = p.lyrics->lrc_file;
            if (!p.lyrics->json_file.empty()) ly["json"] = p.lyrics->json_file;
            ly["language"] = p.lyrics->language;
            ly["type"] = p.lyrics->type;
            arc::json::Value langs = arc::json::Value::array();
            for (const auto &l : p.lyrics->translation_langs) langs.push_back(l);
            ly["translation_langs"] = langs;
            ly["writers"] = p.lyrics->writers;
            ly["publishers"] = p.lyrics->publishers;
            tj["lyrics"] = ly;
        }
        tj["qobuz"] = p.raw_stripped;
        tracks_arr.push_back(tj);
    }
    doc["tracks"] = tracks_arr;
    doc["qobuz"] = copy_without_key(raw_album, "tracks");
    doc["raw_layout_note"] = std::string(
        "qobuz is the complete raw album/get response without its tracks array "
        "(track_list keeps total/limit/offset; tracks[].qobuz has the complete raw "
        "track/get response without its nested album object). This preserves every "
        "field once without repeating album metadata in every track.");
    library_store::write_json_file(release_dir / "release.json", doc);
    album_assets.push_back({"release_manifest", (release_dir / "release.json").u8string()});

    arc::json::Value release_entry = arc::json::Value::object();
    release_entry["album_id"] = album_id;
    release_entry["title"] = album.title.value_or("");
    if (album.version) release_entry["version"] = *album.version;
    if (album.release_type) release_entry["release_type"] = *album.release_type;
    if (album.product_type) release_entry["product_type"] = *album.product_type;
    if (album.release_date_original) release_entry["release_date_original"] = *album.release_date_original;
    release_entry["directory"] = release_dir.filename().u8string();
    std::vector<library::AssetRecord> artist_assets;
    save_artist_docs(svc, artist_dir, artist_id, artist_name, save_extras, release_entry, artist_assets);

    std::string email, user_id;
    config::Config cfg = config::load();
    for (const auto &a : cfg.accounts) {
        if (a.country == country || a.country == country_clean) {
            email = a.email;
            user_id = a.user_id;
            break;
        }
    }
    library_store::update_library_manifest(root, country_clean, email, user_id);

    kb::Album album_for_db = album;
    std::vector<std::shared_ptr<kb::Track>> tvec;
    tvec.reserve(plans.size());
    std::vector<int> ids;
    for (const auto &p : plans) {
        auto tp = std::make_shared<kb::Track>(p.typed);
        if (!tp->id) tp->id = p.id;
        tvec.push_back(tp);
        ids.push_back(p.id);
    }
    album_for_db.tracks = kb::ItemSearchResult<std::shared_ptr<kb::Track>>{};
    album_for_db.tracks->items = tvec;
    album_for_db.tracks->total = static_cast<int>(tvec.size());
    album_for_db.track_ids = ids;
    if (!album_for_db.tracks_count || *album_for_db.tracks_count <= 0)
        album_for_db.tracks_count = static_cast<int>(tvec.size());

    std::vector<library::FileRecord> file_records;
    for (const auto &p : plans) {
        if (p.file.empty()) continue;
        file_records.push_back(library::FileRecord{
            p.id, (release_dir / fs::u8path(p.file)).u8string(), p.quality, p.format_id});
    }
    std::error_code rel_ec;
    std::string release_rel = fs::relative(release_dir, root, rel_ec).generic_u8string();
    if (rel_ec) release_rel.clear();
    std::string artist_rel = fs::relative(artist_dir, root, rel_ec).generic_u8string();
    if (rel_ec) artist_rel.clear();
    library::record_release(root, album_for_db, file_records, album_assets, country_clean, release_rel);
    library::record_artist_assets(root, artist_id, artist_assets, artist_rel);
    return failed.load() == 0;
}

static bool download_artist_all(kb::QobuzApiService &svc, int artist_id,
                                const std::string &quality,
                                const std::string &output_dir,
                                const std::string &country,
                                int concurrency, bool save_extras, bool embed_metadata,
                                const std::atomic<bool>* cancel) {
    bool any = false;
    int offset = 0;
    const int limit = 100;
    for (;;) {
        if (cancel && cancel->load(std::memory_order_relaxed)) break;
        auto res = svc.get_release_list(artist_id, limit, offset);
        if (!res.ok() || !res.value().items) break;
        const auto &items = *res.value().items;
        if (items.empty()) break;
        for (const auto &al : items) {
            if (cancel && cancel->load(std::memory_order_relaxed)) break;
            if (!al || !al->id) continue;
            if (download_release(svc, *al->id, std::nullopt, quality, output_dir, country,
                                 concurrency, save_extras, embed_metadata, cancel))
                any = true;
        }
        if ((int)items.size() < limit) break;
        offset += (int)items.size();
    }
    return any;
}

static bool download_playlist_all(kb::QobuzApiService &svc, const std::string &playlist_id,
                                  const std::string &quality,
                                  const std::string &output_dir,
                                  const std::string &country,
                                  int concurrency, bool save_extras, bool embed_metadata,
                                  const std::atomic<bool>* cancel) {
    auto pl = svc.get_playlist(playlist_id, std::string("tracks"));
    if (!pl.ok() || !pl.value().tracks || !pl.value().tracks->items) return false;
    std::map<std::string, std::vector<int>> by_album;
    for (const auto &tp : *pl.value().tracks->items) {
        if (!tp || !tp->id) continue;
        std::string aid;
        if (tp->album && tp->album->id) aid = *tp->album->id;
        if (aid.empty()) {
            auto full = svc.get_track(*tp->id);
            if (full.ok() && full.value().album && full.value().album->id) aid = *full.value().album->id;
        }
        if (aid.empty()) continue;
        auto &v = by_album[aid];
        if (std::find(v.begin(), v.end(), *tp->id) == v.end()) v.push_back(*tp->id);
    }
    bool any = false;
    for (const auto &[aid, tids] : by_album) {
        for (int tid : tids) {
            if (cancel && cancel->load(std::memory_order_relaxed)) break;
            if (download_release(svc, aid, tid, quality, output_dir, country,
                                 concurrency, save_extras, embed_metadata, cancel))
                any = true;
        }
    }
    return any;
}

bool run(kb::QobuzApiService &svc,
         const std::string &target_url,
         const std::string &quality,
         const std::string &output_dir,
         const std::string &country,
         int concurrency,
         bool save_extras,
         bool embed_metadata,
         const std::atomic<bool>* cancel)
{
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    auto target_opt = url::parse(target_url);
    if (!target_opt) {
        std::fprintf(stderr, "%s: %s\n", i18n::t("error_parse_url"), target_url.c_str());
        return false;
    }

    std::string base_dir = output_dir;
    if (!country.empty()) {
        std::string clean = library_store::sanitize_component(country, "Unknown");
        base_dir = (fs::path(output_dir) / clean).u8string();
    }

    int format_id = quality_to_format_id(quality);
    bool success = false;

    std::visit([&](auto &&target) {
        using T = std::decay_t<decltype(target)>;

        if constexpr (std::is_same_v<T, url::Track>) {
            int tid = target.id;
            std::printf("%s %d ...\n", i18n::t("downloading_track"), tid);
            auto track_res = svc.get_track(tid);
            std::string album_id;
            if (track_res.ok() && track_res.value().album && track_res.value().album->id)
                album_id = *track_res.value().album->id;
            if (!album_id.empty()) {
                success = download_release(svc, album_id, tid, quality, output_dir, country,
                                           concurrency, save_extras, embed_metadata, cancel);
            } else {
                report_error(i18n::t("error_download"), "track has no album id");
            }
            std::string title_str, artist_str;
            if (track_res.ok()) {
                title_str = track_res.value().title.value_or("");
                artist_str = (track_res.value().performer && track_res.value().performer->name)
                    ? *track_res.value().performer->name : "";
            }
            const std::string *ptitle = title_str.empty() ? nullptr : &title_str;
            const std::string *partist = artist_str.empty() ? nullptr : &artist_str;
            const std::string *pout = base_dir.empty() ? nullptr : &base_dir;
            const std::string *pcountry = country.empty() ? nullptr : &country;
            history::record(std::to_string(tid), "track", ptitle, partist, nullptr, nullptr,
                            quality, format_id, pout, pcountry, success);

        } else if constexpr (std::is_same_v<T, url::Album>) {
            const std::string &aid = target.id;
            auto album_res = svc.get_album(aid, std::string("track_ids"));
            const kb::Album *al = album_res.ok() ? &album_res.value() : nullptr;
            std::printf("%s %s ...\n", i18n::t("downloading_album"), aid.c_str());
            success = download_release(svc, aid, std::nullopt, quality, output_dir, country,
                                       concurrency, save_extras, embed_metadata, cancel);
            std::string title_str = al ? al->title.value_or("") : "";
            std::string artist_str = (al && al->artist && al->artist->name) ? *al->artist->name : "";
            int track_cnt = al ? al->tracks_count.value_or(0) : 0;
            const std::string *ptitle = title_str.empty() ? nullptr : &title_str;
            const std::string *partist = artist_str.empty() ? nullptr : &artist_str;
            const std::string *pout = base_dir.empty() ? nullptr : &base_dir;
            const std::string *pcountry = country.empty() ? nullptr : &country;
            const int32_t *ptc = (track_cnt > 0) ? reinterpret_cast<const int32_t *>(&track_cnt) : nullptr;
            bool single = false;
            if (al) {
                auto check = [](const std::optional<std::string> &s) {
                    if (!s) return false;
                    std::string lc = *s;
                    for (char &c : lc) c = static_cast<char>(std::tolower((unsigned char)c));
                    return lc == "single";
                };
                single = check(al->release_type) || check(al->product_type);
            }
            history::record(aid, single ? "single" : "album", ptitle, partist, nullptr, ptc,
                            quality, format_id, pout, pcountry, success);

        } else if constexpr (std::is_same_v<T, url::Artist>) {
            int arid = target.id;
            std::printf("%s %d ...\n", i18n::t("downloading_artist"), arid);
            success = download_artist_all(svc, arid, quality, output_dir, country,
                                          concurrency, save_extras, embed_metadata, cancel);
            auto artist_info = svc.get_artist(arid);
            std::string artist_str = (artist_info.ok() && artist_info.value().name)
                ? *artist_info.value().name : "";
            const std::string *partist = artist_str.empty() ? nullptr : &artist_str;
            const std::string *pout = base_dir.empty() ? nullptr : &base_dir;
            const std::string *pcountry = country.empty() ? nullptr : &country;
            history::record(std::to_string(arid), "artist", nullptr, partist, nullptr, nullptr,
                            quality, format_id, pout, pcountry, success);

        } else if constexpr (std::is_same_v<T, url::Playlist>) {
            const std::string &pid = target.id;
            std::printf("%s %s ...\n", i18n::t("downloading_playlist"), pid.c_str());
            success = download_playlist_all(svc, pid, quality, output_dir, country,
                                            concurrency, save_extras, embed_metadata, cancel);
            auto pl_info = svc.get_playlist(pid);
            std::string title_str = (pl_info.ok() && pl_info.value().name) ? *pl_info.value().name : "";
            const std::string *ptitle = title_str.empty() ? nullptr : &title_str;
            const std::string *pout = base_dir.empty() ? nullptr : &base_dir;
            const std::string *pcountry = country.empty() ? nullptr : &country;
            history::record(pid, "playlist", ptitle, nullptr, nullptr, nullptr,
                            quality, format_id, pout, pcountry, success);
        }
    }, *target_opt);

    return success;
}

} // namespace dl
