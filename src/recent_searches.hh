#pragma once
// The searches the person typed lately, newest first. The phone shows them on the empty search screen, the desktop
// in the field's drop-down. Stored as one line per search in a text file next to config.toml.

#include <filesystem>
#include <string>
#include <vector>

namespace presenter {

class RecentSearches {
public:
    // `file` is loaded now and rewritten after each change; an unreadable or missing file is an empty list.
    explicit RecentSearches(std::filesystem::path file, size_t max_entries = 20);

    // Remembers `query` at the top. Blank text is ignored; the same text (case and accents aside) moves to the top
    // instead of repeating.
    void add(const std::string& query);
    void remove(const std::string& query);
    void clear();

    const std::vector<std::string>& list() const { return entries_; }

    // The default location: <config dir>/recent_searches.txt (see config::config_path()).
    static std::filesystem::path default_path();

private:
    void load();
    void save() const;

    std::filesystem::path file_;
    size_t max_ = 20;
    std::vector<std::string> entries_;
};

} // namespace presenter
