#include "browser.hpp"
#include "chrome.hpp"
#include "prompt.hpp"
#include "updates.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <knownfolders.h>
#include <shlwapi.h>
#include <urlmon.h>
#include <algorithm>
#include <cwctype>
#include <fstream>

namespace still {
namespace {
constexpr UINT_PTR SaveTimer = 1, PolicyTimer = 2, DashboardTimer = 3, ReclaimTimer = 4, PrewarmTimer = 7;
constexpr size_t max_tabs = 256;
void hide_blank(Tab& tab) {
    if (tab.controller && tab.visible && SUCCEEDED(tab.controller->put_IsVisible(FALSE))) tab.visible = false;
}
Com<IUri> parsed_url(std::wstring_view url) {
    Com<IUri> uri;
    const std::wstring copy(url);
    CreateUri(copy.c_str(), Uri_CREATE_CANONICALIZE | Uri_CREATE_NO_IE_SETTINGS, 0, uri.put());
    return uri;
}
std::wstring bstr_string(BSTR raw) {
    std::wstring value = raw ? std::wstring(raw, SysStringLen(raw)) : L"";
    SysFreeString(raw);
    return value;
}
std::wstring encode(std::wstring_view input) {
    const auto size = static_cast<int>(input.size());
    std::string utf8(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, input.data(), size, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, input.data(), size, utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
    std::wstring escaped;
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    for (unsigned char value : utf8) {
        if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
            (value >= '0' && value <= '9') || value == '-' || value == '_' || value == '.' || value == '~') {
            escaped.push_back(wchar_t(value));
        } else {
            escaped.append({L'%', hex[value >> 4], hex[value & 15]});
        }
    }
    return escaped;
}
std::wstring trim(std::wstring value) {
    const auto non_space = [](wchar_t c) { return !iswspace(c); };
    const auto head = std::find_if(value.begin(), value.end(), non_space);
    const auto tail = std::find_if(value.rbegin(), value.rend(), non_space).base();
    return head < tail ? std::wstring(head, tail) : L"";
}
}
bool web_url(std::wstring_view url) {
    if (url.size() > 32768) return false;
    auto uri = parsed_url(url);
    DWORD scheme{};
    BOOL host{};
    return uri && SUCCEEDED(uri->GetScheme(&scheme)) && (scheme == URL_SCHEME_HTTP || scheme == URL_SCHEME_HTTPS) &&
        SUCCEEDED(uri->HasProperty(Uri_PROPERTY_HOST, &host)) && host;
}
std::wstring web_origin(std::wstring_view url) {
    auto uri = parsed_url(url);
    DWORD scheme{}, port{};
    BSTR raw{};
    if (!uri || FAILED(uri->GetScheme(&scheme)) ||
        (scheme != URL_SCHEME_HTTP && scheme != URL_SCHEME_HTTPS) || FAILED(uri->GetHost(&raw))) return {};
    auto host = bstr_string(raw);
    if (host.empty()) return {};
    if (host.find(L':') != std::wstring::npos && host.front() != L'[') host = L"[" + host + L"]";
    const bool secure = scheme == URL_SCHEME_HTTPS;
    auto result = std::wstring(secure ? L"https://" : L"http://") + host;
    if (uri->GetPort(&port) == S_OK && port != (secure ? 443u : 80u))
        result += L":" + std::to_wstring(port);
    return result;
}
bool valid_search(std::wstring_view pattern) {
    const auto token = pattern.find(L"%s");
    const auto suffix = pattern.find_first_of(L"/?", 8);
    if (!pattern.starts_with(L"https://") || suffix == std::wstring_view::npos ||
        token == std::wstring_view::npos || token <= suffix ||
        pattern.find(L"%s", token + 2) != std::wstring_view::npos) return false;
    std::wstring example(pattern);
    example.replace(token, 2, L"search");
    return web_url(example);
}
namespace {
std::wstring website_address(const std::wstring& value) {
    if (web_url(value)) return value;
    if (value.find(L"://") != std::wstring::npos) return {};
    if (std::none_of(value.begin(), value.end(), [](wchar_t c) { return iswspace(c); })) {
        auto host = value.substr(0, value.find_first_of(L"/?#"));
        const bool local = host == L"localhost" || host.starts_with(L"localhost:") ||
            host.starts_with(L"127.") || host.starts_with(L"[::1]");
        if (local || host.find(L'.') != std::wstring::npos) {
            auto url = std::wstring(local ? L"http://" : L"https://") + value;
            if (web_url(url)) return url;
        }
    }
    return {};
}
}
std::wstring shortcut_address(std::wstring value) {
    const auto url = website_address(trim(std::move(value)));
    if (url.empty() || web_origin(url).empty()) return {};
    auto uri = parsed_url(url);
    BOOL user_info{};
    BSTR canonical{};
    if (!uri || FAILED(uri->HasProperty(Uri_PROPERTY_USER_INFO, &user_info)) || user_info ||
        FAILED(uri->GetAbsoluteUri(&canonical))) return {};
    return bstr_string(canonical);
}
std::wstring address_to_url(std::wstring value, std::wstring_view search) {
    value = trim(std::move(value));
    if (value.empty() || value == L"about:blank") return L"about:blank";
    if (auto website = website_address(value); !website.empty()) return website;
    if (value.find(L"://") != std::wstring::npos) return {};
    auto pattern = std::wstring(valid_search(search) ? search : L"https://www.google.com/search?q=%s");
    pattern.replace(pattern.find(L"%s"), 2, encode(value));
    return pattern;
}

Browser::Browser(Launch launch, Clock::time_point start) : launch_(std::move(launch)), start_(start) {}
Browser::~Browser() {
    *alive_ = false;
    watch_pressure(false);
    if (game_hook_) UnhookWinEvent(game_hook_);
    if (store_) store_->stop();
}
LRESULT CALLBACK Browser::route(HWND win, UINT msg, WPARAM wp, LPARAM lp) {
    auto* browser = reinterpret_cast<Browser*>(GetWindowLongPtrW(win, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        browser = static_cast<Browser*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        browser->window_ = win;
        SetWindowLongPtrW(win, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(browser));
    }
    if (!browser) return DefWindowProcW(win, msg, wp, lp);
    try { return browser->message(msg, wp, lp); }
    catch (...) {
        if (msg == WM_CREATE) return -1;
        return DefWindowProcW(win, msg, wp, lp);
    }
}
namespace {
LRESULT CALLBACK edit_subclass(HWND win, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto* browser = reinterpret_cast<Browser*>(ref);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(win, edit_subclass, id);
    if (msg == WM_GETDLGCODE) return DefSubclassProc(win, msg, wp, lp) | DLGC_WANTALLKEYS;
    if (id == 3 && msg == WM_KEYDOWN && wp == VK_TAB) {
        browser->command(HomeSearchTab);
        return 0;
    }
    if (id == 3 && msg == WM_CHAR && wp == VK_TAB) return 0;
    if (msg == WM_CHAR && wp == VK_RETURN) {
        if (id == 1) browser->command(AddressGo);
        else if (id == 3) browser->command(HomeSearchGo);
        else browser->command((GetKeyState(VK_SHIFT) < 0) ? FindPrevious : FindNext);
        return 0;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS)
        browser->edit_focus(win, msg == WM_SETFOCUS);
    if (msg == WM_PAINT && browser->paint_edit_cue(win)) return 0;
    return DefSubclassProc(win, msg, wp, lp);
}
}
bool Browser::make_controls() {
    const auto create = [&](UINT_PTR id) {
        HWND win = CreateWindowExW(0, L"EDIT", nullptr, WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP | ES_AUTOHSCROLL,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(id), nullptr, nullptr);
        if (win) {
            SendMessageW(win, EM_SETLIMITTEXT, id == 2 ? 1024 : 32768, 0);
            SetWindowSubclass(win, edit_subclass, id, reinterpret_cast<DWORD_PTR>(this));
        }
        return win;
    };
    address_ = create(1);
    find_edit_ = create(2);
    home_edit_ = create(3);
    if (!address_ || !find_edit_ || !home_edit_) return false;
    chrome_ = std::make_unique<Chrome>(window_, address_, find_edit_, home_edit_);
    prompt_ = std::make_unique<InlinePrompt>(window_);
    chrome_->dpi(GetDpiForWindow(window_));
    return true;
}
int Browser::run(HINSTANCE instance, int show) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = route;
    cls.lpszClassName = L"StillBrowser";
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    cls.hbrBackground = nullptr;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 1;
    tabs_.emplace_back();
    tabs_.front().key.id = active_id_ = next_id_++;
    std::wstring caption = launch_.startup_notice.empty() ? L"Still" : L"Still — Startup";
    if (launch_.private_mode) caption += L" Private";
    if (launch_.explicit_profile) caption += L" — Profile";
    HWND win = CreateWindowW(cls.lpszClassName, caption.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1120, 780, nullptr, nullptr, instance, this);
    if (!win) return 1;
    mailbox_->window = win;
    sync_theme();
    ShowWindow(win, show);
    UpdateWindow(win);
    visible_ms_ = elapsed_ms(start_);
    if (launch_.urls.empty() && show != SW_SHOWNA && show != SW_SHOWNOACTIVATE && show != SW_HIDE)
        SetFocus(address_);
    PostMessageW(win, boot_message, 0, 0);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) {
            int cmd = key_command(message.wParam, GetKeyState(VK_CONTROL) < 0,
                GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_MENU) < 0);
            if (cmd) { command(cmd); continue; }
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (!launch_.metrics.empty()) {
        std::ofstream out(launch_.metrics);
        out << "{\"app_visible_ms\":" << visible_ms_
            << ",\"native_ready_ms\":" << native_ready_ms_
            << ",\"first_chrome_paint_ms\":" << first_chrome_paint_ms_
            << ",\"app_ready_ms\":" << ready_ms_
            << ",\"environment_ms\":" << environment_ms_
            << ",\"foreground_controller_ms\":" << foreground_controller_ms_
            << ",\"first_navigation_ms\":" << first_navigation_ms_ << ",\"runtime\":\"";
        for (wchar_t c : runtime_) if ((c >= L'0' && c <= L'9') || c == L'.') out << char(c);
        out << "\"}\n";
    }
    if (store_) store_->stop();
    return 0;
}
void Browser::boot() {
    if (closing_) return;
    if (!launch_.startup_notice.empty()) {
        chrome_->enable_full_paint();
        native_chrome_enabled_ = true;
        refresh(true);
        inform(L"Still", launch_.startup_notice);
        PostMessageW(window_, WM_CLOSE, 0, 0);
        return;
    }
    if (!launch_.private_mode) {
        store_ = std::make_unique<Store>(window_, launch_.directory);
        updates_ = std::make_unique<Updates>(launch_.directory);
        SetTimer(window_, update_check_timer, 20000, nullptr);
        if (!launch_.update_message.empty()) status(launch_.update_message);
    } else startup_complete_ = true;
    if (!launch_.urls.empty()) {
        session_touched_ = true;
        const auto first = address_to_url(launch_.urls.front(), prefs_.search);
        if (!first.empty()) tabs_.front().url = first;
        for (size_t i = 1; i < launch_.urls.size(); ++i) {
            auto url = address_to_url(launch_.urls[i], prefs_.search);
            if (!url.empty()) new_tab(std::move(url), false, true);
        }
    }
    sync_address();
    chrome_->enable_full_paint();
    native_chrome_enabled_ = true;
    if (auto* item = selected()) load_tab(*item);
    refresh(true);
}
void Browser::post(std::function<void()> task) {
    if (closing_) return;
    tasks_.push_back(std::move(task));
    PostMessageW(window_, task_message, 0, 0);
}
void Browser::process_tasks() {
    auto queue = std::exchange(tasks_, {});
    for (auto& task : queue) {
        if (closing_) break;
        task();
    }
}
void Browser::read_store() {
    for (auto& result : store_->results()) {
        if (auto& imported = result.password_import) {
            importing_passwords_ = false;
            if (imported->invalid_file) status(L"Choose a valid Firefox passwords CSV.");
            else if (imported->failed) status(L"Still couldn’t save the imported passwords.");
            else status(std::to_wstring(imported->added) + L" imported · " +
                std::to_wstring(imported->existing) + L" already saved · " +
                std::to_wstring(imported->skipped) + L" skipped");
        }
        if (auto& lookup = result.password_lookup) accept_saved_login(*lookup);
        if (result.failed) {
            if (!startup_complete_) {
                startup_complete_ = true;
                schedule_views();
            }
            storage_failed_ = true;
            status(L"Local storage is unavailable");
        }
        if (auto& loaded = result.state) {
            prefs_ = std::move(loaded->preferences);
            bookmarks_ = std::move(loaded->bookmarks);
            home_shortcuts_ = std::move(loaded->home_shortcuts);
            permissions_ = std::move(loaded->permissions);
            startup_complete_ = true;
            watch_games();
            if (!session_touched_ && prefs_.restore && !loaded->session.tabs.empty()) {
                auto& restored = loaded->session;
                for (auto& item : tabs_) close_view(item);
                tabs_.clear();
                for (auto& item : restored.tabs) {
                    Tab restored_tab;
                    restored_tab.key.id = next_id_++;
                    if (web_url(item.url)) {
                        restored_tab.url = std::move(item.url);
                        restored_tab.title = std::move(item.label);
                        restored_tab.state = ResourceState::Unloaded;
                    }
                    restored_tab.keep_awake = (item.detail & session_keep_awake) != 0;
                    restored_tab.pinned = (item.detail & session_pinned) != 0;
                    tabs_.push_back(std::move(restored_tab));
                }
                active_id_ = tabs_[size_t(std::clamp(restored.selected, 0, int(tabs_.size() - 1)))].key.id;
            }
            if (auto* item = selected()) load_tab(*item);
            schedule_views();
            sync_theme();
            sync_address(!GetWindowTextLengthW(address_));
            for (auto& item : tabs_) configure_resources(item);
            if (session_touched_) save_soon();
            if (panel_ != Panel::None) refresh_panel();
        }
        if (result.has_collection && ((panel_ == Panel::History && result.collection == Collection::History) ||
            (panel_ == Panel::Downloads && result.collection == Collection::Downloads))) {
            panel_records_ = std::move(result.records);
        }
    }
    refresh(true);
}
void Browser::save_soon() {
    if (store_ && startup_complete_) SetTimer(window_, SaveTimer, 600, nullptr);
}
void Browser::save_session() {
    if (!store_ || !startup_complete_) return;
    Session session;
    if (prefs_.restore) {
        session.selected = static_cast<int>(selected_index());
        for (const auto& item : tabs_) session.tabs.push_back({item.url, item.title,
            (item.keep_awake ? session_keep_awake : 0) | (item.pinned ? session_pinned : 0)});
    }
    store_->save(std::move(session));
}
void Browser::save_preferences() {
    if (store_) store_->settings(prefs_);
}
void Browser::mark_changed() {
    session_touched_ = true;
    save_soon();
}
Tab* Browser::tab(ViewKey key) {
    auto it = std::find_if(tabs_.begin(), tabs_.end(), [&](const Tab& item) {
        return item.key.id == key.id && item.key.generation == key.generation;
    });
    return it == tabs_.end() ? nullptr : &*it;
}
Tab* Browser::selected() {
    return tabs_.empty() ? nullptr : &tabs_[selected_index()];
}
size_t Browser::selected_index() const {
    auto it = std::find_if(tabs_.begin(), tabs_.end(), [this](const Tab& item) { return item.key.id == active_id_; });
    return it == tabs_.end() ? 0 : size_t(it - tabs_.begin());
}
Tab* Browser::new_tab(std::wstring url, bool activate, bool eager) {
    if (tabs_.size() == max_tabs) {
        status(L"Tab limit reached");
        return nullptr;
    }
    Tab item;
    item.key.id = next_id_++;
    item.url = std::move(url);
    if (item.url != L"about:blank") {
        item.title = web_origin(item.url);
        item.state = ResourceState::Unloaded;
    }
    tabs_.push_back(std::move(item));
    const auto index = tabs_.size() - 1;
    if (activate) select_tab(index);
    else if (eager) queue_view(tabs_[index]);
    mark_changed();
    refresh();
    return &tabs_[index];
}
void Browser::select_tab(size_t index) {
    if (index >= tabs_.size()) return;
    hide_find();
    if (fullscreen_) full_screen(false);
    if (auto* old = selected(); old && old != &tabs_[index]) {
        old->background_since = Clock::now();
        hide_blank(*old);
    }
    active_id_ = tabs_[index].key.id;
    set_panel(Panel::None);
    auto& item = tabs_[index];
    load_tab(item);
    schedule_views();
    sync_address(true);
    mark_changed();
    refresh(true);
    manage_timer();
    if (item.url == L"about:blank") command(FocusAddress);
    else focus_web();
}
void Browser::close_tab(size_t index) {
    if (index >= tabs_.size()) return;
    const auto id = tabs_[index].key.id;
    if (tab_downloading(id)) {
        if (!confirm(L"Close tab?", L"Closing this tab will cancel its active downloads.", L"Close tab")) return;
        std::vector<Com<ICoreWebView2DownloadOperation>> cancel;
        for (auto& download : downloads_) if (download.tab_id == id) cancel.push_back(download.operation);
        for (const auto& download : cancel) download->Cancel();
        if (closing_) return;
        auto found = std::find_if(tabs_.begin(), tabs_.end(), [id](const Tab& candidate) { return candidate.key.id == id; });
        if (found == tabs_.end()) return;
        index = size_t(found - tabs_.begin());
    }
    auto& item = tabs_[index];
    if (web_url(item.url)) {
        if (closed_tabs_.size() >= 20) closed_tabs_.pop_front();
        closed_tabs_.push_back({item.url, item.title,
            (item.keep_awake ? session_keep_awake : 0) | (item.pinned ? session_pinned : 0)});
    }
    const bool was_selected = item.key.id == active_id_;
    if (was_selected) { hide_find(); if (fullscreen_) full_screen(false); }
    close_view(item);
    tabs_.erase(tabs_.begin() + static_cast<ptrdiff_t>(index));
    if (tabs_.empty()) new_tab();
    else if (was_selected) select_tab(std::min(index, tabs_.size() - 1));
    mark_changed();
    refresh(true);
    manage_timer();
    schedule_views();
}
void Browser::navigate(std::wstring url) {
    auto* item = selected();
    if (!item || url.empty()) { status(L"Enter a web address or search"); return; }
    set_panel(Panel::None);
    hide_find();
    item->url = std::move(url);
    item->failed = false;
    item->focus_on_ready = item->url != L"about:blank";
    if (item->state == ResourceState::Suspended) resume(*item);
    if (item->view && item->state == ResourceState::Active) {
        auto hr = item->view->Navigate(item->url.c_str());
        if (FAILED(hr)) status(L"WebView2 could not open this address");
        sync_views();
    } else load_tab(*item);
    sync_address(true);
    mark_changed();
    focus_web();
    refresh();
}
void Browser::load_tab(Tab& item) {
    if (item.state == ResourceState::Suspended || item.sleep_pending) resume(item);
    if (!item.controller && !item.controller_pending && (item.url != L"about:blank" || item.popup)) {
        item.failed = false;
        queue_view(item);
    }
    sync_views();
}
void Browser::sync_views() {
    const RECT bounds = chrome_->content_rect();
    for (auto& item : tabs_) {
        if (!item.controller) continue;
        const bool visible = item.key.id == active_id_ && panel_ == Panel::None && !item.failed
            && (item.url != L"about:blank" || fullscreen_) && !IsIconic(window_);
        if (visible && !EqualRect(&bounds, &item.bounds) && SUCCEEDED(item.controller->put_Bounds(bounds)))
            item.bounds = bounds;
        if (visible != item.visible && SUCCEEDED(item.controller->put_IsVisible(visible))) item.visible = visible;
    }
}
void Browser::sync_address(bool force) {
    auto* item = selected();
    if (!item || (address_focus_ && !force)) return;
    if ((force || item->url != L"about:blank") && GetWindowTextLengthW(home_edit_))
        SetWindowTextW(home_edit_, L"");
    auto address = item->url == L"about:blank" ? L"" : item->url;
    if (window_text(address_) != address) SetWindowTextW(address_, address.c_str());
}
bool Browser::new_tab_page() const {
    return native_chrome_enabled_ && !fullscreen_ && !engine_failed_ && panel_ == Panel::None &&
        !tabs_.empty() && tabs_[selected_index()].url == L"about:blank";
}
void Browser::focus_web() {
    auto* item = selected();
    if (item && item->controller && !item->failed && item->url != L"about:blank" && panel_ == Panel::None)
        item->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    else SetFocus(window_);
}
void Browser::sync_theme() {
    dark_ = launch_.private_mode || prefs_.theme == 2 || (prefs_.theme == 0 && design::system_dark());
    design::window_material(window_, dark_, prefs_.mica && !design::high_contrast_enabled());
    if (chrome_) chrome_->edit_style(dark_);
    apply_web_theme();
    refresh(true);
}
void Browser::full_screen(bool enter) {
    if (fullscreen_ == enter || !window_) return;
    fullscreen_ = enter;
    if (enter) {
        hide_find();
        restored_style_ = GetWindowLongPtrW(window_, GWL_STYLE);
        GetWindowRect(window_, &restored_frame_);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
        SetWindowLongPtrW(window_, GWL_STYLE, restored_style_ & ~WS_OVERLAPPEDWINDOW);
        const auto b = monitor.rcMonitor;
        SetWindowPos(window_, nullptr, b.left, b.top, b.right - b.left, b.bottom - b.top,
            SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        SetWindowLongPtrW(window_, GWL_STYLE, restored_style_);
        const auto b = restored_frame_;
        SetWindowPos(window_, nullptr, b.left, b.top, b.right - b.left, b.bottom - b.top,
            SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    refresh(true);
}
void Browser::status(std::wstring text) {
    status_ = std::move(text);
    refresh();
}
void Browser::refresh(bool needs_layout) {
    if (!window_ || closing_) return;
    if (!launch_.metrics.empty()) {
        auto count = [this](ResourceState state) {
            return std::count_if(tabs_.begin(), tabs_.end(), [state](const Tab& item) { return item.state == state; });
        };
        SetPropW(window_, L"Still.TabCount", reinterpret_cast<HANDLE>(tabs_.size()));
        SetPropW(window_, L"Still.UnloadedCount", reinterpret_cast<HANDLE>(count(ResourceState::Unloaded)));
        SetPropW(window_, L"Still.SuspendedCount", reinterpret_cast<HANDLE>(count(ResourceState::Suspended)));
        SetPropW(window_, L"Still.NativeTabCount", reinterpret_cast<HANDLE>(count(ResourceState::Native)));
        SetPropW(window_, L"Still.Panel", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(panel_)));
    }
    if (listing_install_ && !extensions_context_active()) close_extensions();
    if (needs_layout || (chrome_ && chrome_->store_bar_visible() != store_bar_visible()) ||
        (home_edit_ && bool(GetWindowLongPtrW(home_edit_, GWL_STYLE) & WS_VISIBLE) != new_tab_page()))
        layout();
    InvalidateRect(window_, nullptr, FALSE);
}
void Browser::layout() {
    if (!chrome_ || layout_pending_) return;
    layout_pending_ = true;
    chrome_->layout(find_visible_, fullscreen_, prefs_.horizontal_tabs, prefs_.sidebar_collapsed, new_tab_page(),
        store_bar_visible());
    sync_views();
    if (!launch_.metrics.empty()) {
        SetPropW(window_, L"Still.SidebarVisible", reinterpret_cast<HANDLE>(UINT_PTR(chrome_->sidebar_visible())));
        SetPropW(window_, L"Still.ContentLeft", reinterpret_cast<HANDLE>(UINT_PTR(chrome_->content_rect().left)));
        SetPropW(window_, L"Still.Compact", reinterpret_cast<HANDLE>(UINT_PTR(chrome_->compact())));
    }
    if (prompt_) prompt_->layout(dark_);
    layout_pending_ = false;
}
void Browser::edit_focus(HWND edit, bool focused) {
    if (edit == address_) {
        address_focus_ = focused;
        if (!focused) KillTimer(window_, PrewarmTimer);
    }
    refresh();
}
bool Browser::paint_edit_cue(HWND edit) { return chrome_ && chrome_->paint_edit_cue(edit); }
void Browser::edit_changed(HWND edit) {
    if (edit == find_edit_ && find_visible_) SetTimer(window_, 5, 160, nullptr);
    if (edit == address_ && prefs_.prewarm && !environment_ && !engine_pending_ && address_focus_)
        SetTimer(window_, PrewarmTimer, 240, nullptr);
}
void Browser::prewarm_if_useful() {
    const auto* active = selected();
    if (!prefs_.prewarm || !startup_complete_ || !address_focus_ || environment_ || engine_pending_ ||
        engine_failed_ || gaming_ || !active || active->state != ResourceState::Native ||
        GetWindowTextLengthW(address_) < 4) return;
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory) && memory.dwMemoryLoad < 75 && memory.ullAvailPhys >= 1024ull * 1048576)
        initialize_engine();
}
int Browser::key_command(WPARAM key, bool control, bool shift, bool alt) {
    if (alt && !control) {
        if (key == VK_LEFT) return Back;
        if (key == VK_RIGHT) return Forward;
    }
    if (!control && !alt) {
        if (key == VK_F5) return Reload;
        if (key == VK_F6) return CycleFocus;
        if (key == VK_APPS || (key == VK_F10 && shift)) return FocusTabMenu;
        if (key == VK_F10) return FocusMenu;
        if (key == VK_F3) return shift ? FindPrevious : FindNext;
        if (key == VK_ESCAPE) return HideFind;
    }
    if (!control || alt) return 0;
    if (!shift && key >= '1' && key <= '9') return SelectTab + int(key - '1');
    if (shift && key == 'T') return ReopenTab;
    if (shift && key == 'N') return PrivateWindow;
    if (shift && key == 'P') return ShowPerformance;
    if (shift && key == 'B') return ShowBookmarks;
    if (key == VK_TAB) return shift ? PreviousTab : NextTab;
    if (shift && key != 'R') return 0;
    switch (key) {
    case 'T': return NewTab;
    case 'W': return CloseTab;
    case 'L': case 'K': return FocusAddress;
    case 'F': return ShowFind;
    case 'R': return Reload;
    case 'D': return ToggleBookmark;
    case 'H': return ShowHistory;
    case 'J': return ShowDownloads;
    default: return 0;
    }
}
LRESULT Browser::message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: return make_controls() ? 0 : -1;
    case boot_message: boot(); return 0;
    case task_message: process_tasks(); return 0;
    case store_message: if (store_) read_store(); return 0;
    case metric_message: accept_sample(); return 0;
    case view_queue_message: start_queued_views(); return 0;
    case pressure_message: pressure_changed(); return 0;
    case game_focus_message: game_focus_changed(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: layout(); return 0;
    case WM_MOVE: case WM_MOVING:
        if (auto* item = selected(); item && item->controller) item->controller->NotifyParentWindowPositionChanged();
        break;
    case WM_GETMINMAXINFO: {
        auto* size = reinterpret_cast<MINMAXINFO*>(lp);
        const auto dpi = GetDpiForWindow(window_);
        size->ptMinTrackSize = {MulDiv(560, dpi, 96), MulDiv(430, dpi, 96)};
        return 0;
    }
    case WM_DPICHANGED: {
        if (chrome_) chrome_->dpi(HIWORD(wp));
        const auto& r = *reinterpret_cast<RECT*>(lp);
        SetWindowPos(window_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        refresh(true);
        return 0;
    }
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: case WM_SYSCOLORCHANGE: sync_theme(); break;
    case WM_PAINT:
        if (chrome_) {
            const bool measure = native_chrome_enabled_ && native_ready_ms_ == 0 && !launch_.metrics.empty();
            const auto paint_start = measure ? Clock::now() : Clock::time_point{};
            const bool painted = chrome_->paint(model(), fullscreen_);
            if (painted && native_chrome_enabled_ && native_ready_ms_ == 0) {
                native_ready_ms_ = elapsed_ms(start_);
                if (measure) {
                    first_chrome_paint_ms_ = elapsed_ms(paint_start);
                    SetPropW(window_, L"Still.NativeReady", reinterpret_cast<HANDLE>(1));
                }
            }
            return 0;
        }
        break;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
        if (chrome_) return chrome_->edit_color(reinterpret_cast<HDC>(wp));
        break;
    case WM_KEYDOWN:
        if (chrome_ && GetFocus() == window_ && wp == VK_TAB) {
            chrome_->advance_focus(GetKeyState(VK_SHIFT) < 0);
            return 0;
        }
        if (chrome_ && GetFocus() == window_ && (wp == VK_RETURN || wp == VK_SPACE) && chrome_->focused_command()) {
            command(chrome_->focused_command());
            return 0;
        }
        break;
    case WM_MOUSEMOVE: if (chrome_) chrome_->mouse_move(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_MOUSELEAVE: if (chrome_) chrome_->leave(); return 0;
    case WM_LBUTTONDOWN: if (chrome_) chrome_->press(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_LBUTTONUP:
        if (chrome_) command(chrome_->release(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
        return 0;
    case WM_CAPTURECHANGED: if (chrome_) chrome_->cancel_press(); return 0;
    case WM_RBUTTONUP: case WM_MBUTTONUP:
        if (chrome_) {
            const auto hit = chrome_->at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit >= SelectTab && hit < TabMenu) {
                const auto index = hit - (hit >= TabClose ? TabClose : SelectTab);
                if (msg == WM_MBUTTONUP) close_tab(size_t(index));
                else mouse_menu(index + TabMenu, chrome_->screen_point(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
            } else if (msg == WM_RBUTTONUP && hit >= OpenHomeShortcut && hit < OpenPinned) {
                const auto index = hit - (hit >= HomeShortcutMenu ? HomeShortcutMenu : OpenHomeShortcut);
                show_home_shortcut_menu(size_t(index), chrome_->screen_point(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
            }
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (chrome_) chrome_->scroll(GET_WHEEL_DELTA_WPARAM(wp), GET_X_LPARAM(lp), GET_Y_LPARAM(lp), model());
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE) edit_changed(reinterpret_cast<HWND>(lp));
        else if (lp == 0) command(LOWORD(wp));
        return 0;
    case WM_COPYDATA: {
        const auto& packet = *reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (packet.dwData != 1 || packet.cbData < sizeof(wchar_t) || packet.cbData > 65536 ||
            packet.cbData % sizeof(wchar_t) || !packet.lpData) return FALSE;
        const auto* data = static_cast<const wchar_t*>(packet.lpData);
        const auto count = packet.cbData / sizeof(wchar_t);
        if (data[count - 1] != L'\0' || launch_.private_mode) return FALSE;
        auto url = address_to_url(std::wstring(data, count - 1), prefs_.search);
        if (url.empty()) return FALSE;
        post([this, url = std::move(url)] { new_tab(url); });
        return TRUE;
    }
    case WM_TIMER:
        switch (wp) {
        case chrome_motion_timer: if (chrome_) chrome_->motion_tick(); break;
        case store_extension_timer: finish_store_download(); break;
        case update_check_timer:
            if (updates_) {
                SetTimer(window_, update_check_timer, 12 * 60 * 60 * 1000, nullptr);
                if (updates_->check(true)) { SetTimer(window_, update_poll_timer, 150, nullptr); refresh(); }
            }
            break;
        case update_poll_timer:
            if (updates_ && updates_->poll()) { KillTimer(window_, update_poll_timer); refresh(); }
            break;
        case SaveTimer: KillTimer(window_, SaveTimer); save_session(); break;
        case PolicyTimer:
            KillTimer(window_, PolicyTimer);
            policy_deadline_ = {};
            release_inactive(false);
            break;
        case DashboardTimer: request_sample(Sampling::Dashboard); break;
        case ReclaimTimer: KillTimer(window_, ReclaimTimer); request_sample(Sampling::Reclaimed); break;
        case 5: KillTimer(window_, 5); find_step(0); break;
        case 6: KillTimer(window_, 6); release_inactive(false); break;
        case PrewarmTimer: KillTimer(window_, PrewarmTimer); prewarm_if_useful(); break;
        }
        return 0;
    case WM_CLOSE:
        if (prompt_open()) { prompt_->cancel(); return 0; }
        clean_downloads();
        if (!downloads_.empty() &&
            !confirm(L"Quit Still?", L"Quitting will cancel active downloads.", L"Quit Still")) return 0;
        shutdown();
        DestroyWindow(window_);
        return 0;
    case WM_DESTROY:
        if (!closing_) shutdown();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, msg, wp, lp);
}
void Browser::shutdown() {
    if (closing_) return;
    save_session();
    closing_ = true;
    if (prompt_) prompt_->cancel();
    *alive_ = false;
    watch_pressure(false);
    watch_games();
    {
        std::lock_guard lock(mailbox_->mutex);
        mailbox_->window = nullptr;
    }
    for (UINT_PTR id : {SaveTimer, PolicyTimer, DashboardTimer, ReclaimTimer, UINT_PTR(5), UINT_PTR(6),
         PrewarmTimer, chrome_motion_timer, update_check_timer, update_poll_timer})
        KillTimer(window_, id);
    tasks_.clear();
    hide_find();
    for (auto& item : downloads_) {
        item.operation->remove_StateChanged(item.state_token);
        item.operation->Cancel();
    }
    downloads_.clear();
    for (auto& item : tabs_) close_view(item);
    close_extensions();
    web_profile_.reset();
    environment_.reset();
    RemovePropW(window_, L"Still.Ready");
    if (!launch_.metrics.empty()) {
        for (auto name : {L"Still.TabCount", L"Still.UnloadedCount", L"Still.SuspendedCount", L"Still.Panel",
             L"Still.PrivateContext", L"Still.FindMatches", L"Still.NativeReady", L"Still.NativeTabCount",
             L"Still.SidebarVisible", L"Still.ContentLeft", L"Still.Compact"})
            RemovePropW(window_, name);
    }
}
void Browser::update_action() {
    if (!updates_) return;
    bool started{};
    switch (updates_->state()) {
    case UpdateState::checking:
    case UpdateState::downloading: return;
    case UpdateState::available: started = updates_->download(); break;
    case UpdateState::ready:
        clean_downloads();
        if (!downloads_.empty()) {
            inform(L"Downloads in progress", L"Finish active downloads before restarting Still.");
            return;
        }
        if (updates_->restart(launch_.explicit_profile ? launch_.directory : fs::path{})) {
            shutdown();
            DestroyWindow(window_);
            return;
        }
        break;
    default: started = updates_->check(false); break;
    }
    if (started) SetTimer(window_, update_poll_timer, 150, nullptr);
    refresh();
}

Row Browser::update_row() const {
    if (!updates_) return {L"Browser updates", L"Available in a regular Still window"};
    const auto detail = !launch_.update_message.empty() && updates_->state() == UpdateState::waiting
        ? launch_.update_message : updates_->detail();
    switch (updates_->state()) {
    case UpdateState::checking: return {L"Browser updates", detail, L"Checking"};
    case UpdateState::downloading: return {L"Browser updates", detail, L"Downloading"};
    case UpdateState::available: return {L"Browser updates", detail, L"Download", BrowserUpdate};
    case UpdateState::ready: return {L"Browser updates", detail, L"Restart and update", BrowserUpdate};
    default: return {L"Browser updates", detail, L"Check", BrowserUpdate};
    }
}

void Browser::spawn_private() {
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    const auto file = executable();
    execute.lpFile = file.c_str();
    execute.lpParameters = L"--private";
    execute.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execute)) status(L"Could not open a private window");
}
} // namespace still
