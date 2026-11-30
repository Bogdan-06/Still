#include "store.hpp"
#include <sqlite3.h>
#include <algorithm>
#include <stdexcept>

namespace still {
namespace {
void check(int code) {
    if (code != SQLITE_OK && code != SQLITE_DONE && code != SQLITE_ROW)
        throw std::runtime_error("SQLite operation failed");
}
void exec(sqlite3* db, const char* sql) {
    check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}
struct Statement {
    sqlite3_stmt* statement{};
    Statement(sqlite3* db, const char* sql) { check(sqlite3_prepare_v2(db, sql, -1, &statement, nullptr)); }
    ~Statement() { sqlite3_finalize(statement); }
    void bind(int n, const std::wstring& value) {
        check(sqlite3_bind_text16(statement, n, value.c_str(), -1, SQLITE_TRANSIENT));
    }
    void bind(int n, int value) { check(sqlite3_bind_int(statement, n, value)); }
    bool row() {
        const int result = sqlite3_step(statement);
        check(result);
        return result == SQLITE_ROW;
    }
    void reset() { check(sqlite3_reset(statement)); }
    int number(int column) { return sqlite3_column_int(statement, column); }
    std::wstring text(int column) {
        const auto* data = static_cast<const wchar_t*>(sqlite3_column_text16(statement, column));
        return data ? data : L"";
    }
};
struct Transaction {
    sqlite3* db;
    bool committed{};
    explicit Transaction(sqlite3* connection) : db(connection) { exec(db, "BEGIN IMMEDIATE"); }
    void commit() { exec(db, "COMMIT"); committed = true; }
    ~Transaction() { if (!committed) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); }
};
const char* table(Collection collection) {
    switch (collection) {
    case Collection::Bookmarks: return "bookmarks";
    case Collection::History: return "history";
    case Collection::Downloads: return "downloads";
    case Collection::Permissions: return "permissions";
    case Collection::HomeShortcuts: return "home_shortcuts";
    }
    return "history";
}
std::vector<Record> read_list(sqlite3* db, Collection collection) {
    const auto sql = std::string("SELECT url,label,detail FROM ") + table(collection)
        + (collection == Collection::HomeShortcuts
            ? " ORDER BY rowid LIMIT " + std::to_string(home_shortcut_limit) : " ORDER BY rowid DESC LIMIT 300");
    Statement query(db, sql.c_str());
    std::vector<Record> result;
    while (query.row()) result.push_back({query.text(0), query.text(1), query.number(2)});
    return result;
}
LoadedState load_state(sqlite3* db) {
    LoadedState state;
    Statement prefs(db, "SELECT theme,budget,idle,block,restore,search,selected FROM prefs WHERE id=1");
    if (prefs.row()) {
        auto& p = state.preferences;
        p.theme = std::clamp(prefs.number(0), 0, 2);
        p.memory_mib = std::clamp(prefs.number(1), 0, 16384);
        p.sleep_minutes = std::clamp(prefs.number(2), 0, 120);
        p.blockers = prefs.number(3) != 0;
        p.restore = prefs.number(4) != 0;
        p.search = prefs.text(5);
        state.session.selected = prefs.number(6);
    }
    Statement tabs(db, "SELECT url,label,pinned FROM tabs ORDER BY position LIMIT 256");
    while (tabs.row()) state.session.tabs.push_back({tabs.text(0), tabs.text(1), tabs.number(2)});
    state.bookmarks = read_list(db, Collection::Bookmarks);
    state.home_shortcuts = read_list(db, Collection::HomeShortcuts);
    Statement permissions(db, "SELECT url,label,detail FROM permissions");
    while (permissions.row()) state.permissions.push_back({permissions.text(0), permissions.text(1), permissions.number(2)});
    Statement tuning(db, "SELECT gaming,prewarm,games FROM tuning WHERE id=1");
    if (tuning.row()) {
        state.preferences.gaming_level = std::clamp(tuning.number(0), 0, 2);
        state.preferences.prewarm = tuning.number(1) != 0;
        state.preferences.game_executables = tuning.text(2);
    }
    Statement appearance(db, "SELECT horizontal,collapsed,mica FROM appearance WHERE id=1");
    if (appearance.row()) {
        state.preferences.horizontal_tabs = appearance.number(0) != 0;
        state.preferences.sidebar_collapsed = appearance.number(1) != 0;
        state.preferences.mica = appearance.number(2) != 0;
    }
    return state;
}
} // namespace

