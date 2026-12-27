#include "app_actions.hh"

#include <algorithm>

namespace presenter {

namespace {
const char* const kKinds[] = {"Smart", "Albums", "Tracks", "Artists", "Playlists", "All"};
const char* const kQualities[] = {"mp3", "flac", "flac-hi", "flac-ultra"};
} // namespace

const char* AppActions::kind_name(int index) {
    return (index >= 0 && index < 6) ? kKinds[index] : kKinds[0];
}

AppActions::AppActions(account::Pool& pool, search::SearchController& search, libmgr::LibraryController& library,
                       settings::SettingsController& settings, DownloadQueue& queue, HostEffects effects)
    : pool_(pool), search_(search), library_(library), settings_(settings), queue_(queue), fx_(std::move(effects)) {}

void AppActions::refresh_downloaded() {
    search_.refresh_downloaded(settings_.config().settings.download_dir.string(), settings_.config().settings.quality);
}

bool AppActions::act(ui::Action action, int arg, const std::string& text) {
    using ui::Action;
    const auto& st = settings_.config().settings;
    switch (action) {
    case Action::SetQueryText:
        query_ = text;
        return true;
    case Action::Search: {
        if (!text.empty()) query_ = text;
        const bool ok = search_.search(query_, kind_name(kind_));
        refresh_downloaded();
        return ok;
    }
    case Action::PickRecentSearch: {
        const auto list = search_.recent().list();
        if (arg < 0 || static_cast<size_t>(arg) >= list.size()) return false;
        query_ = list[static_cast<size_t>(arg)];
        search_.search(query_, kind_name(kind_));
        refresh_downloaded();
        return true;
    }
    case Action::RemoveRecentSearch: search_.recent().remove(text); return true;
    case Action::ClearRecentSearches: search_.recent().clear(); return true;
    case Action::SetFilter:
        // arg = group * 100 + option. A choice searches at once, so the results follow the buttons.
        search_.set_filter(arg / 100, arg % 100);
        if (!query_.empty() || search_.active_filter_count()) {
            search_.search(query_, kind_name(kind_));
            refresh_downloaded();
        }
        return true;
    case Action::ClearFilters:
        search_.clear_filters();
        return true;
    case Action::SetKindTab:
        if (arg < 0 || arg > 5) return false;
        kind_ = arg;
        return true;
    case Action::SetRegion: {
        if (arg < 0) return false;
        region_ = arg;
        account::Selector sel;   // Auto
        if (arg == 1) sel = account::Selector{account::Selector::All};
        else if (arg >= 2) sel = account::Selector{account::Selector::Index, "", arg - 2};
        search_.set_selector(sel);
        return true;
    }
    case Action::SortResults:
        search_.sort(static_cast<search::SortColumn>(arg));
        return true;
    case Action::ToggleSelect: search_.toggle_selected(arg); return true;
    case Action::SelectAll: search_.select_all(); return true;
    case Action::ClearSelection: search_.clear_selection(); return true;
    case Action::RemoveSelected: {
        if (!text.empty()) { search_.deselect(text); return true; }
        const auto& items = search_.selected_items();
        if (arg < 0 || static_cast<size_t>(arg) >= items.size()) return false;
        search_.deselect(items[static_cast<size_t>(arg)].id);
        return true;
    }
    case Action::SetQuality: {
        if (arg < 0 || arg > 3) return false;
        settings_.mutable_settings().quality = kQualities[arg];
        settings_.save();
        refresh_downloaded();
        return true;
    }
    case Action::StartDownload: {
        if (search_.selected_items().empty()) return false;
        std::vector<QueueItem> items;
        const SelectionSummary sum = search_.selection_summary(st.quality);
        for (size_t i = 0; i < search_.selected_items().size(); ++i) {
            const SelectedItem& it = search_.selected_items()[i];
            items.push_back({it.id, it.title, it.type, i < sum.lines.size() ? sum.lines[i].est_bytes : 0});
        }
        QueueContext qc;
        qc.pool = &pool_;
        qc.selector = search_.selector();   // the region the results came from
        qc.quality = st.quality;
        qc.download_dir = st.download_dir.string();
        qc.concurrency = std::max(1, static_cast<int>(st.concurrency));
        queue_.enqueue(qc, items);
        search_.clear_selection();
        return true;
    }
    case Action::ClearFinishedDownloads: queue_.clear_finished(); return true;
    case Action::RetryFailedDownload: queue_.retry(text); return true;
    case Action::OpenDownloadFolder:
        if (!fx_.open_folder) return false;
        fx_.open_folder(text.empty() ? st.download_dir.string() : text);
        return true;
    case Action::LibraryFilter: library_.set_filter_text(text); return true;
    case Action::LibrarySort: library_.sort_by(static_cast<libmgr::LibraryController::SortBy>(arg)); return true;
    case Action::LibraryOpenFolder:
    case Action::LibraryPlay:
    case Action::LibraryCopyPath: {
        const auto& albums = library_.albums();
        if (arg < 0 || static_cast<size_t>(arg) >= albums.size()) return false;
        const auto& a = albums[static_cast<size_t>(arg)];
        std::string dir = library_.root() + "/" + (a.country.empty() ? std::string() : a.country + "/") + a.id;
        if (action == Action::LibraryCopyPath) { if (!fx_.copy_text) return false; fx_.copy_text(dir); return true; }
        if (action == Action::LibraryPlay) { if (!fx_.play_file) return false; fx_.play_file(dir); return true; }
        if (!fx_.open_folder) return false;
        fx_.open_folder(dir);
        return true;
    }
    case Action::LibraryRedownload: {
        const auto& albums = library_.albums();
        if (arg < 0 || static_cast<size_t>(arg) >= albums.size()) return false;
        const auto& a = albums[static_cast<size_t>(arg)];
        QueueContext qc;
        qc.pool = &pool_;
        qc.quality = st.quality;
        qc.download_dir = st.download_dir.string();
        qc.concurrency = std::max(1, static_cast<int>(st.concurrency));
        queue_.enqueue(qc, {{a.id, a.title, "album", 0}});
        return true;
    }
    case Action::LibraryRemove:
        // arg >= 0: that album alone; arg < 0: whatever is selected. Either way the controller asks for confirmation.
        if (arg >= 0) { library_.clear_selection(); library_.toggle_selected(arg); }
        library_.request_delete();
        return true;
    case Action::SignIn:
    {
        // `text` is "email\npassword": one string so the action keeps the same shape on every platform.
        const size_t nl = text.find('\n');
        if (nl == std::string::npos) return false;
        const bool ok = settings_.login_with_password(text.substr(0, nl), text.substr(nl + 1));
        if (ok && fx_.accounts_changed) fx_.accounts_changed();
        return ok;
    }
    case Action::SignInAdvanced:
        return false;   // the host reads the fields and calls SettingsController directly until the form is a presenter
    case Action::AddAccount:
        settings_.add_account();
        if (fx_.accounts_changed) fx_.accounts_changed();
        return true;
    case Action::RemoveAccount:
        settings_.remove_account(arg);
        if (fx_.accounts_changed) fx_.accounts_changed();
        return true;
    case Action::SaveSettings: {
        const bool ok = settings_.save();
        if (fx_.accounts_changed) fx_.accounts_changed();
        return ok;
    }
    case Action::ChooseDownloadFolder:
        settings_.mutable_settings().download_dir = text;
        return true;
    case Action::OpenScreen:
        if (arg < 0 || arg > 3) return false;
        screen_ = static_cast<Screen>(arg);
        if (screen_ == Screen::Library) library_.reload();
        return true;
    case Action::Count_: break;
    }
    return false;
}

} // namespace presenter
