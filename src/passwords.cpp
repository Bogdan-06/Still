#include "browser.hpp"
#include "chrome.hpp"
#include <dpapi.h>
#include <sqlite3.h>
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace still {
namespace {
constexpr size_t max_csv_bytes = 16 * 1024 * 1024;
constexpr size_t max_field_bytes = 32768;

template<class Text> struct Sensitive {
    Text text;
    Sensitive() = default;
    Sensitive(const Sensitive&) = delete;
    Sensitive& operator=(const Sensitive&) = delete;
    ~Sensitive() { if (!text.empty()) SecureZeroMemory(text.data(), text.size() * sizeof(typename Text::value_type)); }
};

struct ProtectedBuffer {
    DATA_BLOB data{};
    ~ProtectedBuffer() {
        if (data.pbData) {
            SecureZeroMemory(data.pbData, data.cbData);
            LocalFree(data.pbData);
        }
    }
};

struct InvalidCsv {};

class Csv {
    std::string& input_;
    size_t pos_{};
    static bool delimiter(char c) { return c == ',' || c == '\r' || c == '\n'; }
    std::string_view field() {
        if (pos_ < input_.size() && input_[pos_] == '"') {
            const auto first = ++pos_;
            auto write = first;
            while (pos_ < input_.size()) {
                const char c = input_[pos_++];
                if (c == '"') {
                    if (pos_ == input_.size() || input_[pos_] != '"') {
                        if (pos_ != input_.size() && !delimiter(input_[pos_])) throw InvalidCsv{};
                        return {input_.data() + first, write - first};
                    }
                    ++pos_;
                }
                input_[write++] = c;
            }
            throw InvalidCsv{};
        }
        const auto first = pos_;
        while (pos_ < input_.size() && !delimiter(input_[pos_])) {
            if (input_[pos_++] == '"') throw InvalidCsv{};
        }
        return {input_.data() + first, pos_ - first};
    }
public:
    explicit Csv(std::string& input) : input_(input) {
        if (input_.starts_with("\xef\xbb\xbf")) pos_ = 3;
    }
    bool row(std::vector<std::string_view>& cells) {
        cells.clear();
        if (pos_ == input_.size()) return false;
        for (;;) {
            cells.push_back(field());
            if (pos_ == input_.size()) return true;
            const auto separator = input_[pos_++];
            if (separator == ',') continue;
            if (separator == '\r' && pos_ < input_.size() && input_[pos_] == '\n') ++pos_;
            return true;
        }
    }
};

bool decode(std::string_view utf8, std::wstring& text) {
    text.clear();
    if (utf8.empty()) return true;
    if (utf8.size() > max_field_bytes) return false;
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), nullptr, 0);
    if (!count) return false;
    text.resize(static_cast<size_t>(count));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), text.data(), count) == count;
}

DATA_BLOB bytes(std::wstring& text) {
    return {DWORD(text.size() * sizeof(wchar_t)), reinterpret_cast<BYTE*>(text.data())};
}

std::wstring entropy_for(const std::wstring& origin, const std::wstring& username) {
    return L"Still password vault\n" + origin + L"\n" + username;
}

struct ImportRow {
    std::wstring origin;
    SavedLogin account;
};

