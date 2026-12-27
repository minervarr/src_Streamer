#include "search_controller.hh"

#include "config.hh"
#include "download.hh"
#include "library.hh"
#include "search.hh"
#include "service_factory.hh"
#include "ui_text.hh"

#include <core/models.hh>

#include <algorithm>
#include <cctype>
#include <map>
#include <utility>

namespace search {

SearchController::SearchController(account::Pool& pool) : pool_(&pool) {}

bool SearchController::has_service() const {
    return pool_ && !pool_->candidates(account::Selector{}).empty();
}

namespace {

std::string LowerAscii(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// ── kb:: model -> query_dsl::SearchResult conversion ───────────────────────
// Field access mirrors src/search.cpp's run_one() (the CLI's proven-working
// TSV output path) exactly, so behavior stays consistent between the CLI
// and the GUI.

query_dsl::SearchResult FromTrack(const kb::Track& t) {
    query_dsl::SearchResult r;
    r.id = std::to_string(t.id.value_or(0));
    r.title = t.title.value_or("");
    if (!t.version.value_or("").empty()) r.title += " (" + t.version.value() + ")";
    r.artist = t.performer && t.performer->name ? *t.performer->name
             : (t.album && t.album->artist && t.album->artist->name ? *t.album->artist->name : "");
    r.label = (t.album && t.album->label && t.album->label->name) ? *t.album->label->name : "";
    r.date = (t.album && t.album->release_date_original) ? *t.album->release_date_original : "";
    r.duration = t.duration.value_or(0);
    r.tracks = 1;
    r.album = (t.album && t.album->title) ? *t.album->title : "";
    r.genre = (t.album && t.album->genre && t.album->genre->name) ? *t.album->genre->name : "";
    r.hires = t.hires.value_or(false);
    r.explicit_ = t.parental_warning.value_or(false);
    r.type = "track";
    r.year = r.date.size() >= 4 ? std::atoi(r.date.substr(0, 4).c_str()) : 0;
    return r;
}

query_dsl::SearchResult FromAlbum(const kb::Album& a) {
    query_dsl::SearchResult r;
    r.id = a.id.value_or("");
    r.title = a.title.value_or("");
    if (!a.version.value_or("").empty()) r.title += " (" + a.version.value() + ")";
    r.artist = (a.artist && a.artist->name) ? *a.artist->name : "";
    r.label = (a.label && a.label->name) ? *a.label->name : "";
    r.date = a.release_date_original.value_or("");
    r.duration = a.duration.value_or(0);
    r.tracks = a.tracks_count.value_or(0);
    r.album = r.title;
    r.genre = (a.genre && a.genre->name) ? *a.genre->name : "";
    r.hires = a.hires.value_or(false);
    r.explicit_ = a.parental_warning.value_or(false);
    r.type = "album";
    r.year = r.date.size() >= 4 ? std::atoi(r.date.substr(0, 4).c_str()) : 0;
    return r;
}

query_dsl::SearchResult FromArtist(const kb::Artist& a) {
    query_dsl::SearchResult r;
    r.id = std::to_string(a.id.value_or(0));
    r.title = a.name.value_or("");
    r.artist = r.title;
    r.type = "artist";
    return r;
}

query_dsl::SearchResult FromPlaylist(const kb::Playlist& p) {
    query_dsl::SearchResult r;
    r.id = p.id.value_or("");
    r.title = p.name.value_or("");
    r.duration = p.duration.value_or(0);
    r.type = "playlist";
    return r;
}

std::string NormalizeKind(const std::string& kind) {
    std::string k = LowerAscii(kind);
    if (k == "album" || k == "albums") return "albums";
    if (k == "track" || k == "tracks") return "tracks";
    if (k == "artist" || k == "artists") return "artists";
    if (k == "playlist" || k == "playlists") return "playlists";
    if (k == "all") return "all";
    return "smart";
}

} // namespace

// Collapses the same release returned by several accounts into one row whose
// country lists every region that offered it — "FR, NZ". Without this a
// `country:all` search shows one duplicate per account, which buries the
// actual answer the user wanted: *where* can I get this?
//
// Order is preserved (first sighting wins its position) so the API's own
// relevance ranking survives the merge.
void MergeByIdAcrossCountries(std::vector<query_dsl::SearchResult>& rows) {
    std::vector<query_dsl::SearchResult> merged;
    merged.reserve(rows.size());
    // Keyed on type as well as id: ids are only unique within a kind, so an
    // album and a track could otherwise collide and swallow each other.
    std::map<std::pair<std::string, std::string>, size_t> seen;

    for (auto& r : rows) {
        auto key = std::make_pair(r.type, r.id);
        auto it = seen.find(key);
        if (it == seen.end()) {
            seen.emplace(key, merged.size());
            merged.push_back(std::move(r));
            continue;
        }
        std::string& countries = merged[it->second].country;
        if (r.country.empty()) continue;
        if (countries.find(r.country) == std::string::npos) {
            if (!countries.empty()) countries += ", ";
            countries += r.country;
        }
    }
    rows = std::move(merged);
}


namespace {
using ui::Text;
struct FilterOption { Text label; const char* query; };
const FilterOption kDurationOptions[] = {
    {Text::OptAny, ""}, {Text::OptUnder3, "duration:<3m"}, {Text::Opt3to5, "duration:3m-5m"},
    {Text::Opt5to10, "duration:5m-10m"}, {Text::OptOver10, "duration:>10m"}};
const FilterOption kEraOptions[] = {
    {Text::OptAny, ""}, {Text::Opt2020s, "year:>=2020"}, {Text::Opt2010s, "year:2010-2019"},
    {Text::Opt2000s, "year:2000-2009"}, {Text::Opt1990s, "year:1990-1999"}, {Text::OptOlder, "year:<1990"}};
const FilterOption kQualityOptions[] = {{Text::OptAny, ""}, {Text::OptHiRes, "hires:true"}};
const FilterOption kContentOptions[] = {{Text::OptAny, ""}, {Text::OptClean, "explicit:false"},
                                        {Text::OptExplicit, "explicit:true"}};

const FilterOption* OptionsOf(int group, int& n) {
    switch (group) {
    case SearchController::FilterDuration: n = (int)(sizeof kDurationOptions / sizeof *kDurationOptions); return kDurationOptions;
    case SearchController::FilterEra:      n = (int)(sizeof kEraOptions / sizeof *kEraOptions); return kEraOptions;
    case SearchController::FilterQuality:  n = (int)(sizeof kQualityOptions / sizeof *kQualityOptions); return kQualityOptions;
    case SearchController::FilterContent:  n = (int)(sizeof kContentOptions / sizeof *kContentOptions); return kContentOptions;
    }
    n = 0;
    return nullptr;
}
} // namespace

int SearchController::filter_option_count(int group) { int n = 0; OptionsOf(group, n); return n; }
const char* SearchController::filter_label(int group, int option) {
    int n = 0; const FilterOption* o = OptionsOf(group, n);
    return (o && option >= 0 && option < n) ? ui::text(o[option].label) : "";
}
const char* SearchController::filter_group_title(int group) {
    static const ui::Text t[] = {ui::Text::FilterLength, ui::Text::FilterYears, ui::Text::FilterQuality,
                                 ui::Text::FilterContent};
    return (group >= 0 && group < FilterGroupCount) ? ui::text(t[group]) : "";
}
void SearchController::set_filter(int group, int option) {
    if (group < 0 || group >= FilterGroupCount || option < 0 || option >= filter_option_count(group)) return;
    filters_[group] = option;
    ++revision_;
}
int SearchController::active_filter_count() const {
    int n = 0;
    for (int g = 0; g < FilterGroupCount; ++g) if (filters_[g] != 0) ++n;
    return n;
}
void SearchController::clear_filters() {
    for (int& f : filters_) f = 0;
    ++revision_;
}
std::string SearchController::effective_query(const std::string& typed) const {
    std::string extra;
    for (int g = 0; g < FilterGroupCount; ++g) {
        int n = 0; const FilterOption* o = OptionsOf(g, n);
        if (o && filters_[g] > 0 && filters_[g] < n) extra += std::string(extra.empty() ? "" : " ") + o[filters_[g]].query;
    }
    if (extra.empty()) return typed;
    // Parentheses keep "a or b" from letting the buttons apply to only one side.
    return "(" + typed + ") " + extra;
}

bool SearchController::search(const std::string& typed_text, const std::string& kind, int limit) {
    const std::string query_text = effective_query(typed_text);
    last_error_.clear();
    results_.clear();
    // The selection is kept across searches: it is what the person is collecting while exploring.

    if (!pool_) {
        last_error_ = ui::text(ui::Text::ErrNoAccount);
        ++revision_;
        return false;
    }

    query_dsl::QueryNode ast = query_dsl::Parse(query_text);
    // One remote search per top-level OR branch ("miles or coltrane" asks for both), each carrying every name word,
    // not just the longest one. A query made only of filters ("más de 3 min") has nothing to ask the server for.
    const std::vector<std::string> terms = query_dsl::ExtractSearchTerms(ast);
    if (terms.empty()) {
        last_error_ = query_text.find_first_not_of(" \t") == std::string::npos
                          ? ui::text(ui::Text::ErrTypeSomething)
                          : ui::text(ui::Text::ErrAddName);
        ++revision_;
        return false;
    }

    std::string k = NormalizeKind(kind);
    if (k == "smart") {
        std::string hint = query_dsl::ExtractTypeHint(ast);
        k = hint.empty() ? "all" : NormalizeKind(hint);
    }
    // NormalizeKind answers "smart" for anything it doesn't recognise, so an
    // unparseable type: hint can land back here. Searching everything is the
    // right response to "I don't know what you meant" — and it is what the
    // old catch-all else branch did before the endpoints became explicit.
    if (k != "albums" && k != "tracks" && k != "artists" && k != "playlists") k = "all";

    // A `country:` term in the query beats the search bar's picker for this
    // one search — typing is more specific than a sticky control.
    account::Selector sel = selector_;
    const std::string country_hint = query_dsl::ExtractCountryHint(ast);
    if (!country_hint.empty()) sel = account::Selector::from_country(country_hint);

    const std::vector<int> cands = pool_->candidates(sel);
    if (cands.empty()) {
        last_error_ = ui::text(ui::Text::ErrNoAccount);
        ++revision_;
        return false;
    }
    const bool fan_out = (sel.mode == account::Selector::All);

    bool any_ok = false;
    std::string combined_error;

    // Runs the requested endpoint(s) against one account, tagging every row
    // with the country that served it. That tag is what makes the results
    // table's Country column (dead until now — nothing ever filled it in) and
    // `country:` filtering mean something.
    auto run_one_account = [&](kb::QobuzApiService& svc, const std::string& country, const std::string& base_term) {
        bool ok = false;
        auto take = [&](auto& res, auto&& conv) {
            if (!res.ok()) { combined_error += res.error().message + " "; return; }
            ok = true;
            for (auto& item : search::value_or_empty(res.value().items))
                if (item) {
                    auto r = conv(*item);
                    r.country = country;
                    results_.push_back(std::move(r));
                }
        };
        if (k == "tracks" || k == "all") {
            auto res = svc.search_tracks(base_term, limit, {});
            take(res, [](const kb::Track& t) { return FromTrack(t); });
        }
        if (k == "albums" || k == "all") {
            auto res = svc.search_albums(base_term, limit, {});
            take(res, [](const kb::Album& a) { return FromAlbum(a); });
        }
        if (k == "artists" || k == "all") {
            auto res = svc.search_artists(base_term, limit, {});
            take(res, [](const kb::Artist& a) { return FromArtist(a); });
        }
        if (k == "playlists" || k == "all") {
            auto res = svc.search_playlists(base_term, limit, {});
            take(res, [](const kb::Playlist& p) { return FromPlaylist(p); });
        }
        return ok;
    };

    for (int idx : cands) {
        auto svc = pool_->acquire(idx);
        if (!svc.ok()) {
            account::Failure f = account::classify(svc.error());
            pool_->record_fail(idx, f, svc.error().message);
            combined_error += svc.error().message + " ";
            if (!account::should_failover(f)) break;
            continue;
        }

        const std::string country = pool_->config().accounts[idx].country;
        bool ok_here = false;
        for (const std::string& term : terms)
            if (run_one_account(*svc.value(), country, term)) ok_here = true;
        if (ok_here) {
            any_ok = true;
            pool_->record_ok(idx);
        } else {
            pool_->record_fail(idx, account::Failure::Other, combined_error);
        }

        // Auto/Country stop at the first account that answers; only `all`
        // keeps going to collect every region's view of the catalog.
        if (!fan_out && any_ok) break;
    }

    if (!any_ok) { last_error_ = combined_error; ++revision_; return false; }

    if (fan_out || terms.size() > 1) MergeByIdAcrossCountries(results_);

    // Client-side DSL filtering + relevance ranking (query_dsl::Match/Score),
    // same as the Win32 GUI's QueryParser-driven filtering.
    std::vector<std::pair<int, query_dsl::SearchResult>> scored;
    scored.reserve(results_.size());
    for (auto& r : results_) {
        if (!query_dsl::Match(ast, r)) continue;
        // Score before the move. Argument order is unspecified, so scoring
        // inside emplace_back alongside std::move(r) can rank a moved-from row.
        int score = query_dsl::Score(ast, r);
        scored.emplace_back(score, std::move(r));
    }
    std::stable_sort(scored.begin(), scored.end(),
        [](auto& a, auto& b) { return a.first > b.first; });

    results_.clear();
    for (auto& [score, r] : scored) results_.push_back(std::move(r));

    sort_keys_.clear();
    recent_.add(typed_text);
    ++revision_;
    return true;
}

void SearchController::sort(SortColumn col) {
    CycleSortKey(sort_keys_, col);
    ApplySort(results_, sort_keys_);
    ++revision_;
}

SortDirection SearchController::sort_direction(SortColumn col) const {
    for (const auto& k : sort_keys_)
        if (k.col == col) return k.asc ? SortDirection::Ascending : SortDirection::Descending;
    return SortDirection::None;
}

int SearchController::sort_priority(SortColumn col) const {
    for (size_t i = 0; i < sort_keys_.size(); i++)
        if (sort_keys_[i].col == col) return (int)i;
    return -1;
}

namespace {
// Byte-wise ASCII fold, same result as LowerAscii() then operator<, without
// allocating two copies of the field per comparison. stable_sort calls this
// O(n log n) times and used to do it twice per call (both directions).
int CmpAsciiLower(const std::string& a, const std::string& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)std::tolower((unsigned char)a[i]);
        unsigned char cb = (unsigned char)std::tolower((unsigned char)b[i]);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (a.size() == b.size()) return 0;
    return a.size() < b.size() ? -1 : 1;
}

template <typename T>
int CmpLess(const T& a, const T& b) {
    if (a < b) return -1;
    if (b < a) return 1;
    return 0;
}

int CmpAt(SortColumn col, const query_dsl::SearchResult& a, const query_dsl::SearchResult& b) {
    switch (col) {
        case SortColumn::Title:    return CmpAsciiLower(a.title, b.title);
        case SortColumn::Artist:   return CmpAsciiLower(a.artist, b.artist);
        case SortColumn::Label:    return CmpAsciiLower(a.label, b.label);
        case SortColumn::Date:     return CmpLess(a.date, b.date);
        case SortColumn::Duration: return CmpLess(a.duration, b.duration);
        case SortColumn::Genre:    return CmpAsciiLower(a.genre, b.genre);
        case SortColumn::HiRes:    return CmpLess(a.hires, b.hires);
        case SortColumn::Explicit: return CmpLess(a.explicit_, b.explicit_);
        case SortColumn::Type:     return CmpLess(a.type, b.type);
        case SortColumn::Country:  return CmpAsciiLower(a.country, b.country);
        case SortColumn::Album:    return CmpAsciiLower(a.album, b.album);
        case SortColumn::Year:     return CmpLess(a.year, b.year);
        default: return 0;
    }
}
} // namespace

void CycleSortKey(std::vector<SortKey>& keys, SortColumn col) {
    auto it = std::find_if(keys.begin(), keys.end(),
                           [col](const SortKey& k) { return k.col == col; });
    if (it == keys.end())      keys.push_back({col, true});
    else if (it->asc)          it->asc = false;
    else                        keys.erase(it);
}

void ApplySort(std::vector<query_dsl::SearchResult>& results, const std::vector<SortKey>& keys) {
    if (keys.empty()) return;
    std::stable_sort(results.begin(), results.end(),
        [&](const query_dsl::SearchResult& a, const query_dsl::SearchResult& b) {
            for (const auto& key : keys) {
                int c = CmpAt(key.col, a, b);
                if (c == 0) continue;  // tied under this key — fall through to the next
                return key.asc ? c < 0 : c > 0;
            }
            return false;  // equal under every key
        });
}

namespace {
presenter::SelectedItem ToSelected(const query_dsl::SearchResult& r) {
    presenter::SelectedItem it;
    it.id = r.id; it.title = r.title; it.type = r.type;
    it.artist = r.type == "artist" ? std::string() : r.artist;
    it.duration = r.duration; it.tracks = r.tracks;
    return it;
}
} // namespace

void SearchController::toggle_selected(int index) {
    if (index < 0 || (size_t)index >= results_.size()) return;
    const query_dsl::SearchResult& r = results_[(size_t)index];
    if (downloaded_ids_.count(r.id)) return;  // already on disk — not selectable
    if (selected_ids_.count(r.id)) deselect(r.id);
    else {
        selected_ids_.insert(r.id);
        selected_order_.push_back(ToSelected(r));
        ++revision_;
    }
}

void SearchController::deselect(const std::string& id) {
    if (!selected_ids_.erase(id)) return;
    selected_order_.erase(std::remove_if(selected_order_.begin(), selected_order_.end(),
                                         [&](const presenter::SelectedItem& i) { return i.id == id; }),
                          selected_order_.end());
    ++revision_;
}

void SearchController::select_all() {
    for (const query_dsl::SearchResult& r : results_) {
        if (downloaded_ids_.count(r.id) || selected_ids_.count(r.id)) continue;
        selected_ids_.insert(r.id);
        selected_order_.push_back(ToSelected(r));
    }
    ++revision_;
}

bool SearchController::is_selected(int index) const {
    if (index < 0 || (size_t)index >= results_.size()) return false;
    return selected_ids_.count(results_[(size_t)index].id) != 0;
}

void SearchController::clear_selection() {
    if (!selected_ids_.empty()) { selected_ids_.clear(); selected_order_.clear(); ++revision_; }
}

presenter::SelectionSummary SearchController::selection_summary(const std::string& quality) const {
    return presenter::summarize(selected_order_, quality);
}

void SearchController::refresh_downloaded(const std::string& download_dir,
                                          const std::string& quality) {
    std::vector<std::string> track_ids, album_ids;
    for (const auto& r : results_) {
        if (r.type == "track") track_ids.push_back(r.id);
        else if (r.type == "album") album_ids.push_back(r.id);
    }

    std::set<std::string> next;
    int format_id = dl::quality_to_format_id(quality);
    for (auto& id : library::downloaded_track_ids(download_dir, track_ids, format_id))
        next.insert(id);
    for (auto& id : library::downloaded_album_ids(download_dir, album_ids, format_id))
        next.insert(id);

    if (next != downloaded_ids_) {
        downloaded_ids_ = std::move(next);
        ++revision_;
    }
}

bool SearchController::is_downloaded(int index) const {
    if (index < 0 || (size_t)index >= results_.size()) return false;
    return downloaded_ids_.count(results_[(size_t)index].id) != 0;
}

} // namespace search
