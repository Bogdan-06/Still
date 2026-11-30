#include "browser.hpp"
#include "chrome.hpp"
#include "prompt.hpp"
#include "updates.hpp"
#include <knownfolders.h>
#include <algorithm>
#include <charconv>
#include <cwchar>
#include <cwctype>
#include <initializer_list>

namespace still {
namespace {
constexpr UINT_PTR DashboardTimer = 3;
bool write_registration(const wchar_t* path,
    std::initializer_list<std::pair<const wchar_t*, std::wstring_view>> values) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const auto saved = std::all_of(values.begin(), values.end(), [key](const auto& entry) {
        const auto& [name, value] = entry;
        return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.data()),
            DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    });
    RegCloseKey(key);
    return saved;
}

bool register_browser() {
    const auto path = executable();
    if (path.empty()) return false;
    const auto command = L"\"" + path.wstring() + L"\"";
    const auto icon = command + L",0";
    const auto open_url = command + L" --open-url \"%1\"";
    constexpr auto progid = L"Still.Url";
    constexpr auto capabilities = L"Software\\Clients\\StartMenuInternet\\Still\\Capabilities";
    // Publish the app entry after its protocol handler and capabilities exist.
    return write_registration(L"Software\\Classes\\Still.Url", {{nullptr, L"Still web link"}, {L"URL Protocol", L""}}) &&
        write_registration(L"Software\\Classes\\Still.Url\\DefaultIcon", {{nullptr, icon}}) &&
        write_registration(L"Software\\Classes\\Still.Url\\shell\\open\\command", {{nullptr, open_url}}) &&
        write_registration(L"Software\\Clients\\StartMenuInternet\\Still", {{nullptr, L"Still"}}) &&
        write_registration(L"Software\\Clients\\StartMenuInternet\\Still\\DefaultIcon", {{nullptr, icon}}) &&
        write_registration(L"Software\\Clients\\StartMenuInternet\\Still\\shell\\open\\command", {{nullptr, command}}) &&
        write_registration(capabilities, {{L"ApplicationName", L"Still"}, {L"ApplicationIcon", icon},
            {L"ApplicationDescription", L"A lightweight Windows browser"}}) &&
        write_registration(L"Software\\Clients\\StartMenuInternet\\Still\\Capabilities\\URLAssociations",
            {{L"http", progid}, {L"https", progid}}) &&
        write_registration(L"Software\\RegisteredApplications", {{L"Still", capabilities}});
}

bool open_default_settings(HWND owner) {
    for (const auto uri : {L"ms-settings:defaultapps?registeredAppUser=Still", L"ms-settings:defaultapps"}) {
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL)) > 32)
            return true;
    }
    return false;
}

std::wstring permission_type(int kind) {
    switch (static_cast<COREWEBVIEW2_PERMISSION_KIND>(kind)) {
    case COREWEBVIEW2_PERMISSION_KIND_MICROPHONE: return L"Microphone";
    case COREWEBVIEW2_PERMISSION_KIND_CAMERA: return L"Camera";
    case COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION: return L"Location";
    case COREWEBVIEW2_PERMISSION_KIND_NOTIFICATIONS: return L"Notifications";
    case COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ: return L"Read clipboard";
    case COREWEBVIEW2_PERMISSION_KIND_OTHER_SENSORS: return L"Sensors";
    case COREWEBVIEW2_PERMISSION_KIND_MULTIPLE_AUTOMATIC_DOWNLOADS: return L"Multiple automatic downloads";
    case COREWEBVIEW2_PERMISSION_KIND_FILE_READ_WRITE: return L"File access";
    default: return L"Website capability";
    }
}
std::wstring decimal(double value, const wchar_t* format) {
    wchar_t text[48]{};
    swprintf(text, std::size(text), format, value);
    return text;
}
void reveal(HWND parent, const fs::path& path) {
    if (!fs::exists(path)) return;
    PIDLIST_ABSOLUTE item{};
    if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr)) && item) {
        SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        CoTaskMemFree(item);
    } else ShellExecuteW(parent, L"open", path.parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
}