std::vector<ImportRow> read_csv(const fs::path& path, PasswordImport& result) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto length = stream.tellg();
    if (!stream || length <= 0 || length > std::streamoff(max_csv_bytes)) throw InvalidCsv{};
    Sensitive<std::string> buffer;
    buffer.text.resize(static_cast<size_t>(length));
    if (!stream.seekg(0) || !stream.read(buffer.text.data(), length) ||
        buffer.text.find('\0') != std::string::npos) throw InvalidCsv{};
    Csv csv(buffer.text);
    std::vector<std::string_view> cells;
    if (!csv.row(cells)) throw InvalidCsv{};
    const auto columns = cells.size();
    const auto column = [&cells, columns](std::string_view label, bool required = true) {
        const auto count = std::count(cells.begin(), cells.end(), label);
        if (count > 1 || (required && count != 1)) throw InvalidCsv{};
        return count ? static_cast<size_t>(std::find(cells.begin(), cells.end(), label) - cells.begin()) : columns;
    };
    const auto url = column("url"), name = column("username"), password = column("password");
    const auto realm = column("httpRealm", false), action = column("formActionOrigin", false);

    std::vector<ImportRow> rows;
    while (csv.row(cells)) {
        if (cells.size() == 1 && cells.front().empty()) continue;
        if (cells.size() != columns) throw InvalidCsv{};
        std::wstring address, username;
        const auto secret = cells[password];
        if (secret.empty() || secret.size() > max_field_bytes ||
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, secret.data(), int(secret.size()), nullptr, 0) ||
            !decode(cells[url], address) || !decode(cells[name], username)) {
            ++result.skipped;
            continue;
        }
        auto origin = password_origin(address);
        if (origin.empty()) { ++result.skipped; continue; }
        // HTTP authentication and cross-origin forms have different credential boundaries.
        std::wstring form_origin;
        if ((realm != columns && !cells[realm].empty()) ||
            (action != columns && !cells[action].empty() &&
             (!decode(cells[action], form_origin) || password_origin(form_origin) != origin))) {
            ++result.skipped;
            continue;
        }
        auto context = entropy_for(origin, username);
        auto entropy = bytes(context);
        DATA_BLOB input{DWORD(secret.size()), reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()))};
        ProtectedBuffer output;
        if (!CryptProtectData(&input, L"Still password", &entropy, nullptr, nullptr,
            CRYPTPROTECT_UI_FORBIDDEN, &output.data)) throw std::runtime_error("Password encryption failed");
        rows.push_back({std::move(origin), {std::move(username),
            {output.data.pbData, output.data.pbData + output.data.cbData}}});
    }
    return rows;
}

void sql_check(int code, int expected = SQLITE_OK) {
    if (code != expected) throw std::runtime_error("Password storage failed");
}

using SqlStatement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
SqlStatement statement(sqlite3* db, const char* sql) {
    sqlite3_stmt* query{};
    sql_check(sqlite3_prepare_v2(db, sql, -1, &query, nullptr));
    return {query, sqlite3_finalize};
}

void bind(sqlite3_stmt* query, int index, const std::wstring& value) {
    sql_check(sqlite3_bind_text16(query, index, value.c_str(), -1, SQLITE_TRANSIENT));
}

void js_string(std::wstring& script, const std::wstring& value) {
    constexpr wchar_t digits[] = L"0123456789abcdef";
    script.push_back(L'"');
    for (auto c : value) {
        script.append({L'\\', L'u', digits[(c >> 12) & 15], digits[(c >> 8) & 15],
            digits[(c >> 4) & 15], digits[c & 15]});
    }
    script.push_back(L'"');
}
}

std::wstring password_origin(std::wstring_view url) {
    if (url.size() > max_field_bytes || url.find(L'\0') != std::wstring_view::npos) return {};
    auto origin = web_origin(url);
    return origin.starts_with(L"https://") ? origin : std::wstring{};
}

PasswordImport import_passwords(sqlite3* db, const fs::path& path) {
    PasswordImport result;
    try {
        const auto rows = read_csv(path, result);
        auto query = statement(db, "INSERT INTO passwords(origin,username,secret) VALUES(?,?,?)"
            " ON CONFLICT(origin,username) DO NOTHING");
        sql_check(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));
        try {
            for (const auto& row : rows) {
                bind(query.get(), 1, row.origin);
                bind(query.get(), 2, row.account.username);
                sql_check(sqlite3_bind_blob(query.get(), 3, row.account.secret.data(), int(row.account.secret.size()), SQLITE_TRANSIENT));
                sql_check(sqlite3_step(query.get()), SQLITE_DONE);
                if (sqlite3_changes(db)) ++result.added;
                else ++result.existing;
                sql_check(sqlite3_reset(query.get()));
            }
            sql_check(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr));
        } catch (...) {
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    } catch (const InvalidCsv&) {
        return {.invalid_file = true};
    } catch (...) {
        return {.failed = true};
    }
    return result;
}

