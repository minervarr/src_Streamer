#pragma once
// SearchController — pure logic, no rendering (Controller half of the
// Controller/View split). Owns query text, the parsed filter DSL, live
// results, sort/selection state, and the cheatsheet-panel toggle. Talks to
// kb::QobuzApiService directly, in-process — no subprocess, no argv
// round-trip, which is what fixes the accent-search bug (see query_dsl.hh's
// comment and the refactor plan).
//
// Constructible and drivable without a window: search()/sort()/selection
// methods are exercised headlessly by gui_main.cc's --selftest.

#include "query_dsl.hh"
#include "recent_searches.hh"
#include "selection_summary.hh"

#include <api/service.hh>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "account_pool.hh"

namespace config { struct Account; }

namespace search {

enum class SortColumn {
    None, Title, Artist, Label, Date, Duration, Genre, HiRes, Explicit, Type, Country, Album, Year
};

enum class SortDirection { None, Ascending, Descending };

// One entry in the active sort stack: `col` sorts on that column, `asc`
// is its current direction. Index 0 of the stack is the primary key;
// later entries only break ties left by earlier ones.
struct SortKey {
    SortColumn col;
    bool asc;
};

// Cycles `col`'s state in `keys` without touching any other key's position:
// absent -> appended at the end (lowest priority), ascending; ascending ->
// descending, same slot; descending -> erased. Pure function (no
// SearchController/network needed) so it can be exercised headlessly by
// gui_main.cc's --selftest.
void CycleSortKey(std::vector<SortKey>& keys, SortColumn col);

// Stable-sorts `results` by walking `keys` in order: the first key two rows
// disagree on decides their relative order; if every key agrees they're
// equal, the input's relative order is kept (stable_sort). A no-op when
// `keys` is empty. Pure function, same testability rationale as above.
void ApplySort(std::vector<query_dsl::SearchResult>& results, const std::vector<SortKey>& keys);

// Collapses the same release returned by several accounts into one row whose
// `country` lists every region that offered it ("FR, NZ"). Used after a
// `country:all` search, which asks every account and would otherwise show one
// duplicate per account — burying the very thing the user asked for: where
// can I actually get this? First sighting keeps its position, so the API's
// relevance order survives. Pure function, exposed for the same headless
// testability reason as CycleSortKey/ApplySort above.
void MergeByIdAcrossCountries(std::vector<query_dsl::SearchResult>& rows);

class SearchController {
public:
    // Takes the pool rather than one account, because binding a single
    // account here was the bug: the GUI captured cfg.accounts.front() once
    // at startup, so a dead token in slot 0 broke search permanently and the
    // Settings account picker had no effect on it. `pool` must outlive this.
    //
    // An empty pool (no account configured yet) is a normal state, not an
    // error: has_service() reports it and search() fails gracefully with
    // last_error() rather than crashing.
    explicit SearchController(account::Pool& pool);

    // True when at least one configured account carries a token — i.e. when
    // a search has any chance of working. Whether that account's token is
    // still *valid* is only knowable by asking Qobuz, which search() does.
    bool has_service() const;

    // Which account(s) searches go to. Set from the search bar's country
    // picker; the query's own `country:` term overrides it per-search.
    void set_selector(const account::Selector& sel) { selector_ = sel; ++revision_; }
    const account::Selector& selector() const { return selector_; }

    // Parses `query_text` (the DSL), extracts a base search term and a
    // type hint, calls the matching kb:: search endpoint(s), applies
    // client-side query_dsl::Match/Score, stores results ranked by score
    // (ties broken by the API's own order), bumps revision(). `kind` is the
    // UI type-picker's selection ("smart"/"albums"/"tracks"/"artists"/
    // "playlists"/"all"); "smart" defers to the DSL's type: hint if present,
    // else searches everything. Returns false and fills last_error() on a
    // network/auth failure — never throws.
    bool search(const std::string& query_text, const std::string& kind, int limit = 50);

    const std::vector<query_dsl::SearchResult>& results() const { return results_; }
    // Puts results in place without asking the server: for tests and for the screenshot tool.
    void set_results(std::vector<query_dsl::SearchResult> r) { results_ = std::move(r); ++revision_; }
    const std::string& last_error() const { return last_error_; }