void Browser::command(int choice) {
    if (!choice || closing_ || prompt_open()) return;
    if (choice >= PanelSecondary) { panel_action(size_t(choice - PanelSecondary), true); return; }
    if (choice >= PanelRow) { panel_action(size_t(choice - PanelRow), false); return; }
    if (choice >= TabMenu) { show_menu(choice, chrome_->anchor(SelectTab + choice - TabMenu)); return; }
    if (choice >= TabClose) { close_tab(size_t(choice - TabClose)); return; }
    if (choice >= SelectTab) { select_tab(size_t(choice - SelectTab)); return; }
    if (choice >= OpenPinned) {
        int offset = choice - OpenPinned;
        for (const auto& site : bookmarks_) {
            if (!(site.detail & bookmark_pinned) || offset-- != 0) continue;
            const auto existing = std::find_if(tabs_.begin(), tabs_.end(), [&](const Tab& tab) { return tab.url == site.url; });
            if (existing != tabs_.end()) select_tab(size_t(existing - tabs_.begin()));
            else new_tab(site.url);
            break;
        }
        return;
    }
    if (choice >= HomeShortcutMenu) {
        const auto index = size_t(choice - HomeShortcutMenu);
        show_home_shortcut_menu(index, chrome_->anchor(choice));
        return;
    }
    if (choice >= OpenHomeShortcut) {
        const auto index = size_t(choice - OpenHomeShortcut);
        if (new_tab_page() && index < home_shortcuts_.size()) navigate(home_shortcuts_[index].url);
        return;
    }
    auto* item = selected();
    switch (choice) {
    case ImportPasswords: import_passwords(); break;
    case FillSavedLogin: request_saved_login(); break;
    case ShowExtensions: if (!launch_.private_mode) set_panel(Panel::Extensions); break;
    case LoadExtension: load_extension(); break;
    case AddListingExtension: install_listing_extension(); break;
    case InstallStoreExtension: install_store_extension(); break;
    case BrowseExtensionStore: new_tab(L"https://chromewebstore.google.com/"); break;
    case SetDefaultBrowser:
        if (launch_.private_mode) break;
        if (!register_browser()) {
            status(L"Still couldn’t register as a web browser for this Windows account.");
            break;
        }
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
        status(open_default_settings(window_) ? L"Choose Still for web links in Windows Default apps." :
            L"Open Windows Settings → Apps → Default apps and choose Still.");
        break;
    case Back:
        if (panel_ != Panel::None) set_panel(Panel::None);
        else if (item && item->view) item->view->GoBack();
        break;
    case Forward: if (item && item->view) item->view->GoForward(); break;
    case Reload:
        if (item && item->view && panel_ == Panel::None) item->view->Reload();
        else if (item && !item->view) command(RetryEngine);
        else refresh_panel();
        break;
    case Stop: if (item && item->view) item->view->Stop(); break;
    case NewTab: new_tab(); break;
    case CloseTab: close_tab(selected_index()); break;
    case ReopenTab:
        if (!closed_tabs_.empty()) {
            auto reopened = std::move(closed_tabs_.back());
            closed_tabs_.pop_back();
            if (auto* tab = new_tab(std::move(reopened.url))) {
                tab->keep_awake = (reopened.detail & session_keep_awake) != 0;
                tab->pinned = (reopened.detail & session_pinned) != 0;
            }
        }
        break;
    case NextTab: if (tabs_.size() > 1) select_tab((selected_index() + 1) % tabs_.size()); break;
    case PreviousTab: if (tabs_.size() > 1) select_tab((selected_index() + tabs_.size() - 1) % tabs_.size()); break;
    case FocusAddress:
        if (fullscreen_) full_screen(false);
        SetFocus(address_);
        SendMessageW(address_, EM_SETSEL, 0, -1);
        break;
    case FocusHomeSearch:
        if (new_tab_page()) { chrome_->clear_focus(); SetFocus(home_edit_); }
        break;
    case HomeSearchGo:
        if (new_tab_page() && GetWindowTextLengthW(home_edit_))
            navigate(address_to_url(window_text(home_edit_), prefs_.search));
        else if (new_tab_page()) SetFocus(home_edit_);
        break;
    case AddHomeShortcut: edit_home_shortcut({}); break;
    case HomeSearchTab:
        if (GetKeyState(VK_SHIFT) < 0) command(FocusAddress);
        else {
            SetFocus(window_);
            chrome_->focus_control(home_shortcuts_.empty() ? AddHomeShortcut : OpenHomeShortcut);
        }
        break;
    case CycleFocus:
        if (GetFocus() == address_ && new_tab_page()) command(FocusHomeSearch);
        else if (GetFocus() == home_edit_) command(HomeSearchTab);
        else if (GetFocus() == address_) {
            SetFocus(window_);
            chrome_->advance_focus(false, true);
        } else if (GetFocus() == window_ && chrome_->focused_command()) {
            chrome_->clear_focus();
            focus_web();
        } else command(FocusAddress);
        break;
    case ToggleSidebar:
        if (chrome_->compact()) { show_menu(AllTabs, chrome_->anchor(ToggleSidebar)); break; }
        prefs_.sidebar_collapsed = !prefs_.sidebar_collapsed;
        save_preferences();
        refresh(true);
        break;
    case ToggleTabLayout:
        prefs_.horizontal_tabs = !prefs_.horizontal_tabs;
        save_preferences();
        if (panel_ == Panel::Settings) refresh_panel();
        refresh(true);
        break;
    case ToggleMica:
        prefs_.mica = !prefs_.mica;
        save_preferences();
        sync_theme();
        break;
    case TogglePinTab: {
        auto* tab = menu_tab_ >= 0 && size_t(menu_tab_) < tabs_.size() ? &tabs_[size_t(menu_tab_)] : item;
        if (tab) { tab->pinned = !tab->pinned; chrome_->reveal_active_tab(); mark_changed(); refresh(); }
        break;
    }
    case TogglePinSite: {
        auto* tab = menu_tab_ >= 0 && size_t(menu_tab_) < tabs_.size() ? &tabs_[size_t(menu_tab_)] : item;
        if (launch_.private_mode || !tab || !web_url(tab->url)) break;
        auto found = std::find_if(bookmarks_.begin(), bookmarks_.end(), [tab](const auto& row) { return row.url == tab->url; });
        if (found == bookmarks_.end()) found = bookmarks_.insert(bookmarks_.begin(), {tab->url, tab->title, 0});
        found->detail ^= bookmark_pinned;
        if (store_) store_->put(Collection::Bookmarks, *found);
        if (panel_ == Panel::Bookmarks) refresh_panel();
        refresh();
        break;
    }
    case FocusMenu:
    case Menu:
    case AllTabs:
        show_menu(choice, chrome_->anchor(choice == FocusMenu ? Menu : choice));
        break;
    case FocusTabMenu: {
        const int control = chrome_->focused_command();
        if (GetFocus() == window_ && control >= OpenHomeShortcut && control < OpenPinned) {
            const auto index = control - (control >= HomeShortcutMenu ? HomeShortcutMenu : OpenHomeShortcut);
            show_home_shortcut_menu(size_t(index), chrome_->anchor(control));
            break;
        }
        const auto index = GetFocus() == window_ && control >= SelectTab && control < TabMenu
            ? size_t(control - (control >= TabClose ? TabClose : SelectTab)) : selected_index();
        show_menu(TabMenu + int(index), chrome_->anchor(SelectTab + int(index)));
        break;
    }
    case AddressGo: navigate(address_to_url(window_text(address_), prefs_.search)); break;
    case ToggleBookmark:
        if (!item || launch_.private_mode || !web_url(item->url)) break;
        if (auto found = std::find_if(bookmarks_.begin(), bookmarks_.end(),
            [item](const auto& row) { return row.url == item->url; }); found != bookmarks_.end()) {
            if (store_) store_->erase(Collection::Bookmarks, found->url);
            bookmarks_.erase(found);
            status(L"Bookmark removed");
        } else {
            Record row{item->url, item->title};
            if (store_) store_->put(Collection::Bookmarks, row);
            bookmarks_.insert(bookmarks_.begin(), std::move(row));
            status(L"Bookmark saved");
        }
        if (panel_ == Panel::Bookmarks) refresh_panel();
        break;
    case PrivateWindow: spawn_private(); break;
    case ShowFind: show_find(); break;
    case FindNext: find_step(1); break;
    case FindPrevious: find_step(-1); break;
    case HideFind:
        if (find_visible_) { hide_find(); focus_web(); }
        else if (panel_ != Panel::None) set_panel(Panel::None);
        else if (fullscreen_) full_screen(false);
        else if (address_focus_ || GetFocus() == home_edit_) { sync_address(true); focus_web(); }
        break;
    case ShowBookmarks: set_panel(Panel::Bookmarks); break;
    case ShowHistory: set_panel(Panel::History); break;
    case ShowDownloads: set_panel(Panel::Downloads); break;
    case ShowPermissions: set_panel(Panel::Permissions); break;
    case OpenUpdateSettings:
    case ShowSettings: set_panel(Panel::Settings); break;
    case BrowserUpdate: update_action(); break;
    case ShowPerformance: set_panel(Panel::Performance); break;
    case ClosePanel: set_panel(Panel::None); break;
    case ToggleGaming:
        manual_gaming_ = !manual_gaming_;
        update_gaming();
        break;
    case SetGamingLevel:
        prefs_.gaming_level = (prefs_.gaming_level + 1) % 3;
        save_preferences();
        manage_timer();
        refresh();
        break;
    case TogglePrewarm:
        prefs_.prewarm = !prefs_.prewarm;
        save_preferences();
        refresh();
        break;
    case EditGameList:
        if (auto value = edit_value(L"Automatic Gaming Mode",
            L"Enter executable names separated by commas, such as Game.exe. Clear to turn off.",
            prefs_.game_executables, 260)) {
            prefs_.game_executables = *value;
            save_preferences();
            watch_games();
            refresh();
        }
        break;
    case RetryEngine:
        if (item) item->failed = false;
        if (!environment_) engine_attempt_ = 0;
        if (item) load_tab(*item);
        refresh(true);
        break;
    case KeepAwake:
        if (menu_tab_ < 0 || size_t(menu_tab_) >= tabs_.size()) break;
        {
            auto& tab = tabs_[size_t(menu_tab_)];
            tab.keep_awake = !tab.keep_awake;
            if (tab.keep_awake && (tab.state == ResourceState::Suspended || tab.sleep_pending)) resume(tab);
            mark_changed();
            manage_timer();
        }
        refresh();
        break;
    case ReleaseInactive: release_inactive(true); break;
    case Exit: PostMessageW(window_, WM_CLOSE, 0, 0); break;
    case ToggleTheme:
        if (launch_.private_mode) break;
        prefs_.theme = (prefs_.theme + 1) % 3;
        save_preferences();
        sync_theme();
        break;
    case SetBudget:
        if (auto answer = edit_number(L"Memory target", L"Whole MiB of private commit. Enter 0 to turn off the target.",
            prefs_.memory_mib, 16384)) {
            prefs_.memory_mib = *answer;
            save_preferences();
            manage_timer();
            refresh();
        }
        break;
    case SetSleep:
        if (auto answer = edit_number(L"Inactive tabs", L"Minutes before eligible tabs can sleep. Enter 0 to turn off idle sleep.",
            prefs_.sleep_minutes, 120)) {
            prefs_.sleep_minutes = *answer;
            save_preferences();
            manage_timer();
            refresh();
        }
        break;
    case ToggleBlockers:
        prefs_.blockers = !prefs_.blockers;
        save_preferences();
        status(L"Reload pages to apply the tracker setting");
        break;
    case ToggleRestore:
        if (launch_.private_mode) break;
        prefs_.restore = !prefs_.restore;
        save_preferences();
        save_session();
        refresh();
        break;
    case SearchEngine: {
        enum { Google = 1, DuckDuckGo, Bing, Brave, Custom };
        PromptSpec menu;
        menu.anchor = chrome_->anchor(SearchEngine);
        menu.items = {{Google, L"Google"}, {DuckDuckGo, L"DuckDuckGo"}, {Bing, L"Bing"},
            {Brave, L"Brave Search"}, {Custom, L"Custom URL…"}};
        const int selection = ask(std::move(menu)).action;
        if (selection == Custom) { command(EditCustomSearch); break; }
        const wchar_t* urls[]{nullptr, L"https://www.google.com/search?q=%s", L"https://duckduckgo.com/?q=%s",
            L"https://www.bing.com/search?q=%s", L"https://search.brave.com/search?q=%s"};
        if (selection >= Google && selection <= Brave) {
            prefs_.search = urls[selection];
            save_preferences();
            refresh(true);
        }
        break;
    }
    case EditCustomSearch:
        if (auto answer = edit_value(L"Custom search engine",
            L"HTTPS search URL with %s where the search terms go.", prefs_.search, 2048)) {
            if (!valid_search(*answer)) { status(L"Use a valid HTTPS URL with one %s placeholder"); break; }
            prefs_.search = std::move(*answer);
            save_preferences();
            refresh();
        }
        break;
    case ClearList:
        if (panel_ == Panel::History && store_ &&
            confirm(L"Clear browsing history?", L"This removes the pages in Still’s history.", L"Clear history")) {
            store_->clear(Collection::History);
            refresh_panel();
        }
        break;
    case DownloadFolder: {
        const auto directory = known_folder(FOLDERID_Downloads);
        if (!directory.empty()) ShellExecuteW(window_, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case ShowStatus:
        if (item && web_url(item->url)) {
            const auto origin = web_origin(item->url);
            const auto message = origin + (origin.starts_with(L"https://") ? L"\n\nHTTPS address"
                : L"\n\nHTTP address · connection can be read or modified in transit");
            inform(L"Page address", message);
        }
        break;
    }
}

void Browser::mouse_menu(int choice, POINT pt) { show_menu(choice, pt); }
void Browser::show_menu(int choice, POINT pt) {
    PromptSpec menu;
    menu.anchor = pt;
    auto add = [&](int id, std::wstring_view title, UINT flags = 0) {
        const auto split = title.find(L'\t');
        const auto hint = split == std::wstring_view::npos ? std::wstring_view{} : title.substr(split + 1);
        menu.items.push_back({id, std::wstring(title.substr(0, split)), std::wstring(hint),
            !(flags & MF_GRAYED), bool(flags & MF_CHECKED)});
    };
    auto separator = [&] { menu.items.push_back({}); };
    if (choice == AllTabs) {
        for (size_t i = 0; i < tabs_.size(); ++i) {
            auto title = tabs_[i].title;
            if (title.size() > 64) title = title.substr(0, 63) + L"…";
            add(SelectTab + int(i), title, i == selected_index() ? MF_CHECKED : 0);
        }
        int pinned{};
        for (const auto& site : bookmarks_) if ((site.detail & bookmark_pinned) && pinned < 16) {
            if (!pinned) separator();
            auto label = L"Pinned: " + (site.label.empty() ? web_origin(site.url) : site.label);
            add(OpenPinned + pinned++, label);
        }
    } else if (choice >= TabMenu && size_t(choice - TabMenu) < tabs_.size()) {
        menu_tab_ = choice - TabMenu;
        const auto& tab = tabs_[size_t(menu_tab_)];
        add(TogglePinTab, tab.pinned ? L"Unpin tab" : L"Pin tab");
        if (!launch_.private_mode && web_url(tab.url)) {
            const bool pinned = std::any_of(bookmarks_.begin(), bookmarks_.end(), [&](const Record& row) {
                return row.url == tab.url && (row.detail & bookmark_pinned);
            });
            add(TogglePinSite, pinned ? L"Unpin website" : L"Pin website");
        }
        add(KeepAwake, L"Keep tab awake", tab.keep_awake ? MF_CHECKED : 0);
        add(TabClose + menu_tab_, L"Close tab");
    } else {
        add(NewTab, L"New tab\tCtrl+T");
        add(PrivateWindow, L"New private window\tCtrl+Shift+N");
        add(ReopenTab, L"Reopen closed tab\tCtrl+Shift+T", closed_tabs_.empty() ? MF_GRAYED : 0);
        separator();
        add(AllTabs, L"All tabs");
        add(ShowBookmarks, L"Bookmarks\tCtrl+Shift+B", launch_.private_mode ? MF_GRAYED : 0);
        add(ShowHistory, L"History\tCtrl+H", launch_.private_mode ? MF_GRAYED : 0);
        add(ShowDownloads, L"Downloads\tCtrl+J");
        add(ShowPermissions, L"Site permissions");
        if (!launch_.private_mode) add(FillSavedLogin, L"Fill saved login…");
        if (!launch_.private_mode) add(ShowExtensions, L"Extensions");
        add(ShowFind, L"Find in page\tCtrl+F");
        separator();
        add(ToggleTabLayout, prefs_.horizontal_tabs ? L"Vertical tabs" : L"Horizontal tabs");
        if (!prefs_.horizontal_tabs) add(ToggleSidebar, chrome_->compact() ? L"Show tabs" :
            prefs_.sidebar_collapsed ? L"Show sidebar" : L"Hide sidebar");
        add(ToggleGaming, L"Gaming Mode", gaming_ ? MF_CHECKED : 0);
        add(ShowPerformance, L"Performance\tCtrl+Shift+P");
        if (updates_ && updates_->attention()) add(OpenUpdateSettings,
            updates_->state() == UpdateState::ready ? L"Update ready to install" : L"Still update available");
        add(ShowSettings, L"Settings");
        separator();
        add(Exit, L"Exit\tAlt+F4");
    }
    command(ask(std::move(menu)).action);
    menu_tab_ = -1;
}
void Browser::edit_home_shortcut(std::optional<size_t> index) {
    if (launch_.private_mode || !new_tab_page() || !store_ || !startup_complete_ || storage_failed_) return;
    if (index && *index >= home_shortcuts_.size()) return;
    if (!index && home_shortcuts_.size() >= home_shortcut_limit) return;
    const auto before = index ? std::optional(home_shortcuts_[*index]) : std::nullopt;
    PromptSpec spec;
    spec.title = before ? L"Edit shortcut" : L"Add shortcut";
    spec.fields = {{L"Name (optional)", before ? before->label : L"", 100},
        {L"Website address", before ? before->url : L""}};
    spec.buttons = {{IDCANCEL, L"Cancel"}, {IDOK, L"Save"}};
    spec.initial_field = before ? 0 : 1;
    spec.primary = spec.enter = IDOK;
    spec.validate = [this, before](const auto& fields) -> std::wstring {
        const auto url = shortcut_address(fields[1]);
        if (url.empty()) return L"Enter a valid website address.";
        for (const auto& shortcut : home_shortcuts_)
            if (shortcut.url == url && (!before || before->url != url))
                return L"That site is already on this page.";
        return {};
    };
    auto reply = ask(std::move(spec));
    if (reply.action != IDOK || closing_ || !new_tab_page()) return;
    auto url = shortcut_address(std::move(reply.values[1]));
    auto name = std::move(reply.values[0]);
    const auto first = name.find_first_not_of(L" \t");
    if (first == std::wstring::npos) {
        name = web_origin(url);
        name.erase(0, name.find(L"://") + 3);
        if (name.starts_with(L"www.")) name.erase(0, 4);
    } else name = name.substr(first, name.find_last_not_of(L" \t") - first + 1);
    Record item{std::move(url), std::move(name), 0};
    if (index && *index < home_shortcuts_.size() && home_shortcuts_[*index].url == before->url) {
        store_->update_home_shortcut(before->url, item);
        home_shortcuts_[*index] = std::move(item);
    } else if (!index) {
        store_->put(Collection::HomeShortcuts, item);
        home_shortcuts_.push_back(std::move(item));
    }
    status(L"");
}

void Browser::show_home_shortcut_menu(size_t index, POINT at) {
    if (!new_tab_page() || index >= home_shortcuts_.size()) return;
    const auto url = home_shortcuts_[index].url;
    PromptSpec menu;
    menu.anchor = at;
    menu.items = {{1, L"Edit shortcut…"}, {2, L"Remove shortcut"}};
    const auto action = ask(std::move(menu)).action;
    if (!new_tab_page() || !store_ || storage_failed_ || index >= home_shortcuts_.size() ||
        home_shortcuts_[index].url != url) return;
    if (action == 1) edit_home_shortcut(index);
    else if (action == 2) {
        store_->erase(Collection::HomeShortcuts, home_shortcuts_[index].url);
        home_shortcuts_.erase(home_shortcuts_.begin() + static_cast<ptrdiff_t>(index));
        chrome_->clear_focus();
        status(L"");
    }
}

void Browser::set_panel(Panel panel) {
    if (panel == panel_) return;
    if (launch_.private_mode && (panel == Panel::Bookmarks || panel == Panel::History)) {
        status(L"Private windows keep no bookmarks or browsing history");
        return;
    }
    if (fullscreen_) full_screen(false);
    hide_find();
    if (panel_ == Panel::Performance) KillTimer(window_, DashboardTimer);
    if (panel_ == Panel::Extensions && !extensions_busy_) close_extensions();
    if (panel == Panel::Extensions && !extensions_busy_) store_extension_id_ = selected_store_id();
    panel_ = panel;
    panel_records_.clear();
    if (panel_ == Panel::Performance) {
        last_sample_ = {};
        cpu_ = -1;
        SetTimer(window_, DashboardTimer, 1800, nullptr);
        request_sample(Sampling::Dashboard);
    }
    refresh_panel();
    if (panel == Panel::None) focus_web();
    else SetFocus(window_);
    refresh(true);
}
void Browser::refresh_panel() {
    if (panel_ == Panel::Downloads && !store_) panel_records_ = private_downloads_;
    if (store_ && panel_ == Panel::Downloads) store_->list(Collection::Downloads);
    if (store_ && panel_ == Panel::History) store_->list(Collection::History);
    if (panel_ == Panel::Extensions) refresh_extensions();
    refresh();
}
void Browser::panel_action(size_t index, bool secondary) {
    if (panel_ == Panel::Extensions) { change_extension(index, secondary); return; }
    const auto collection = panel_;
    auto* records = &panel_records_;
    if (collection == Panel::Bookmarks) records = &bookmarks_;
    if (collection == Panel::Permissions) records = &permissions_;
    if (index >= records->size()) return;
    const auto row = (*records)[index];
    switch (collection) {
    case Panel::Bookmarks:
    case Panel::History:
        if (secondary) {
            if (store_) store_->erase(collection == Panel::Bookmarks ? Collection::Bookmarks : Collection::History, row.url);
            records->erase(records->begin() + static_cast<ptrdiff_t>(index));
            refresh_panel();
        } else navigate(row.url);
        break;
    case Panel::Permissions:
        if (secondary) {
            if (store_) store_->erase(Collection::Permissions, row.url, row.detail);
            records->erase(records->begin() + static_cast<ptrdiff_t>(index));
            // A renderer can cache a permission decision for the current document.
            status(L"Permission reset. Reload open pages from this site.");
        }
        break;
    case Panel::Downloads:
        if (secondary) {
            auto found = std::find_if(downloads_.begin(), downloads_.end(), [&](const Download& item) { return row.url == item.path; });
            if (found != downloads_.end()) { auto op = found->operation; op->Cancel(); }
            else {
                if (store_) store_->erase(Collection::Downloads, row.url);
                else std::erase_if(private_downloads_, [&](const Record& record) { return record.url == row.url; });
                records->erase(records->begin() + static_cast<ptrdiff_t>(index));
                refresh_panel();
            }
        } else {
            std::error_code error;
            if (row.detail == int(COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) && fs::exists(row.url, error))
                reveal(window_, row.url);
            else status(L"Download file isn't available to show");
        }
        break;
    default: break;
    }
}

std::vector<Row> Browser::rows() {
    using enum Panel;
    if (panel_ == Extensions) return extension_rows();
    if (panel_ == Settings) {
        const wchar_t* themes[]{L"System", L"Light", L"Dark"};
        const wchar_t* gaming_levels[]{L"Gentle", L"Balanced", L"Aggressive"};
        auto search = prefs_.search;
        if (const auto token = search.find(L"%s"); token != std::wstring::npos) search.replace(token, 2, L"search");
        return {
            {L"Appearance", L"Browser theme and website color preference", launch_.private_mode ? L"Dark" : themes[prefs_.theme],
                launch_.private_mode ? 0 : ToggleTheme},
            {L"Tab layout", L"Place tabs in the sidebar or above the toolbar", prefs_.horizontal_tabs ? L"Horizontal" : L"Vertical", ToggleTabLayout},
            {L"Mica", L"Use the Windows title bar material when available", prefs_.mica ? L"On" : L"Off", ToggleMica},
            {L"Quick add to default app", L"Choose Still for web links in Windows Settings", L"Open",
                launch_.private_mode ? 0 : SetDefaultBrowser},
            {L"Import passwords", L"Choose a Firefox passwords CSV", importing_passwords_ ? L"Importing…" : L"Import",
                launch_.private_mode || importing_passwords_ ? 0 : ImportPasswords},
            update_row(),
            {L"Extensions", L"Load and manage unpacked browser extensions", L"Open", launch_.private_mode ? 0 : ShowExtensions},
            {L"Search engine", web_origin(search), L"Change", SearchEngine},
            {L"Tracker and ad blocking", L"Block requests to common third-party advertising hosts",
                prefs_.blockers ? L"On" : L"Off", ToggleBlockers},
            {L"Restore session", L"Reopen the selected page. Other tabs load when selected.",
                launch_.private_mode ? L"Private" : (prefs_.restore ? L"On" : L"Off"),
                launch_.private_mode ? 0 : ToggleRestore},
            {L"Memory target", L"Best-effort private commit across Still and its web processes",
                prefs_.memory_mib ? std::to_wstring(prefs_.memory_mib) + L" MiB" : L"Off", SetBudget},
            {L"Inactive tab sleep", L"Delay before eligible background pages can be suspended",
                prefs_.sleep_minutes ? std::to_wstring(prefs_.sleep_minutes) + L" min" : L"Off", SetSleep},
            {L"Gaming Mode memory saving", L"Choose how soon eligible inactive tabs sleep and unload.",
                gaming_levels[prefs_.gaming_level], SetGamingLevel},
            {L"Automatic Gaming Mode", L"Activate for listed game executables while they are in the foreground.",
                prefs_.game_executables.empty() ? L"Off" : L"Configured", EditGameList},
            {L"Prepare the web engine while typing", L"Start WebView2 after an address entry pause when memory allows.",
                prefs_.prewarm ? L"On" : L"Off", TogglePrewarm}
        };
    }
    if (panel_ == Performance) {
        size_t active{}, asleep{}, unloaded{}, native{}, starting{}, protected_count{};
        for (auto& item : tabs_) {
            if (item.keep_awake || item.protected_document || tab_downloading(item.key.id)) ++protected_count;
            switch (item.state) {
            case ResourceState::Active: ++active; break;
            case ResourceState::Suspended: ++asleep; break;
            case ResourceState::Unloaded: ++unloaded; break;
            case ResourceState::Native: ++native; break;
            case ResourceState::Starting: ++starting; break;
            }
        }
        const bool sampled = last_sample_.time != Clock::time_point{};
        const auto sampling = sampled ? std::to_wstring(last_sample_.processes.size()) + L" readable processes" : L"Sampling…";
        std::wstring reclaim = L"Awaiting an unload";
        if (reclaimed_) reclaim = (*reclaimed_ < 0 ? L"−" : L"+") + mib(uint64_t(std::abs(*reclaimed_)));
        return {
            {L"Private commit", sampling, sampled ? mib(last_sample_.private_commit) : L"—"},
            {L"Working set", L"Summed across processes · shared pages may be counted twice",
                sampled ? mib(last_sample_.working) : L"—"},
            {L"CPU utilization", L"Share of total logical CPU capacity", cpu_ < 0 ? L"—" : decimal(cpu_, L"%.2f%%")},
            {L"Startup", L"Native window / first web controller ready", decimal(visible_ms_, L"%.0f ms") + L" / " +
                (ready_ms_ > 0 ? decimal(ready_ms_, L"%.0f ms") : L"—")},
            {L"Tab resources", std::to_wstring(native) + L" native · " + std::to_wstring(protected_count) +
                L" protected · " + std::to_wstring(starting) + L" starting",
                std::to_wstring(active) + L" live · " + std::to_wstring(asleep) + L" asleep · " + std::to_wstring(unloaded) + L" unloaded"},
            {L"Memory reclaimed", reclaimed_tabs_ ? std::to_wstring(reclaimed_tabs_) + L" in last unload batch · observed private commit delta" :
                L"Process-level measurement after eligible tabs unload", reclaim},
            {L"Process attribution", L"Still + this profile's WebView2 processes. Renderers can be shared between tabs.",
                last_sample_.missed ? std::to_wstring(last_sample_.missed) + L" unreadable" : L""},
            {L"Gaming Mode", L"Adjusts inactive tab policy inside Still",
                detected_game_ && !manual_gaming_ ? L"Automatic" : (gaming_ ? L"On" : L"Off"), ToggleGaming},
            {L"Release inactive tabs", L"Unload safely suspended tabs and check eligible live tabs", L"Release", ReleaseInactive}
        };
    }
    auto* records = &panel_records_;
    if (panel_ == Bookmarks) records = &bookmarks_;
    if (panel_ == Permissions) records = &permissions_;
    if (panel_ == None) return {};
    std::vector<Row> list;
    if (panel_ == History && !records->empty())
        list.push_back({L"Clear history", L"Remove entries from the browsing history list", L"Clear", ClearList});
    if (panel_ == Downloads)
        list.push_back({L"Downloads folder", L"View downloaded files in Windows Explorer", L"Open", DownloadFolder});
    for (size_t i = 0; i < records->size() && i < 300; ++i) {
        const auto& record = (*records)[i];
        auto command = PanelRow + int(i);
        if (panel_ == Permissions) {
            list.push_back({record.url, permission_type(record.detail), record.label, command, true});
        } else if (panel_ == Downloads) {
            const wchar_t* state = L"Interrupted";
            if (record.detail == int(COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED)) state = L"Completed";
            else if (record.detail == int(COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS)) state = L"In progress";
            list.push_back({record.label, record.url, state, command, true});
        } else list.push_back({record.label.empty() ? record.url : record.label, record.url, L"", command, true});
    }
    if (records->empty()) {
        switch (panel_) {
        case Bookmarks: list.push_back({L"No bookmarks", L"Use Ctrl+D or the star next to the address bar."}); break;
        case History: list.push_back({L"No browsing history", L"Visited pages appear here."}); break;
        case Downloads: list.push_back({L"No downloads", L"Downloads from this window appear here as they start."}); break;
        case Permissions: list.push_back({L"No saved site decisions", L"Permission decisions you choose to remember appear here."}); break;
        default: break;
        }
    }
    return list;
}
ChromeModel Browser::model() {
    ChromeModel m;
    m.dark = dark_;
    m.private_mode = launch_.private_mode;
    m.gaming = gaming_;
    m.panel = panel_;
    m.find = find_visible_;
    m.find_count = find_count_;
    m.active_index = selected_index();
    m.address_focus = address_focus_;
    m.update_pending = updates_ && updates_->attention();
    if (store_bar_visible()) {
        const auto id = selected_store_id();
        const bool installed = std::any_of(extensions_.begin(), extensions_.end(), [&](const auto& entry) {
            return entry.id == id;
        });
        if (extensions_busy_ || extension_context_pending_) m.store_action = L"Working…";
        else if (installed) { m.store_action = L"Manage"; m.store_command = ShowExtensions; }
        else { m.store_action = L"Add to Still"; m.store_command = AddListingExtension; }
        if (store_extension_id_ == id) m.store_detail = extension_status_;
    }
    m.new_tab_page = new_tab_page();
    m.can_add_home_shortcut = m.new_tab_page && !m.private_mode && startup_complete_ && !storage_failed_;
    if (m.new_tab_page && !m.private_mode)
        for (const auto& shortcut : home_shortcuts_) m.home_shortcuts.push_back(shortcut.label);
    m.status = status_;
    if (storage_failed_ && m.status.empty()) m.status = L"Local storage unavailable";
    for (const auto& item : tabs_)
        m.tabs.push_back({item.title, item.state, item.key.id == active_id_, item.pinned, item.loading});
    if (!launch_.private_mode) {
        for (const auto& site : bookmarks_) {
            if (site.detail & bookmark_pinned) m.pinned_sites.push_back(site.label.empty() ? web_origin(site.url) : site.label);
            if (m.pinned_sites.size() == 4) break;
        }
    }
    if (auto* item = selected()) {
        m.stop = item->loading;
        m.engine_failed = engine_failed_ || item->failed;
        m.back = item->back;
        m.forward = item->forward;
        m.bookmarked = std::any_of(bookmarks_.begin(), bookmarks_.end(), [&](const Record& row) { return row.url == item->url; });
        m.pinned_site = std::any_of(bookmarks_.begin(), bookmarks_.end(), [&](const Record& row) {
            return row.url == item->url && (row.detail & bookmark_pinned);
        });
        m.https = item->url.starts_with(L"https://");
        m.drawing_home = item->url == L"about:blank" || !item->controller || item->failed;
    }
    switch (panel_) {
    case Panel::None: break;
    case Panel::History: m.header = L"History"; m.subheading = L"Recently visited pages"; break;
    case Panel::Bookmarks: m.header = L"Bookmarks"; m.subheading = L"Pages you saved to come back to"; break;
    case Panel::Settings: m.header = L"Settings"; m.subheading = L"Customize browsing, startup and background tabs"; break;
    case Panel::Permissions: m.header = L"Site permissions"; m.subheading = L"Allow and block decisions by website"; break;
    case Panel::Downloads: m.header = L"Downloads"; m.subheading = L"Download activity and saved files"; break;
    case Panel::Performance: m.header = L"Performance"; m.subheading = L"Live measurements for this browser profile"; break;
    case Panel::Extensions: m.header = L"Extensions"; break;
    }
    if (panel_ != Panel::None) m.rows = rows();
    return m;
}

void Browser::show_find() {
    auto* item = selected();
    if (!item || !item->view || item->url == L"about:blank") return;
    set_panel(Panel::None);
    auto view = item->view.as<ICoreWebView2_28>();
    if (!view || FAILED(view->get_Find(find_.put())) || !find_) {
        status(L"Find in page requires an updated WebView2 Runtime");
        return;
    }
    if (!find_visible_) {
        EventRegistrationToken token{};
        auto count = callback<ICoreWebView2FindMatchCountChangedEventHandler>(
            [this, weak = guard()](ICoreWebView2Find*, IUnknown*) { if (live(weak)) update_find_count(); });
        auto index = callback<ICoreWebView2FindActiveMatchIndexChangedEventHandler>(
            [this, weak = guard()](ICoreWebView2Find*, IUnknown*) { if (live(weak)) update_find_count(); });
        find_->add_MatchCountChanged(count.get(), &token);
        match_token_ = token;
        token = {};
        find_->add_ActiveMatchIndexChanged(index.get(), &token);
        find_token_ = token;
    }
    find_visible_ = true;
    find_count_.clear();
    refresh(true);
    SetFocus(find_edit_);
    SendMessageW(find_edit_, EM_SETSEL, 0, -1);
    find_step(0);
}
void Browser::hide_find() {
    if (find_) {
        find_->remove_MatchCountChanged(match_token_);
        find_->remove_ActiveMatchIndexChanged(find_token_);
        find_->Stop();
        find_.reset();
    }
    if (find_visible_) {
        find_visible_ = false;
        find_count_.clear();
        refresh(true);
    }
}
void Browser::find_step(int step) {
    if (!find_visible_ || !find_) {
        if (step != 0) show_find();
        return;
    }
    if (step == 1) { find_->FindNext(); return; }
    if (step == -1) { find_->FindPrevious(); return; }
    auto term = window_text(find_edit_);
    if (term.empty()) { find_->Stop(); find_count_.clear(); refresh(); return; }
    auto environment = environment_.as<ICoreWebView2Environment15>();
    Com<ICoreWebView2FindOptions> options;
    if (!environment || FAILED(environment->CreateFindOptions(options.put())) || !options) return;
    options->put_FindTerm(term.c_str());
    options->put_SuppressDefaultFindDialog(TRUE);
    auto finished = callback<ICoreWebView2FindStartCompletedHandler>(
        [this, weak = guard()](HRESULT result) { if (live(weak) && SUCCEEDED(result)) update_find_count(); });
    find_->Start(options.get(), finished.get());
}
void Browser::update_find_count() {
    if (!find_ || !find_visible_) return;
    INT32 count{}, index{};
    find_->get_MatchCount(&count);
    find_->get_ActiveMatchIndex(&index);
    if (!launch_.metrics.empty() && count >= 0)
        SetPropW(window_, L"Still.FindMatches", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(count)));
    find_count_ = count > 0 ? std::to_wstring(std::max(0, index) + 1) + L" / " + std::to_wstring(count) : L"0 matches";
    refresh();
}
} // namespace still