std::vector<SavedLogin> lookup_passwords(sqlite3* db, const std::wstring& origin) {
    auto query = statement(db, "SELECT username,secret FROM passwords WHERE origin=? ORDER BY username");
    bind(query.get(), 1, origin);
    std::vector<SavedLogin> matches;
    for (int state = sqlite3_step(query.get()); state != SQLITE_DONE; state = sqlite3_step(query.get())) {
        sql_check(state, SQLITE_ROW);
        const auto username = static_cast<const wchar_t*>(sqlite3_column_text16(query.get(), 0));
        const auto secret = static_cast<const BYTE*>(sqlite3_column_blob(query.get(), 1));
        const auto size = sqlite3_column_bytes(query.get(), 1);
        if (username && secret && size > 0) matches.push_back({username, {secret, secret + size}});
    }
    return matches;
}

std::optional<fs::path> choose_password_file(HWND owner) {
    Com<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(dialog.put())))) return {};
    const COMDLG_FILTERSPEC types[]{{L"Firefox password export", L"*.csv"}};
    dialog->SetFileTypes(UINT(std::size(types)), types);
    dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT);
    dialog->SetTitle(L"Import Firefox passwords");
    if (FAILED(dialog->Show(owner))) return {};
    Com<IShellItem> item;
    if (FAILED(dialog->GetResult(item.put()))) return {};
    PWSTR raw{};
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw))) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
    return fs::path(path.get());
}

HRESULT fill_password(ICoreWebView2* view, const std::wstring& origin, SavedLogin& login,
    ICoreWebView2ExecuteScriptCompletedHandler* completion) {
    auto context = entropy_for(origin, login.username);
    auto entropy = bytes(context);
    DATA_BLOB sealed{DWORD(login.secret.size()), login.secret.data()};
    ProtectedBuffer opened;
    if (!CryptUnprotectData(&sealed, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &opened.data))
        return HRESULT_FROM_WIN32(GetLastError());
    Sensitive<std::wstring> password;
    if (!opened.data.cbData || !decode({reinterpret_cast<char*>(opened.data.pbData), opened.data.cbData}, password.text))
        return E_FAIL;

    constexpr std::wstring_view code = LR"JS(
      if (window !== window.top || location.origin !== origin || !window.isSecureContext) return false;
      const visible = (input) => !input.disabled && !input.readOnly && input.getClientRects().length > 0 &&
        getComputedStyle(input).visibility === 'visible' && getComputedStyle(input).opacity !== '0';
      const active = document.activeElement;
      const fields = [...document.querySelectorAll('input[type=password]')].filter(
        input => visible(input) && !input.autocomplete.toLowerCase().split(/\s+/).includes('new-password'));
      const focused = fields.includes(active) ? [active] : active?.form
        ? fields.filter(input => input.form === active.form) : [];
      const secret = focused.length === 1 ? focused[0] : fields.length === 1 ? fields[0] : null;
      if (!secret || (secret.form && new URL(secret.form.action, location.href).origin !== origin)) return false;
      const group = secret.form ? [...secret.form.elements] : [];
      const names = group.filter(input => input instanceof HTMLInputElement && visible(input) &&
        ['text','email','tel'].includes(input.type) && (input.compareDocumentPosition(secret) & 4));
      const named = names.filter(input => input.autocomplete.toLowerCase().split(/\s+/).includes('username'));
      const identity = named.length === 1 ? named[0] : names.includes(active) ? active : names.length === 1 ? names[0] : null;
      if (username && names.length && !identity) return false;
      const setValue = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set;
      if (username && identity) setValue.call(identity, username);
      setValue.call(secret, password);
      if (username && identity) identity.dispatchEvent(new Event('input', {bubbles:true}));
      secret.dispatchEvent(new Event('input', {bubbles:true}));
      return true;
    })( )JS";
    Sensitive<std::wstring> script;
    script.text.reserve(code.size() + 80 + 6 * (origin.size() + login.username.size() + password.text.size()));
    script.text.append(L"((origin, username, password) => {");
    script.text.append(code);
    js_string(script.text, origin);
    script.text.push_back(L',');
    js_string(script.text, login.username);
    script.text.push_back(L',');
    js_string(script.text, password.text);
    script.text.push_back(L')');
    return view->ExecuteScript(script.text.c_str(), completion);
}

