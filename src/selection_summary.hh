#pragma once
// What the selection summary says: how many items of which kind, the total size and time, and one line per item.
// Pure arithmetic and formatting, no state and no drawing: the desktop panel and the phone bar both read it.
//
// Sizes are ESTIMATES (the catalogue does not tell the file size before downloading): duration times the typical data
// rate of the chosen quality. Interfaces show them with a "~".

#include <cstdint>
#include <string>
#include <vector>

namespace presenter {

struct SelectedItem {
    std::string id;
    std::string title;      // "Kind of Blue"
    std::string artist;     // "Miles Davis" (empty for artists)
    std::string type;       // "track" | "album" | "artist" | "playlist"
    int duration = 0;       // seconds; 0 when unknown (artists)
    int tracks   = 0;       // album/playlist track count; 1 for a track; 0 when unknown
};

struct SelectionLine {
    SelectedItem item;
    uint64_t est_bytes = 0;   // 0 when it cannot be estimated (an artist's whole discography)
};

struct SelectionSummary {
    int items = 0;
    int tracks = 0, albums = 0, artists = 0, playlists = 0;
    int total_seconds = 0;
    uint64_t est_bytes = 0;
    bool partial = false;                 // some item (an artist) has no size: the totals are a lower bound
    std::vector<SelectionLine> lines;
};

// Typical bytes per second of audio. quality: "mp3" | "flac" | "flac-hi" | "flac-ultra" (anything else counts as flac).
double bytes_per_second(const std::string& quality);

uint64_t estimate_bytes(const SelectedItem& item, const std::string& quality);

SelectionSummary summarize(const std::vector<SelectedItem>& items, const std::string& quality);

// "410 MB", "1.2 GB", "850 KB". Decimal units, one decimal from GB up.
std::string format_bytes(uint64_t bytes);

// "45:44" or "1:02:03" (same as duration::format, here so a presenter user needs one header).
std::string format_clock(int seconds);

// "61 min", "1 h 02 min", "45 s": the compact total shown in the bar.
std::string format_total_time(int seconds);

} // namespace presenter
