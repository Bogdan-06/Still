#pragma once
#include "store.hpp"
#include "metrics.hpp"
#include "chrome_store.hpp"
#include <future>
#include <deque>
#include <functional>
#include <optional>

namespace still {
inline constexpr UINT boot_message = WM_APP + 1;
inline constexpr UINT task_message = WM_APP + 3;
inline constexpr UINT metric_message = WM_APP + 4;
inline constexpr UINT view_queue_message = WM_APP + 5;
inline constexpr UINT pressure_message = WM_APP + 6;
inline constexpr UINT game_focus_message = WM_APP + 7;
inline constexpr UINT_PTR chrome_motion_timer = 13;
inline constexpr UINT_PTR store_extension_timer = 14;
inline constexpr UINT_PTR update_check_timer = 15, update_poll_timer = 16;

enum Command : int {
    Back = 100, Forward, Reload, Stop, NewTab, CloseTab, ReopenTab, NextTab, PreviousTab,
    FocusAddress, FocusMenu, ToggleBookmark, Menu, AllTabs, PrivateWindow, ShowFind,
    FindNext, FindPrevious, HideFind, ShowBookmarks, ShowHistory, ShowDownloads,
    ShowPermissions, ShowSettings, ShowPerformance, ClosePanel, ToggleGaming, RetryEngine,
    KeepAwake, ReleaseInactive, Exit, AddressGo, ToggleTheme, SetBudget, SetSleep,
    ToggleBlockers, ToggleRestore, SearchEngine, ClearList, DownloadFolder, ShowStatus,
    EditCustomSearch, SetGamingLevel, TogglePrewarm, EditGameList,
    ToggleSidebar, ToggleTabLayout, ToggleMica, TogglePinTab, TogglePinSite, CycleFocus, FocusTabMenu,
    ImportPasswords, FillSavedLogin, SetDefaultBrowser, ShowExtensions, LoadExtension, InstallStoreExtension, BrowseExtensionStore,
    FocusHomeSearch, HomeSearchGo, AddHomeShortcut, HomeSearchTab, OpenUpdateSettings, BrowserUpdate, AddListingExtension,
    OpenHomeShortcut = 400, HomeShortcutMenu = 420, OpenPinned = 500, SelectTab = 1000, TabClose = 1500, TabMenu = 2000, PanelRow = 3000,
    PanelSecondary = 3500
};
enum class Panel { None, Bookmarks, History, Downloads, Permissions, Settings, Performance, Extensions };
enum class ResourceState { Native, Unloaded, Starting, Active, Suspended };

struct Launch {
    fs::path directory, metrics;
    std::vector<std::wstring> urls;
    std::wstring startup_notice, update_message;
    std::size_t background_views{2};
    bool private_mode{}, explicit_profile{};
};
struct ViewKey {
    uint32_t id{}, generation{};
};
struct Tab {
    ViewKey key;
    std::wstring url{L"about:blank"}, title{L"New tab"}, last_visit;
    Com<ICoreWebView2Controller> controller;
    Com<ICoreWebView2> view;
    Com<ICoreWebView2NewWindowRequestedEventArgs> popup;
    Com<ICoreWebView2Deferral> popup_deferral;
    ResourceState state{ResourceState::Native};
    RECT bounds{};
    Clock::time_point background_since{Clock::now()};
    Clock::time_point next_probe{};
    uint64_t navigation{};
    bool loading{}, failed{}, document_ready{}, keep_awake{}, pinned{}, protected_document{}, sleep_pending{}, probe_pending{},
        controller_pending{}, guard_ready{}, resource_filters{}, focus_on_ready{}, visible{}, back{}, forward{};
};
struct Download {
    uint32_t tab_id{};
    std::wstring path;
    Com<ICoreWebView2DownloadOperation> operation;
    EventRegistrationToken state_token{};
};
struct Row {
    std::wstring heading, detail, value;
    int command{};
    bool secondary{};
};
struct ChromeModel {
    struct TabItem { std::wstring title; ResourceState state; bool selected, pinned, loading; };
    std::vector<TabItem> tabs;
    std::vector<std::wstring> pinned_sites, home_shortcuts;
    std::vector<Row> rows;
    std::wstring header, subheading, status, find_count, store_detail, store_action;
    int store_command{};
    bool dark{}, private_mode{}, gaming{}, bookmarked{}, back{}, forward{}, stop{},
        engine_failed{}, drawing_home{}, new_tab_page{}, can_add_home_shortcut{}, find{}, address_focus{}, https{}, pinned_site{}, update_pending{};
    size_t active_index{};
    Panel panel{};
};
class Chrome;
class InlinePrompt;
class Updates;
struct PromptSpec;
struct PromptResult;
class Browser {
    enum class Sampling { Dashboard, Policy, Reclaimed };
    struct MetricMailbox {
        std::mutex mutex;
        HWND window{};
        std::optional<std::pair<Sampling, ProcessSample>> result;
    };
    struct LoginRequest {
        ViewKey tab;
        uint64_t navigation{}, id{};
        std::wstring origin;
    };
    struct Extension {
        Com<ICoreWebView2BrowserExtension> handle;
        std::wstring name, id;
        bool enabled{};
    };
    Launch launch_;
    Clock::time_point start_;
    double visible_ms_{}, native_ready_ms_{}, first_chrome_paint_ms_{}, ready_ms_{};
    Clock::time_point engine_start_{};
    double environment_ms_{}, foreground_controller_ms_{}, first_navigation_ms_{};
    HWND window_{}, address_{}, find_edit_{}, home_edit_{};
    std::unique_ptr<Chrome> chrome_;
    std::unique_ptr<InlinePrompt> prompt_;
    std::unique_ptr<Updates> updates_;
    std::unique_ptr<Store> store_;
    std::optional<LoginRequest> login_request_;
    uint64_t next_login_request_{};
    bool importing_passwords_{}, choosing_login_{};
    Preferences prefs_;
    std::vector<Tab> tabs_;
    std::deque<Record> closed_tabs_;
    std::vector<Record> bookmarks_, permissions_, panel_records_, private_downloads_, home_shortcuts_;
    std::vector<Download> downloads_;
    Module loader_;
    Com<ICoreWebView2Environment> environment_;
    Com<ICoreWebView2Profile> web_profile_;
    Com<ICoreWebView2Controller> extension_controller_;
    Com<ICoreWebView2Profile7> extension_profile_;
    std::vector<Extension> extensions_;
    uint64_t extensions_generation_{};
    bool extensions_busy_{}, extension_context_pending_{}, listing_install_{}, listing_install_requested_{};
    std::wstring extension_status_, store_extension_id_;
    std::future<std::shared_ptr<StoreExtensionPackage>> store_extension_job_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    using Guard = std::weak_ptr<bool>;
    Guard guard() const { return alive_; }
    static bool live(const Guard& guard) { auto p = guard.lock(); return p && *p; }
    std::shared_ptr<MetricMailbox> mailbox_ = std::make_shared<MetricMailbox>();
    Com<ICoreWebView2Find> find_;
    EventRegistrationToken find_token_{}, match_token_{};
    std::deque<std::function<void()>> tasks_;
    Panel panel_{};
    uint32_t active_id_{}, next_id_{1};
    std::size_t pending_creations_{};
    uint64_t environment_epoch_{};
    int engine_attempt_{}, menu_tab_{-1}, release_passes_{};
    bool closing_{}, startup_complete_{}, session_touched_{}, engine_pending_{}, engine_failed_{},
        fullscreen_{}, gaming_{}, manual_gaming_{}, detected_game_{}, layout_pending_{}, dark_{}, find_visible_{}, storage_failed_{},
        sampling_{}, address_focus_{}, view_queue_posted_{}, native_chrome_enabled_{};
    Clock::time_point policy_deadline_{}, last_policy_{};
    bool budget_exceeded_{}, checking_pressure_{}, pressure_low_{};
    std::unique_ptr<void, decltype(&CloseHandle)> low_memory_{nullptr, CloseHandle}, high_memory_{nullptr, CloseHandle};
    PTP_WAIT pressure_wait_{};
    HWINEVENTHOOK game_hook_{};
    std::unique_ptr<void, decltype(&CloseHandle)> private_process_{nullptr, CloseHandle};
    RECT restored_frame_{};
    LONG_PTR restored_style_{};
    std::wstring status_, find_count_, runtime_;
    ProcessSample last_sample_;
    double cpu_{-1};
    uint64_t reclaim_base_{};
    std::optional<int64_t> reclaimed_;
    size_t reclaimed_tabs_{};

public:
    Browser(Launch launch, Clock::time_point start);
    ~Browser();
    int run(HINSTANCE instance, int show);
    HANDLE take_private_process() { return private_process_.release(); }
    static int key_command(WPARAM key, bool control, bool shift, bool alt);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void command(int choice);
    void edit_changed(HWND edit);
    void edit_focus(HWND edit, bool focused);
    bool paint_edit_cue(HWND edit);
    void mouse_menu(int choice, POINT pt);
private:
    static LRESULT CALLBACK route(HWND window, UINT msg, WPARAM wp, LPARAM lp);
    bool make_controls();
    void boot();
    void read_store();
    void import_passwords();
    void request_saved_login();
    void accept_saved_login(PasswordLookup& lookup);
    Tab* login_tab(const LoginRequest& request);
    void post(std::function<void()> task);
    void process_tasks();
    void save_soon();
    void save_session();
    void save_preferences();
    void initialize_engine();
    void engine_error(HRESULT hr);
    void recover_engine();
    void queue_view(Tab& tab);
    void schedule_views();
    void start_queued_views();
    void create_view(Tab& tab);
    void configure_view(Tab& tab);
    void refresh_extensions();
    void close_extensions();
    std::wstring selected_store_id() const;
    bool store_bar_visible() const;
    bool extensions_context_active() const;
    void install_listing_extension();
    void install_store_extension();
    void finish_store_download();
    void load_extension();
    void change_extension(size_t index, bool remove);
    void finish_extension_change(HRESULT result, std::wstring success);
    std::vector<Row> extension_rows() const;
    void apply_web_theme();
    void deliver_popup(Tab& tab);
    void close_view(Tab& tab);
    void reset_document(Tab& tab);
    void configure_resources(Tab& tab);
    void register_events(Tab& tab);
    void on_permission(ViewKey key, ICoreWebView2PermissionRequestedEventArgs* args);
    void on_script_dialog(ViewKey key, ICoreWebView2ScriptDialogOpeningEventArgs* args);
    void on_http_auth(ViewKey key, ICoreWebView2BasicAuthenticationRequestedEventArgs* args);
    void on_web_menu(ViewKey key, ICoreWebView2ContextMenuRequestedEventArgs* args);
    void on_download(ViewKey key, ICoreWebView2DownloadStartingEventArgs* args);
    void download_update(ICoreWebView2DownloadOperation* operation);
    void clean_downloads();
    bool tab_downloading(uint32_t id) const;
    void full_screen(bool enter);
    Tab* tab(ViewKey key);
    Tab* selected();
    size_t selected_index() const;
    Tab* new_tab(std::wstring url = L"about:blank", bool activate = true, bool eager = false);
    void select_tab(size_t index);
    void close_tab(size_t index);
    void navigate(std::wstring url);
    void load_tab(Tab& tab);
    void sync_views();
    void sync_address(bool force = false);
    bool new_tab_page() const;
    bool prompt_open() const;
    PromptResult ask(PromptSpec spec);
    bool confirm(std::wstring title, std::wstring detail, std::wstring accept);
    void inform(std::wstring title, std::wstring detail);
    std::optional<std::wstring> edit_value(std::wstring title, std::wstring detail, std::wstring value, int limit);
    std::optional<int> edit_number(std::wstring title, std::wstring detail, int initial, int maximum);
    std::optional<fs::path> pick_local_path(bool directory);
    void edit_home_shortcut(std::optional<size_t> index);
    void update_action();
    Row update_row() const;
    void show_home_shortcut_menu(size_t index, POINT at);
    void sync_theme();
    void focus_web();
    void set_panel(Panel panel);
    void refresh_panel();
    void panel_action(size_t index, bool secondary);
    void show_menu(int choice, POINT pt);
    void show_find();
    void hide_find();
    void find_step(int step);
    void update_find_count();
    void mark_changed();
    void refresh(bool layout = false);
    void layout();
    ChromeModel model();
    std::vector<Row> rows();
    void status(std::wstring text);
    void manage_timer();
    void watch_pressure(bool enabled);
    void pressure_changed();
    void watch_games();
    void game_focus_changed();
    void update_gaming();
    void prewarm_if_useful();
    bool policy_candidate(const Tab& tab) const;
    void request_sample(Sampling kind);
    void accept_sample();
    void govern(const ProcessSample& sample);
    bool can_manage(Tab& tab);
    void try_sleep(Tab& tab);
    void resume(Tab& tab);
    void release_inactive(bool manual);
    void spawn_private();
    void shutdown();
};

std::wstring address_to_url(std::wstring input, std::wstring_view search);
std::wstring shortcut_address(std::wstring input);
std::wstring web_origin(std::wstring_view url);
bool web_url(std::wstring_view url);
bool valid_search(std::wstring_view pattern);
} // namespace still