void Browser::import_passwords() {
    if (!store_ || launch_.private_mode || importing_passwords_) return;
    // A modal file picker can process other window messages while it is open.
    importing_passwords_ = true;
    auto file = choose_password_file(window_);
    if (!file || closing_) { importing_passwords_ = false; return; }
    status(L"Importing passwords…");
    store_->import_password_file(std::move(*file));
}

Tab* Browser::login_tab(const LoginRequest& request) {
    if (closing_ || launch_.private_mode || panel_ != Panel::None || active_id_ != request.tab.id) return nullptr;
    auto* current = tab(request.tab);
    if (!current || !current->view || !current->document_ready || current->loading ||
        current->navigation != request.navigation) return nullptr;
    PWSTR raw{};
    if (FAILED(current->view->get_Source(&raw))) return nullptr;
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> source(raw, CoTaskMemFree);
    return source && password_origin(source.get()) == request.origin ? current : nullptr;
}

void Browser::request_saved_login() {
    if (!store_ || launch_.private_mode || choosing_login_ || login_request_) return;
    auto* current = selected();
    if (!current || !current->view) return;
    PWSTR raw{};
    if (FAILED(current->view->get_Source(&raw))) return;
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> source(raw, CoTaskMemFree);
    LoginRequest request{current->key, current->navigation, ++next_login_request_,
        source ? password_origin(source.get()) : std::wstring{}};
    if (request.origin.empty() || !login_tab(request)) {
        MessageBoxW(window_, L"Open a secure website’s sign-in page before filling a saved login.",
            L"Still passwords", MB_OK | MB_ICONINFORMATION);
        return;
    }
    login_request_ = request;
    store_->find_passwords(request.origin, request.id);
}

void Browser::accept_saved_login(PasswordLookup& lookup) {
    if (!login_request_ || login_request_->id != lookup.request) return;
    auto request = std::move(*login_request_);
    login_request_.reset();
    if (!login_tab(request)) return;
    if (lookup.failed || lookup.accounts.empty()) {
        MessageBoxW(window_, lookup.failed ? L"Still couldn’t read the password vault." : L"No saved login for this site.",
            L"Still passwords", MB_OK | MB_ICONINFORMATION);
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, request.origin.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < lookup.accounts.size(); ++i) {
        const auto& username = lookup.accounts[i].username;
        auto label = username.empty() ? std::wstring(L"No username") : username.substr(0, 120);
        if (username.size() > 120) label += L"…";
        for (size_t j = 0; j < label.size(); ++j) {
            if (label[j] < L' ') label[j] = L' ';
            else if (label[j] == L'&') label.insert(j++, 1, L'&');
        }
        AppendMenuW(menu, MF_STRING, i + 1, label.c_str());
    }
    choosing_login_ = true;
    const auto anchor = chrome_->anchor(Menu);
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, anchor.x, anchor.y, 0, window_, nullptr);
    choosing_login_ = false;
    DestroyMenu(menu);
    if (!choice || size_t(choice) > lookup.accounts.size()) return;

    auto* current = login_tab(request);
    if (!current) return;
    auto handler = callback<ICoreWebView2ExecuteScriptCompletedHandler>(
        [this, weak = guard(), request](HRESULT error, LPCWSTR result) {
            if (live(weak) && login_tab(request) && (FAILED(error) || !result || std::wstring_view(result) != L"true"))
                MessageBoxW(window_, L"Still couldn’t find a matching sign-in form on this page.",
                    L"Still passwords", MB_OK | MB_ICONINFORMATION);
        });
    if (FAILED(fill_password(current->view.get(), request.origin, lookup.accounts[size_t(choice - 1)], handler.get())))
        MessageBoxW(window_, L"Still couldn’t fill this saved login.", L"Still passwords", MB_OK | MB_ICONINFORMATION);
}
}