    // See CycleSortKey's doc comment above — this drives the same 3-state
    // cycle against this controller's own results_.
    void sort(SortColumn col);
    const std::vector<SortKey>& sort_keys() const { return sort_keys_; }
    SortDirection sort_direction(SortColumn col) const;
    int sort_priority(SortColumn col) const;  // 0-based rank in sort_keys(), -1 if inactive

    // Selection is keyed by each result's stable `id`, not its row index —
    // sort() reorders results_ in place, so an index-based selection would
    // silently follow whatever row lands at that position instead of the
    // item the user actually picked.
    void toggle_selected(int index);
    bool is_selected(int index) const;
    const std::set<std::string>& selected() const { return selected_ids_; }
    void clear_selection();
    void select_all();                              // every visible result that is not already downloaded
    void deselect(const std::string& id);           // by id: the item may no longer be in the results
    const std::vector<presenter::SelectedItem>& selected_items() const { return selected_order_; }
    // Counts, total size/time and one line per item, for the summary bar or panel.
    presenter::SelectionSummary selection_summary(const std::string& quality) const;

    // Re-checks results_ against the library catalog at `download_dir` for
    // files downloaded in exactly `quality` ("mp3"|"flac"|"flac-hi"|
    // "flac-ultra") — a different quality of the same track/album does not
    // count as downloaded. Call after search() and whenever the active
    // quality setting changes. Batched (one query for tracks, one for
    // albums), safe to call once per results page rather than per row.
    void refresh_downloaded(const std::string& download_dir, const std::string& quality);
    bool is_downloaded(int index) const;

    // Button filters: choices made by clicking instead of typing. Each group's index 0 is "Any". They are joined to the
    // typed text as ordinary query filters (see effective_query), so the box and the buttons always agree.
    enum FilterGroup { FilterDuration = 0, FilterEra, FilterQuality, FilterContent, FilterGroupCount };
    static int filter_option_count(int group);
    static const char* filter_label(int group, int option);
    static const char* filter_group_title(int group);
    void set_filter(int group, int option);
    int filter(int group) const { return filters_[group]; }
    int active_filter_count() const;
    void clear_filters();
    // What is really searched: "(typed text) duration:<3m hires:true". Just the text when no button is active.
    std::string effective_query(const std::string& typed) const;
    // Recent searches: in memory until use_recent_file() gives them a file (the app passes RecentSearches::default_path()).
    presenter::RecentSearches& recent() { return recent_; }
    const presenter::RecentSearches& recent() const { return recent_; }
    void use_recent_file(const std::filesystem::path& file) { recent_ = presenter::RecentSearches(file); ++revision_; }
    // The phone shows the picked items in a sheet that opens from the selection bar.
    bool selection_sheet_open() const { return sheet_open_; }
    void toggle_selection_sheet() { sheet_open_ = !sheet_open_; ++revision_; }
    void toggle_filters() { filters_open_ = !filters_open_; ++revision_; }
    bool filters_open() const { return filters_open_; }

    void toggle_cheatsheet() { cheatsheet_open_ = !cheatsheet_open_; ++revision_; }
    bool cheatsheet_open() const { return cheatsheet_open_; }

    // Monotonic counter bumped on any state change — the view layer uses
    // this to drive animations without duplicating state (scanersito's
    // Controller pattern).
    uint64_t revision() const { return revision_; }

private:
    account::Pool* pool_ = nullptr;
    account::Selector selector_;
    std::vector<query_dsl::SearchResult> results_;
    std::string last_error_;
    std::vector<SortKey> sort_keys_;
    std::set<std::string> selected_ids_;
    std::vector<presenter::SelectedItem> selected_order_;   // what selected_ids_ stands for, in the order picked
    std::set<std::string> downloaded_ids_;
    bool cheatsheet_open_ = false;
    bool filters_open_ = false;
    bool sheet_open_ = false;
    presenter::RecentSearches recent_{std::filesystem::path()};
    int filters_[FilterGroupCount] = {0, 0, 0, 0};
    uint64_t revision_ = 0;
};

} // namespace search
