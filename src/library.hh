#pragma once

// The library catalog: a SQLite database living inside the library root, at
// <root>/.streamer/library.db.
//
// The filesystem is ID-addressed schema v2:
//   <root>/<COUNTRY>/artist<artist_id>/release<album_id>/
// with artist.json / release.json manifests, versioned assets and same-stem
// track<track_id> audio/lyrics files (see library_store.hh and
// doc_Streamer/LIBRARY_FORMAT.tex).
//
// The catalog is an internal queryable index (album grid, search
// "already downloaded" checks, backup/restore); it can be rebuilt offline from
// the manifests with scan(). There is no migration from older catalog
// versions: schema version 3 drops and recreates the tables (the project has
// not shipped yet). Schema version is tracked in PRAGMA user_version.

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <core/models.hh>

namespace library {

// One downloaded file, joined to the names it stands for.
struct Entry {
    std::string rel_path;                        // relative to the library root
    int64_t     track_id = 0;
    std::optional<int> track_number;
    std::optional<int> media_number;
    std::string track_title;                     // real title, byte-exact
    std::string album_id;
    std::string album_title;
    std::string artist_name;
    std::string quality;
    int         format_id = 0;
    std::optional<int> duration;
};

struct AlbumEntry {
    std::string id;
    std::string title;                           // real title, byte-exact
    std::string version;
    std::string artist_name;
    std::string label_name;
    std::string release_date;
    std::optional<int> tracks_count;
    int         files_on_disk = 0;

    // Enough to find the album on disk and to show it: the country tier its
    // directory sits under, the release directory relative to the root
    // (e.g. "GB/artist7/releaseALB1", stored in albums.release_rel_dir), the
    // current cover asset's path relative to the root (empty when no cover was
    // ever downloaded), and the summed size of its audio files.
    std::string country;
    std::string dir_path;
    std::string cover_path;
    int64_t     bytes_on_disk = 0;
};

struct Resolution {
    AlbumEntry album;
    std::vector<Entry> tracks;
};

// Upsert an album, its tracks, and their artists/label/genre, then register
// each path in `paths` as a file on disk. One transaction. Titles are stored
// exactly as Qobuz returned them — never sanitized. Never throws: a catalog
// failure must not lose a finished download, so problems are warned about on
// stderr and swallowed.
struct FileRecord {
    int64_t     track_id = 0;
    std::string path;          // absolute path on disk
    std::string quality;
    int         format_id = 0;
};

struct AssetRecord {
    std::string kind;          // "cover", "description", "booklet", "lyrics", ...
    std::string path;          // absolute path on disk
};

// Release record: explicit track ids (track<track_id>.<ext>), every sidecar
// asset (versioned artwork/description/booklet, lyrics, release manifest) and
// the ID-addressed release directory relative to the root.
void record_release(const std::string &root, const kb::Album &album,
                    const std::vector<FileRecord> &files,
                    const std::vector<AssetRecord> &assets,
                    const std::string &country,
                    const std::string &release_rel_dir = {});

// Artist-level assets shared across releases (artist manifest, versioned
// photo/bio). Creates a placeholder artist row if needed.
void record_artist_assets(const std::string &root, int artist_id,
                          const std::vector<AssetRecord> &assets,
                          const std::string &artist_rel_dir = {});

// Convenience record used by tests/tools: parses the track id from
// track<id>.<ext> (or a leading integer) and stores the parent directory as
// the release directory.
void record_download(const std::string &root, const kb::Album &album,
                     const std::vector<std::string> &paths, const std::string &quality,
                     int format_id, const std::string &country);

// Same for a lone track download; the album stub carried by the track is
// upserted alongside it.
void record_track_download(const std::string &root, const kb::Track &track,
                           const std::string &path, const std::string &quality,
                           int format_id, const std::string &country);

// Cover art, booklets, artist images/bios. `kind` is free-form
// ("cover", "booklet", "artist_image", ...).
void record_asset(const std::string &root, const std::string &kind,
                  const std::string *album_id, const int *artist_id,
                  const std::string &path);

// `key` may be an album id, a track id, or a path to a downloaded file
// (absolute or relative to the root). Empty when nothing matches.
std::optional<Resolution> resolve(const std::string &root, const std::string &key);

// What delete_album() did, or (dry_run) would have done. Unlike the rest of
// this header, deletion reports its failures instead of swallowing them: a
// download lost to a catalog hiccup is a nuisance, but a file the user asked
// to be gone that silently isn't is a lie about their disk.
struct DeleteReport {
    int     files_removed  = 0;   // audio files unlinked
    int     assets_removed = 0;   // cover.jpg / booklet.pdf / album_description.txt
    int64_t bytes_freed    = 0;
    std::vector<std::string> failed;   // paths that would not unlink
    bool    rows_removed   = false;    // the catalog rows are gone
};

// Removes an album from disk and from the catalog. Deleting only the rows
// would not stick — the next scan() re-adopts any file it finds — so this
// does both, files first.
//
// It never deletes a *path* recursively: it unlinks exactly the files the
// catalog lists for this album, then removes the album directory only if it
// came out empty. A stray file you put there survives, and a catalog that has
// lost track of an album cannot be talked into erasing a directory it no
// longer understands. Rows go in one transaction after the unlinks, so a
// half-failed delete leaves the catalog matching what is actually on disk.
DeleteReport delete_album(const std::string &root, const std::string &album_id,
                          bool dry_run = false);

std::vector<AlbumEntry> list_albums(const std::string &root, uint32_t limit);
std::vector<Entry>      list_tracks(const std::string &root, uint32_t limit);

// Which of `track_ids` already have a file on disk at exactly `format_id`.
// One batched query, cheap enough to call once per search result page —
// unlike resolve(), which rebuilds a whole Resolution per id.
std::set<std::string> downloaded_track_ids(const std::string &root,
                                           const std::vector<std::string> &track_ids,
                                           int format_id);

// Which of `album_ids` have every one of their tracks downloaded at exactly
// `format_id` (compares the count of tracks downloaded in that quality
// against albums.tracks_count).
std::set<std::string> downloaded_album_ids(const std::string &root,
                                           const std::vector<std::string> &album_ids,
                                           int format_id);

// True when the tree holds album directories but the catalog knows nothing —
// i.e. .streamer/library.db was lost. Distinguishes "empty library" from
// "library whose catalog needs rebuilding", which look identical otherwise.
bool catalog_looks_lost(const std::string &root);

struct ScanReport {
    int files_seen = 0;
    int removed    = 0;   // rows whose file is no longer on disk
    int adopted    = 0;   // files on disk the catalog did not know about
    int updated    = 0;   // rows whose recorded size no longer matched
    int assets     = 0;   // cover art / booklets / artist images re-registered
    int unknown    = 0;   // files whose name is not the ID-addressed pattern
    int fetched    = 0;   // albums whose metadata had to be re-fetched
};

// Supplies album metadata for an album id found on disk but missing from the
// catalog. May be null, in which case such files are counted as unknown
// rather than adopted — that is the difference between an offline scan and one
// that can rebuild a lost catalog from the network.
using AlbumFetcher = std::function<std::optional<kb::Album>(const std::string &album_id)>;

// Reconciles the catalog with what is actually in `root`. Nothing here talks
// to the filesystem during normal downloads, so this is the only thing that
// notices files deleted behind the app's back.
ScanReport scan(const std::string &root, const AlbumFetcher &fetch_album, bool dry_run);

} // namespace library
