#pragma once
#include "native.hpp"
#include "passwords.hpp"
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

struct sqlite3;

namespace still {
inline constexpr UINT store_message = WM_APP + 2;

struct Preferences {
    int theme{};                // System, light, dark
    int memory_mib{700};        // Private commit, zero disables the target
    int sleep_minutes{5};       // Zero disables inactivity sleep
    int gaming_level{1};        // Gentle, balanced, aggressive
    bool prewarm{};
    std::wstring game_executables;
    bool blockers{true};
    bool restore{true};
    bool horizontal_tabs{}, sidebar_collapsed{}, mica{};
    std::wstring search = L"https://www.google.com/search?q=%s";
};
struct Record {
    std::wstring url, label;
    int detail{};
};
inline constexpr int session_keep_awake = 1, session_pinned = 2, bookmark_pinned = 1;
struct Session {
    std::vector<Record> tabs;
    int selected{};
};
inline constexpr size_t home_shortcut_limit = 7;
enum class Collection { Bookmarks, History, Downloads, Permissions, HomeShortcuts };
struct LoadedState {
    Preferences preferences;
    Session session;
    std::vector<Record> bookmarks, permissions, home_shortcuts;
};
struct StoreResult {
    std::unique_ptr<LoadedState> state;
    Collection collection{};
    std::vector<Record> records;
    std::optional<PasswordImport> password_import;
    std::optional<PasswordLookup> password_lookup;
    bool has_collection{}, failed{};
};

class Store {
    using Job = std::function<void(sqlite3*)>;
    HWND window_;
    std::mutex mutex_;
    std::condition_variable condition_;
    struct Work { Job job; bool session; };
    std::deque<Work> jobs_;
    std::deque<StoreResult> results_;
    bool closing_{};
    std::thread thread_;
    void run(fs::path directory);
    void push(Job job, bool session = false);
    void deliver(StoreResult result);
public:
    Store(HWND window, fs::path directory);
    ~Store();
    void stop();
    std::deque<StoreResult> results();
    void settings(Preferences prefs);
    void save(Session session);
    void list(Collection collection);
    void put(Collection collection, Record record);
    void update_home_shortcut(std::wstring previous_url, Record record);
    void erase(Collection collection, std::wstring url, int detail = 0);
    void clear(Collection collection);
    void import_password_file(fs::path path);
    void find_passwords(std::wstring origin, uint64_t request);
};
} // namespace still
