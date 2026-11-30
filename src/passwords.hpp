#pragma once
#include "native.hpp"
#include <optional>

struct sqlite3;

namespace still {
struct SavedLogin {
    std::wstring username;
    std::vector<BYTE> secret;
};

struct PasswordImport {
    size_t added{}, existing{}, skipped{};
    bool invalid_file{}, failed{};
};

struct PasswordLookup {
    uint64_t request{};
    std::vector<SavedLogin> accounts;
    bool failed{};
};

PasswordImport import_passwords(sqlite3* database, const fs::path& path);
std::vector<SavedLogin> lookup_passwords(sqlite3* database, const std::wstring& origin);
std::wstring password_origin(std::wstring_view url);
std::optional<fs::path> choose_password_file(HWND owner);
HRESULT fill_password(ICoreWebView2* view, const std::wstring& origin, SavedLogin& login,
    ICoreWebView2ExecuteScriptCompletedHandler* completion);
}
