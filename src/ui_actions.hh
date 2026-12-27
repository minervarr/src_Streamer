#pragma once
// Every action an interface can trigger on a presenter. This list is the contract of the PARITY RULE: whatever one
// interface can do the other can do. Each interface must reference every action below (as `ui::Action::<Name>`) in its
// own sources; test_Streamer/tests/parity_test.cc fails when one does not, unless the action is declared impossible
// for that platform in kImpossible with the technical reason AND src_Streamer/ESSENCE.tex repeats it.
//
// Adding a capability means: add it to a presenter, add its action here, wire it in BOTH interfaces.

#include <cstddef>

namespace ui {

// X(Name, what it does)
#define STREAMER_UI_ACTIONS(X) \
  X(Search, "run the typed search") \
  X(SetQueryText, "edit the search text") \
  X(PickRecentSearch, "put a recent search in the field and run it") \
  X(RemoveRecentSearch, "forget one recent search") \
  X(ClearRecentSearches, "forget all recent searches") \
  X(SetFilter, "choose one option of a filter group") \
  X(ClearFilters, "remove every button filter") \
  X(SetKindTab, "show all/albums/tracks/artists/playlists") \
  X(SetRegion, "choose the region or account that answers") \
  X(SortResults, "sort the results by a column") \
  X(ToggleSelect, "mark or unmark one result") \
  X(SelectAll, "mark every visible result") \
  X(ClearSelection, "unmark everything") \
  X(RemoveSelected, "remove one item from the selection summary") \
  X(SetQuality, "choose the download quality") \
  X(StartDownload, "download the selection") \
  X(ClearFinishedDownloads, "forget finished downloads") \
  X(RetryFailedDownload, "download a failed item again") \
  X(OpenDownloadFolder, "open the folder of a finished download") \
  X(LibraryFilter, "filter the library by text") \
  X(LibrarySort, "sort the library by a column") \
  X(LibraryOpenFolder, "open a library item's folder") \
  X(LibraryPlay, "play a library item in the default app") \
  X(LibraryCopyPath, "copy a library item's path") \
  X(LibraryRedownload, "download a library item again") \
  X(LibraryRemove, "remove an item from the library") \
  X(SignIn, "sign in with e-mail and password") \
  X(SignInAdvanced, "sign in with app id and secret") \
  X(AddAccount, "add an account") \
  X(RemoveAccount, "remove an account") \
  X(SaveSettings, "save the settings") \
  X(ChooseDownloadFolder, "choose where downloads are saved") \
  X(OpenScreen, "go to search, library, downloads or settings")

enum class Action {
#define X(name, what) name,
    STREAMER_UI_ACTIONS(X)
#undef X
    Count_
};

inline const char* action_name(Action a) {
    static const char* const names[] = {
#define X(name, what) #name,
        STREAMER_UI_ACTIONS(X)
#undef X
    };
    return names[static_cast<size_t>(a)];
}

enum class Platform { Desktop, Phone };

// An action one platform cannot offer, with the technical reason. Empty for now: everything is possible on both.
struct Impossible { Action action; Platform platform; const char* reason; };
inline constexpr size_t kImpossibleCount = 0;
inline const Impossible* impossible_list() { return nullptr; }

} // namespace ui
