#include "selection_summary.hh"

#include <cstdio>

#include "duration.hh"

namespace presenter {

double bytes_per_second(const std::string& quality) {
    if (quality == "mp3") return 40000.0;            // 320 kbit/s
    if (quality == "flac-hi") return 290000.0;       // 24-bit / up to 96 kHz, about 2.3 Mbit/s after compression
    if (quality == "flac-ultra") return 580000.0;    // 24-bit / up to 192 kHz
    return 100000.0;                                 // flac 16-bit / 44.1 kHz, about 800 kbit/s after compression
}

uint64_t estimate_bytes(const SelectedItem& item, const std::string& quality) {
    if (item.duration <= 0) return 0;
    return static_cast<uint64_t>(static_cast<double>(item.duration) * bytes_per_second(quality));
}

SelectionSummary summarize(const std::vector<SelectedItem>& items, const std::string& quality) {
    SelectionSummary s;
    for (const SelectedItem& it : items) {
        ++s.items;
        if (it.type == "track") { ++s.tracks; }
        else if (it.type == "album") { ++s.albums; }
        else if (it.type == "artist") { ++s.artists; }
        else if (it.type == "playlist") { ++s.playlists; }
        SelectionLine line;
        line.item = it;
        line.est_bytes = estimate_bytes(it, quality);
        if (line.est_bytes == 0) s.partial = true;
        s.est_bytes += line.est_bytes;
        s.total_seconds += it.duration > 0 ? it.duration : 0;
        s.lines.push_back(std::move(line));
    }
    return s;
}

std::string format_bytes(uint64_t bytes) {
    char buf[32];
    const double b = static_cast<double>(bytes);
    if (bytes >= 1000ull * 1000 * 1000) std::snprintf(buf, sizeof buf, "%.1f GB", b / 1e9);
    else if (bytes >= 1000ull * 1000)   std::snprintf(buf, sizeof buf, "%.0f MB", b / 1e6);
    else                                std::snprintf(buf, sizeof buf, "%.0f KB", b / 1e3);
    return buf;
}

std::string format_clock(int seconds) { return duration::format(seconds); }

std::string format_total_time(int seconds) {
    if (seconds < 0) seconds = 0;
    char buf[32];
    if (seconds >= 3600) std::snprintf(buf, sizeof buf, "%d h %02d min", seconds / 3600, (seconds % 3600) / 60);
    else if (seconds >= 60) std::snprintf(buf, sizeof buf, "%d min", (seconds + 30) / 60);
    else std::snprintf(buf, sizeof buf, "%d s", seconds);
    return buf;
}

} // namespace presenter
