#pragma once
// ONE implementation of every action an interface can trigger (see ui_actions.hh). The phone and the desktop call
// act() with an ui::Action; what happens, the state it changes and the text it leaves behind are the same on both.
// Nothing here draws or knows an operating system: things only the host can do (open a folder, play a file, copy
// text) are handed in as callbacks, and a host that cannot do one simply leaves it empty.

#include <functional>
#include <string>

#include "account_pool.hh"
#include "download_queue.hh"
#include "library_controller.hh"
#include "search_controller.hh"
#include "settings_controller.hh"
#include "ui_actions.hh"

namespace presenter {

struct HostEffects {
    std::function<void(const std::string& path)> open_folder;   // show a folder in the file manager
    std::function<void(const std::string& path)> play_file;     // open in the default player
    std::function<void(const std::string& text)> copy_text;     // to the clipboard
    std::function<void()> accounts_changed;                     // the host rebuilds its region list
};

enum class Screen { Search, Library, Downloads, Settings };

class AppActions {
public:
    AppActions(account::Pool& pool, search::SearchController& search, libmgr::LibraryController& library,
               settings::SettingsController& settings, DownloadQueue& queue, HostEffects effects = {});

    // Performs `action`. `arg` is an index or a packed value, `text` a string, as listed in ui_actions.hh. Returns
    // whether it did something (false for a no-op such as downloading an empty selection).
    bool act(ui::Action action, int arg = 0, const std::string& text = std::string());

    Screen screen() const { return screen_; }
    int kind_index() const { return kind_; }              // 0..5: Smart, Albums, Tracks, Artists, Playlists, All
    const std::string& query() const { return query_; }
    int region_index() const { return region_; }          // 0 Auto, 1 All, 2.. one per account
    static const char* kind_name(int index);

private:
    void refresh_downloaded();
    account::Pool& pool_;
    search::SearchController& search_;
    libmgr::LibraryController& library_;
    settings::SettingsController& settings_;
    DownloadQueue& queue_;
    HostEffects fx_;
    Screen screen_ = Screen::Search;
    int kind_ = 0;
    int region_ = 0;
    std::string query_;
};

} // namespace presenter
