#include "browser.hpp"
#include "updates.hpp"
#include <knownfolders.h>
#include <exception>

using namespace still;

namespace {
int startup_notice(HINSTANCE instance, int show, Clock::time_point start, const wchar_t* message) {
    try {
        Launch launch;
        launch.startup_notice = message;
        Browser browser(std::move(launch), start);
        browser.run(instance, show == SW_HIDE ? SW_SHOWNORMAL : show);
    } catch (...) {}
    return 1;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    const auto start = Clock::now();
    try {
        Launch launch;
        const auto args = arguments();
        if (!args.empty() && args.front() == L"--apply-update") return apply_update(args);
        if (!args.empty() && args.front() == L"--open-url") {
            if (args.size() != 2 || !web_url(args[1])) return 1;
            launch.urls.push_back(args[1]);
        } else {
            for (size_t i = 0; i < args.size(); ++i) {
                if (i == 0 && args[i] == L"--update-result" && args.size() >= 3) {
                    launch.update_message = finish_update(args[1], args[2]);
                    i += 2;
                } else if (args[i] == L"--private") launch.private_mode = true;
                else if (args[i] == L"--profile" && i + 1 < args.size()) {
                    launch.explicit_profile = true;
                    launch.directory = fs::absolute(args[++i]).lexically_normal();
                } else if (args[i] == L"--metrics" && i + 1 < args.size()) {
                    launch.metrics = fs::absolute(args[++i]);
                } else if (args[i] == L"--background-views" && i + 1 < args.size()) {
                    const auto limit = args[++i];
                    if (limit.size() == 1 && limit.front() >= L'1' && limit.front() <= L'8')
                        launch.background_views = static_cast<std::size_t>(limit.front() - L'0');
                } else if (!(args[i].starts_with(L"--"))) {
                    launch.urls.push_back(args[i]);
                }
            }
        }
        if (launch.private_mode) {
            GUID uuid{};
            if (FAILED(CoCreateGuid(&uuid))) return 1;
            wchar_t token[48]{};
            StringFromGUID2(uuid, token, static_cast<int>(std::size(token)));
            launch.directory = fs::temp_directory_path() / (std::wstring(L"Still-Private-") + token);
        } else if (launch.directory.empty()) {
            auto local = known_folder(FOLDERID_LocalAppData);
            if (local.empty()) return 1;
            launch.directory = local / L"Still";
        }

        // A single owner serializes the database and WebView2 profile.
        auto path_key = launch.directory.wstring();
        CharLowerBuffW(path_key.data(), static_cast<DWORD>(path_key.size()));
        uint64_t hash = 14695981039346656037ull;
        for (auto value : path_key) hash = (hash ^ uint64_t(value)) * 1099511628211ull;
        const auto name = L"Local\\StillBrowser." + std::to_wstring(hash);
        HANDLE handle = CreateMutexW(nullptr, FALSE, name.c_str());
        const DWORD mutex_error = GetLastError();
        std::unique_ptr<void, decltype(&CloseHandle)> lock(handle, CloseHandle);
        if (!lock) return 1;
        if (mutex_error == ERROR_ALREADY_EXISTS) {
            if (!launch.explicit_profile && !launch.private_mode) {
                if (HWND win = FindWindowW(L"StillBrowser", L"Still")) {
                    ShowWindow(win, SW_RESTORE);
                    SetForegroundWindow(win);
                    for (const auto& url : launch.urls) {
                        COPYDATASTRUCT packet{1, static_cast<DWORD>((url.size() + 1)*sizeof(wchar_t)), const_cast<wchar_t*>(url.c_str())};
                        SendMessageTimeoutW(win, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&packet), SMTO_ABORTIFHUNG, 1000, nullptr);
                    }
                    return 0;
                }
            }
            return startup_notice(instance, show, start, L"This Still profile is already open.");
        }
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
        const auto temporary = launch.private_mode ? launch.directory : fs::path{};
        std::unique_ptr<void, decltype(&CloseHandle)> web_process(nullptr, CloseHandle);
        int result{};
        {
            struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
            Browser browser(std::move(launch), start);
            result = browser.run(instance, show);
            web_process.reset(browser.take_private_process());
        }
        if (!temporary.empty()) {
            if (web_process) WaitForSingleObject(web_process.get(), 5000);
            std::error_code error;
            for (int attempt = 0; attempt < 12; ++attempt) {
                fs::remove_all(temporary, error);
                if (!error) break;
                Sleep(125);
            }
        }
        return result;
    } catch (const std::exception&) {
        return startup_notice(instance, show, start, L"Still could not initialize its Windows profile.");
    }
}
