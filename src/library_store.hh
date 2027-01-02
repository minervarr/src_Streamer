#pragma once
// Filesystem layout and manifests for a preserved Streamer library.
//
// Layout (ID-addressed, schema v2):
//   <root>/streamer-library.json
//   <root>/<COUNTRY>/artist<artist_id>/artist.json
//   <root>/<COUNTRY>/artist<artist_id>/vNNN_artist-photo.<ext>
//   <root>/<COUNTRY>/artist<artist_id>/vNNN_artist-bio.html
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/release.json
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/vNNN_release-artwork.<ext>
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/vNNN_release-description.html
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/vNNN_booklet.pdf
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/track<track_id>.<ext>
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/track<track_id>.lrc
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/track<track_id>.json
//
// Artist and release directory names are deterministic camelCase tokens built
// from the Qobuz ids (letters and digits only): artist<id>, release<album_id>,
// track<track_id>. Raw titles and artist names live in the JSON manifests and
// in the audio tags, never in path components. Versioned assets are
// content-hash deduplicated and never overwritten.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <arc/json.hh>
#include <core/models.hh>

namespace kb { class QobuzApiService; }

namespace library_store {

std::string streamer_version();
std::string now_iso8601();
std::string sanitize_component(const std::string &name, const std::string &fallback);
std::string detect_image_extension(const std::string &bytes);
std::string html_for_description(const std::string &raw);

struct VersionedAsset {
    int version = 0;
    std::string file;
    std::string sha256;
};

std::vector<VersionedAsset> scan_versioned_assets(const std::filesystem::path &dir,
                                                  const std::string &kind);
VersionedAsset store_versioned_asset(const std::filesystem::path &dir,
                                     const std::string &kind,
                                     const std::string &extension,
                                     const std::string &bytes);

// Deterministic, filesystem-safe ID tokens. Qobuz ids are alphanumeric; any
// other byte is escaped as '-' plus two lowercase hex digits (injective over
// the alphanumeric alphabet and never contains a path separator or a space).
std::string id_component(const std::string &prefix, const std::string &raw_id);

// Directory names relative to the country / artist directory:
//   artist<artist_id>   or artistUnknown<8-hex-hash> when artist_id <= 0
//   release<album_id>   or releaseUnknown<8-hex-hash> when album_id is empty
//   track<track_id>     (stem shared by audio, .lrc and .json lyrics)
std::string artist_directory(int artist_id, const std::string &artist_name = {});
std::string release_directory(const std::string &album_id,
                              const std::string &title = {},
                              const std::string &version = {});
std::string track_stem(int track_id);

// Legacy helpers used only by the old unit tests / callers that still need
// safe filenames for non-ID values (country codes, etc.).
std::filesystem::path choose_artist_dir(const std::filesystem::path &country_dir,
                                        const std::string &artist_name, int artist_id);
std::filesystem::path choose_release_dir(const std::filesystem::path &artist_dir,
                                         const std::string &title,
                                         const std::optional<std::string> &version,
                                         const std::string &album_id);
std::string track_stem(const kb::Album &album, const kb::Track &track);

bool load_json_file(const std::filesystem::path &path, arc::json::Value &out);
bool write_json_file(const std::filesystem::path &path, const arc::json::Value &value);
bool write_text_file(const std::filesystem::path &path, const std::string &text,
                     bool binary = false);

arc::json::Value generated_by();
arc::json::Value make_asset_entry(const VersionedAsset &asset,
                                  const arc::json::Value *old_assets,
                                  const arc::json::Value *extra);

void update_library_manifest(const std::filesystem::path &root,
                             const std::string &country,
                             const std::string &email,
                             const std::string &user_id);

struct LyricsSaved {
    bool ok = false;
    std::string lrc_file;
    std::string json_file;
    std::string language;
    std::string type;
    std::vector<std::string> translation_langs;
    std::string writers;
    arc::json::Value publishers = arc::json::Value::array();
};

std::optional<LyricsSaved> fetch_and_save_lyrics(const kb::QobuzApiService &svc,
                                                 int track_id,
                                                 const std::filesystem::path &release_dir,
                                                 const std::string &stem,
                                                 const std::string &track_title,
                                                 const std::string &artist_name);

} // namespace library_store