Store::Store(HWND window, fs::path directory) : window_(window), thread_([this, path = std::move(directory)] {
    run(path);
}) {}
Store::~Store() { stop(); }

void Store::run(fs::path directory) {
    sqlite3* raw{};
    try {
        fs::create_directories(directory);
        const auto name = (directory / L"browser.sqlite").wstring();
        const int result = sqlite3_open16(name.c_str(), &raw);
        check(result);
        sqlite3_busy_timeout(raw, 1000);
        exec(raw, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"
            "CREATE TABLE IF NOT EXISTS prefs(id INTEGER PRIMARY KEY CHECK(id=1),theme INT,budget INT,"
            "idle INT,block INT,restore INT,search TEXT,selected INT DEFAULT 0);"
            "INSERT OR IGNORE INTO prefs VALUES(1,0,700,5,1,1,'https://www.google.com/search?q=%s',0);"
            "CREATE TABLE IF NOT EXISTS tabs(position INTEGER PRIMARY KEY,url TEXT,label TEXT,pinned INT);"
            "CREATE TABLE IF NOT EXISTS bookmarks(url TEXT PRIMARY KEY,label TEXT,detail INT);"
            "CREATE TABLE IF NOT EXISTS home_shortcuts(url TEXT PRIMARY KEY,label TEXT,detail INT);"
            "CREATE TABLE IF NOT EXISTS history(url TEXT PRIMARY KEY,label TEXT,detail INT);"
            "CREATE TABLE IF NOT EXISTS downloads(url TEXT PRIMARY KEY,label TEXT,detail INT);"
            "CREATE TABLE IF NOT EXISTS permissions(url TEXT,label TEXT,detail INT,PRIMARY KEY(url,detail));"
            "CREATE TABLE IF NOT EXISTS tuning(id INTEGER PRIMARY KEY CHECK(id=1),gaming INT,prewarm INT,games TEXT);"
            "CREATE TABLE IF NOT EXISTS appearance(id INTEGER PRIMARY KEY CHECK(id=1),horizontal INT,collapsed INT,mica INT);"
            "CREATE TABLE IF NOT EXISTS passwords(origin TEXT NOT NULL, username TEXT NOT NULL,"
            " secret BLOB NOT NULL, PRIMARY KEY(origin,username)) WITHOUT ROWID;");
        StoreResult ready;
        ready.state = std::make_unique<LoadedState>(load_state(raw));
        deliver(std::move(ready));
    } catch (...) {
        if (raw) sqlite3_close(raw);
        StoreResult failed;
        failed.failed = true;
        deliver(std::move(failed));
        std::lock_guard lock(mutex_);
        closing_ = true;
        jobs_.clear();
        return;
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            condition_.wait(lock, [&] { return closing_ || !jobs_.empty(); });
            if (jobs_.empty()) return;
            job = std::move(jobs_.front().job);
            jobs_.pop_front();
        }
        try { job(db.get()); }
        catch (...) {
            StoreResult failed;
            failed.failed = true;
            deliver(std::move(failed));
        }
    }
}
void Store::deliver(StoreResult result) {
    std::lock_guard lock(mutex_);
    if (closing_) return;
    results_.push_back(std::move(result));
    PostMessageW(window_, store_message, 0, 0);
}
void Store::push(Job job, bool session) {
    {
        std::lock_guard lock(mutex_);
        if (closing_) return;
        if (session && !jobs_.empty() && jobs_.back().session) jobs_.back().job = std::move(job);
        else jobs_.push_back({std::move(job), session});
    }
    condition_.notify_one();
}
void Store::stop() {
    { std::lock_guard lock(mutex_); closing_ = true; }
    condition_.notify_one();
    if (thread_.joinable()) thread_.join();
}
std::deque<StoreResult> Store::results() {
    std::lock_guard lock(mutex_);
    return std::exchange(results_, {});
}
void Store::settings(Preferences p) {
    push([p](sqlite3* db) {
        Transaction transaction(db);
        Statement save(db, "UPDATE prefs SET theme=?,budget=?,idle=?,block=?,restore=?,search=? WHERE id=1");
        save.bind(1, p.theme); save.bind(2, p.memory_mib); save.bind(3, p.sleep_minutes);
        save.bind(4, p.blockers); save.bind(5, p.restore); save.bind(6, p.search);
        save.row();
        Statement tuning(db, "INSERT OR REPLACE INTO tuning VALUES(1,?,?,?)");
        tuning.bind(1, p.gaming_level); tuning.bind(2, p.prewarm);
        tuning.bind(3, p.game_executables);
        tuning.row();
        Statement appearance(db, "INSERT OR REPLACE INTO appearance VALUES(1,?,?,?)");
        appearance.bind(1, p.horizontal_tabs); appearance.bind(2, p.sidebar_collapsed); appearance.bind(3, p.mica);
        appearance.row();
        transaction.commit();
    });
}
void Store::save(Session session) {
    push([session = std::move(session)](sqlite3* db) {
        Transaction transaction(db);
        exec(db, "DELETE FROM tabs");
        int index{};
        Statement insert(db, "INSERT INTO tabs VALUES(?,?,?,?)");
        for (const auto& row : session.tabs) {
            insert.bind(1, index++); insert.bind(2, row.url); insert.bind(3, row.label);
            insert.bind(4, row.detail);
            insert.row();
            insert.reset();
        }
        Statement selected(db, "UPDATE prefs SET selected=? WHERE id=1");
        selected.bind(1, session.selected);
        selected.row();
        transaction.commit();
    }, true);
}
void Store::list(Collection collection) {
    push([this, collection](sqlite3* db) {
        StoreResult result;
        result.collection = collection;
        result.records = read_list(db, collection);
        result.has_collection = true;
        deliver(std::move(result));
    });
}
void Store::import_password_file(fs::path path) {
    push([this, path = std::move(path)](sqlite3* db) {
        StoreResult result;
        result.password_import = import_passwords(db, path);
        deliver(std::move(result));
    });
}
void Store::find_passwords(std::wstring origin, uint64_t request) {
    push([this, origin = std::move(origin), request](sqlite3* db) {
        StoreResult result;
        auto& lookup = result.password_lookup.emplace();
        lookup.request = request;
        try { lookup.accounts = lookup_passwords(db, origin); }
        catch (...) { lookup.failed = true; }
        deliver(std::move(result));
    });
}
void Store::put(Collection collection, Record record) {
    push([collection, record = std::move(record)](sqlite3* db) {
        const auto sql = std::string("INSERT OR REPLACE INTO ") + table(collection) + " VALUES(?,?,?)";
        Statement query(db, sql.c_str());
        query.bind(1, record.url); query.bind(2, record.label); query.bind(3, record.detail);
        query.row();
        if (collection == Collection::History)
            exec(db, "DELETE FROM history WHERE rowid < (SELECT max(rowid)-5000 FROM history)");
    });
}
void Store::update_home_shortcut(std::wstring previous_url, Record record) {
    push([previous_url = std::move(previous_url), record = std::move(record)](sqlite3* db) {
        Statement query(db, "UPDATE home_shortcuts SET url=?,label=? WHERE url=?");
        query.bind(1, record.url); query.bind(2, record.label); query.bind(3, previous_url);
        query.row();
    });
}
void Store::erase(Collection collection, std::wstring url, int detail) {
    push([collection, url = std::move(url), detail](sqlite3* db) {
        const auto sql = std::string("DELETE FROM ") + table(collection) + " WHERE url=?"
            + (collection == Collection::Permissions ? " AND detail=?" : "");
        Statement query(db, sql.c_str());
        query.bind(1, url);
        if (collection == Collection::Permissions) query.bind(2, detail);
        query.row();
    });
}
void Store::clear(Collection collection) {
    push([collection](sqlite3* db) {
        const auto sql = std::string("DELETE FROM ") + table(collection);
        exec(db, sql.c_str());
    });
}
} // namespace still
