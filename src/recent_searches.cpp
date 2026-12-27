#include "recent_searches.hh"

#include <algorithm>
#include <cctype>
#include <fstream>

#include "config.hh"

namespace presenter {

namespace {

// Same-search test: ASCII case folded and surrounding blanks ignored. (Accent folding lives in query_dsl; a person
// retyping a search with another accent gets two entries, which is harmless.)
std::string Key(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    std::string out = s.substr(a, b - a + 1);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

} // namespace

RecentSearches::RecentSearches(std::filesystem::path file, size_t max_entries)
    : file_(std::move(file)), max_(max_entries ? max_entries : 1) {
    load();
}

std::filesystem::path RecentSearches::default_path() {
    return config::config_path().parent_path() / "recent_searches.txt";
}

void RecentSearches::load() {
    entries_.clear();
    if (file_.empty()) return;
    std::ifstream in(file_);
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (!line.empty() && entries_.size() < max_) entries_.push_back(line);
    }
}

void RecentSearches::save() const {
    if (file_.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    std::ofstream out(file_, std::ios::trunc);
    for (const std::string& e : entries_) out << e << '\n';
}

void RecentSearches::add(const std::string& query) {
    const std::string q = Trim(query);
    if (q.empty() || q.find('\n') != std::string::npos) return;
    const std::string key = Key(q);
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const std::string& e) { return Key(e) == key; }),
                   entries_.end());
    entries_.insert(entries_.begin(), q);
    if (entries_.size() > max_) entries_.resize(max_);
    save();
}

void RecentSearches::remove(const std::string& query) {
    const std::string key = Key(query);
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const std::string& e) { return Key(e) == key; }),
                   entries_.end());
    save();
}

void RecentSearches::clear() {
    entries_.clear();
    save();
}

} // namespace presenter
