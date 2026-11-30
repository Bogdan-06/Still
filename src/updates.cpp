#include "updates.hpp"

#include <bcrypt.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <winver.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace still {
namespace {
using Json = nlohmann::json;
using Version = std::array<unsigned, 3>;
using Bytes = std::vector<BYTE>;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr auto repo_api = L"https://api.github.com/repos/Bogdan-06/Still/releases/latest";
constexpr auto release_prefix = L"https://github.com/Bogdan-06/Still/releases/download/";
constexpr std::wstring_view stage_prefix = L".still-update-";
constexpr size_t asset_limit = 64 * 1024 * 1024;

struct UpdateFailure { const wchar_t* text; };
void check(bool value, const wchar_t* error) { if (!value) throw UpdateFailure{error}; }

std::optional<Version> version(std::wstring_view text) {
    Version result{};
    for (size_t i = 0; i < result.size(); ++i) {
        const auto dot = text.find(L'.');
        const auto part = text.substr(0, dot);
        if (part.empty() || part.size() > 5 || (part.size() > 1 && part.front() == L'0') ||
            (i + 1 == result.size()) != (dot == std::wstring_view::npos)) return {};
        unsigned value{};
        for (const auto ch : part) {
            if (ch < L'0' || ch > L'9') return {};
            value = value * 10 + unsigned(ch - L'0');
        }
        if (value > 65535) return {};
        result[i] = value;
        if (dot != std::wstring_view::npos) text.remove_prefix(dot + 1);
    }
    return result;
}

std::wstring file_version(const fs::path& file) {
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), nullptr);
    if (!size || size > 65536) return {};
    Bytes buffer(size);
    VS_FIXEDFILEINFO* info{};
    UINT length{};
    if (!GetFileVersionInfoW(file.c_str(), 0, size, buffer.data()) ||
        !VerQueryValueW(buffer.data(), L"\\", reinterpret_cast<void**>(&info), &length) ||
        length < sizeof(*info) || info->dwSignature != 0xfeef04bd || LOWORD(info->dwFileVersionLS)) return {};
    return std::to_wstring(HIWORD(info->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(info->dwFileVersionMS)) +
        L"." + std::to_wstring(HIWORD(info->dwFileVersionLS));
}

bool digest_valid(std::wstring_view digest) {
    return digest.size() == 64 && std::all_of(digest.begin(), digest.end(),
        [](wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'); });
}
std::wstring sha256(const Bytes& bytes) {
    std::array<BYTE, 32> hash{};
    DWORD length = DWORD(hash.size());
    check(CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, nullptr, bytes.data(), DWORD(bytes.size()),
        hash.data(), &length) && length == hash.size(), L"Couldn’t verify the download.");
    std::wstring text;
    for (const auto byte : hash) {
        text += L"0123456789abcdef"[byte >> 4];
        text += L"0123456789abcdef"[byte & 15];
    }
    return text;
}

Bytes fetch(std::wstring address, size_t limit, bool api = false) {
    using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    constexpr auto network_error = L"Couldn’t reach GitHub. Try again.";
    Internet session(WinHttpOpen(L"Still Updates", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0),
        WinHttpCloseHandle);
    check(bool(session) && WinHttpSetTimeouts(session.get(), 8000, 8000, 8000, 8000), network_error);
    for (unsigned redirects = 0; redirects <= 4; ++redirects) {
        URL_COMPONENTS url{};
        url.dwStructSize = sizeof(url);
        url.dwHostNameLength = url.dwUrlPathLength = url.dwExtraInfoLength =
            url.dwUserNameLength = url.dwPasswordLength = DWORD(-1);
        check(WinHttpCrackUrl(address.c_str(), DWORD(address.size()), 0, &url) &&
            url.nScheme == INTERNET_SCHEME_HTTPS && url.nPort == INTERNET_DEFAULT_HTTPS_PORT &&
            !url.dwUserNameLength && !url.dwPasswordLength, L"GitHub sent an invalid update URL.");
        const std::wstring host(url.lpszHostName, url.dwHostNameLength);
        check(api ? host == L"api.github.com" : (host == L"github.com" ||
            host == L"release-assets.githubusercontent.com" || host == L"objects.githubusercontent.com" ||
            host == L"github-releases.githubusercontent.com"), L"GitHub redirected the update to an unexpected host.");
        std::wstring path(url.lpszUrlPath, url.dwUrlPathLength);
        if (url.dwExtraInfoLength) path.append(url.lpszExtraInfo, url.dwExtraInfoLength);
        Internet connection(WinHttpConnect(session.get(), host.c_str(), url.nPort, 0), WinHttpCloseHandle);
        check(bool(connection), network_error);
        Internet request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, nullptr, nullptr,
            WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
        DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_REDIRECTS;
        const auto headers = api ? L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n" : nullptr;
        check(bool(request) && WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) &&
            WinHttpSendRequest(request.get(), headers, headers ? DWORD(-1) : 0, nullptr, 0, 0, 0) &&
            WinHttpReceiveResponse(request.get(), nullptr), network_error);
        DWORD status{}, size = sizeof(status);
        check(WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            nullptr, &status, &size, nullptr), network_error);
        if (!api && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            size = 0;
            WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, nullptr, nullptr, &size, nullptr);
            check(size > sizeof(wchar_t) && size <= 16384, L"GitHub sent an invalid download redirect.");
            address.resize(size / sizeof(wchar_t));
            check(WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION,
                nullptr, address.data(), &size, nullptr), L"GitHub sent an invalid download redirect.");
            address.resize(std::wcslen(address.c_str()));
            continue;
        }
        check(status == 200, status == 403 || status == 429 ?
            L"GitHub is temporarily limiting update checks. Try again later." : network_error);
        Bytes bytes;
        std::array<BYTE, 32768> chunk{};
        const auto deadline = Clock::now() + std::chrono::seconds(45);
        for (;;) {
            DWORD count{};
            check(Clock::now() < deadline && WinHttpReadData(request.get(), chunk.data(), DWORD(chunk.size()), &count),
                L"The update download timed out.");
            if (!count) return bytes;
            check(bytes.size() + count <= limit, L"GitHub returned a larger file than expected.");
            bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + count);
        }
    }
    throw UpdateFailure{L"GitHub sent too many download redirects."};
}

std::optional<UpdateRelease> latest(std::wstring_view installed) {
    const auto bytes = fetch(repo_api, 512 * 1024, true);
    const auto doc = Json::parse(bytes.begin(), bytes.end());
    check(!doc.at("draft").get<bool>() && !doc.at("prerelease").get<bool>(), L"No stable GitHub release is available.");
    const auto tag = doc.at("tag_name").get<std::string>();
    check(tag.size() > 1 && tag[0] == 'v', L"GitHub returned an invalid release version.");
    const std::wstring number(tag.begin() + 1, tag.end());
    const auto offered = version(number), current = version(installed);
    check(offered.has_value() && current.has_value(), L"Couldn’t read the release version.");
    if (*offered <= *current) return {};
    const auto expected = std::wstring(release_prefix) + L"v" + number + L"/Still.exe";
    for (const auto& asset : doc.at("assets")) {
        if (asset.value("name", "") != "Still.exe" || asset.value("state", "") != "uploaded") continue;
        const auto url = asset.value("browser_download_url", "");
        if (std::wstring(url.begin(), url.end()) != expected) continue;
        const auto size = asset.at("size").get<uint64_t>();
        const auto digest = asset.at("digest").get<std::string>();
        if (size && size <= asset_limit && digest.starts_with("sha256:")) {
            const std::wstring hash(digest.begin() + 7, digest.end());
            if (digest_valid(hash)) return UpdateRelease{number, hash, size_t(size)};
        }
    }
    throw UpdateFailure{L"The GitHub release is missing a verifiable Still.exe."};
}

bool stage_name(std::wstring_view name) {
    if (!name.starts_with(stage_prefix)) return false;
    name.remove_prefix(stage_prefix.size());
    if (name.size() != 38 || name.front() != L'{' || name.back() != L'}') return false;
    for (size_t i = 1; i < name.size() - 1; ++i) {
        const auto c = name[i];
        if (i == 9 || i == 14 || i == 19 || i == 24) { if (c != L'-') return false; }
        else if (!((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'))) return false;
    }
    return true;
}

bool ordinary(const fs::path& path, bool directory = false) {
    const auto value = GetFileAttributesW(path.c_str());
    return value != INVALID_FILE_ATTRIBUTES && !(value & FILE_ATTRIBUTE_REPARSE_POINT) &&
        bool(value & FILE_ATTRIBUTE_DIRECTORY) == directory;
}
void cleanup(const fs::path& directory) {
    if (!stage_name(directory.filename().wstring()) || !ordinary(directory, true)) return;
    for (const auto* name : {L"candidate.exe", L"previous.exe", L"updater.exe"}) DeleteFileW((directory / name).c_str());
    RemoveDirectoryW(directory.c_str());
}

bool x64_program(const Bytes& bytes) {
    if (bytes.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    IMAGE_DOS_HEADER dos{};
    memcpy(&dos, bytes.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < LONG(sizeof(IMAGE_DOS_HEADER)) ||
        size_t(dos.e_lfanew) > bytes.size() - sizeof(IMAGE_DOS_HEADER)) return false;
    DWORD signature{};
    IMAGE_FILE_HEADER header{};
    memcpy(&signature, bytes.data() + dos.e_lfanew, sizeof(signature));
    memcpy(&header, bytes.data() + dos.e_lfanew + sizeof(signature), sizeof(header));
    return signature == IMAGE_NT_SIGNATURE && header.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        (header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) && !(header.Characteristics & IMAGE_FILE_DLL);
}

std::shared_ptr<StagedUpdate> prepare(const fs::path& file, const UpdateRelease& release) {
    check(ordinary(file), L"Still needs a regular executable file to update in place.");
    GUID guid{};
    wchar_t id[40]{};
    check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, id, 40) > 0, L"Couldn’t prepare the update folder.");
    auto staging = std::make_shared<StagedUpdate>();
    const auto directory = file.parent_path() / (std::wstring(stage_prefix) + id);
    check(CreateDirectoryW(directory.c_str(), nullptr), L"Still needs write access to the folder containing its executable.");
    staging->directory = directory;

    const auto path = std::wstring(release_prefix) + L"v" + release.version + L"/Still.exe";
    const auto bytes = fetch(path, release.size);
    check(bytes.size() == release.size && sha256(bytes) == release.digest && x64_program(bytes),
        L"The download failed verification. Still kept the current version.");
    const auto candidate = directory / L"candidate.exe";
    {
        Handle out(CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr),
            CloseHandle);
        DWORD written{};
        check(out.get() != INVALID_HANDLE_VALUE && WriteFile(out.get(), bytes.data(), DWORD(bytes.size()), &written, nullptr)
            && written == bytes.size() && FlushFileBuffers(out.get()), L"Couldn’t save the verified download.");
    }
    check(file_version(candidate) == release.version, L"The download has an unexpected Windows file version.");
    return staging;
}

bool launch_process(const fs::path& exe, std::vector<std::wstring> arguments, HANDLE inherit = nullptr) {
    std::wstring command;
    const auto append = [&](std::wstring_view arg) {
        if (!command.empty()) command += L' ';
        command += L'"';
        size_t slashes{};
        for (const auto c : arg) {
            if (c == L'\\') { ++slashes; continue; }
            command.append(slashes * (c == L'"' ? 2 : 1) + (c == L'"'), L'\\');
            slashes = 0;
            command += c;
        }
        command.append(slashes * 2, L'\\');
        command += L'"';
    };
    append(exe.wstring());
    for (const auto& arg : arguments) append(arg);

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = inherit ? sizeof(startup) : sizeof(STARTUPINFOW);
    SIZE_T count{};
    if (inherit) InitializeProcThreadAttributeList(nullptr, 1, 0, &count);
    std::vector<std::byte> attributes(count);
    struct AttributeList {
        LPPROC_THREAD_ATTRIBUTE_LIST value{};
        ~AttributeList() { if (value) DeleteProcThreadAttributeList(value); }
    } list;
    if (inherit) {
        auto* buffer = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (!InitializeProcThreadAttributeList(buffer, 1, 0, &count)) return false;
        list.value = startup.lpAttributeList = buffer;
        if (!UpdateProcThreadAttribute(buffer, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherit, sizeof(inherit), nullptr, nullptr))
            return false;
    }
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, inherit != nullptr,
        inherit ? EXTENDED_STARTUPINFO_PRESENT : 0, nullptr, exe.parent_path().c_str(), &startup.StartupInfo, &process))
        return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
}

StagedUpdate::~StagedUpdate() { if (!handed_off && !directory.empty()) cleanup(directory); }

Updates::Updates(const fs::path& profile)
    : file_(executable()), marker_(profile / L"update-check"), current_(file_version(file_)) {}

bool Updates::start(std::function<UpdateReply()> work, UpdateState running) {
    if (job_.valid()) return false;
    try {
        std::promise<UpdateReply> promise;
        job_ = promise.get_future();
        std::thread([job = std::move(work), promise = std::move(promise)]() mutable {
            try { promise.set_value(job()); }
            catch (const UpdateFailure& failure) { promise.set_value({{}, {}, failure.text}); }
            catch (...) { promise.set_value({{}, {}, L"Couldn’t process the GitHub release."}); }
        }).detach();
        state_ = running;
        error_.clear();
        return true;
    } catch (...) {
        job_ = {};
        state_ = UpdateState::error;
        error_ = L"Couldn’t start the update.";
        return false;
    }
}

bool Updates::check(bool automatic) {
    if (job_.valid() || staged_ || (automatic && release_)) return false;
    using FileClock = fs::file_time_type::clock;
    std::error_code error;
    const auto timestamp = fs::last_write_time(marker_, error);
    const auto now = FileClock::now();
    if (automatic && !error && timestamp <= now && now - timestamp < std::chrono::hours(12)) return false;
    if (!start([installed = current_] { return UpdateReply{latest(installed), {}, {}}; }, UpdateState::checking))
        return false;
    std::ofstream(marker_).put('\n');
    return true;
}

bool Updates::download() {
    if (!release_ || staged_) return false;
    return start([file = file_, release = *release_] { return UpdateReply{release, prepare(file, release), {}}; },
        UpdateState::downloading);
}

bool Updates::poll() {
    if (!job_.valid() || job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    auto result = job_.get();
    if (!result.error.empty()) {
        error_ = std::move(result.error);
        state_ = release_ ? UpdateState::available : UpdateState::error;
        return true;
    }
    release_ = std::move(result.release);
    staged_ = std::move(result.staged);
    state_ = staged_ ? UpdateState::ready : release_ ? UpdateState::available : UpdateState::current;
    return true;
}

bool Updates::restart(const fs::path& profile) {
    if (!staged_ || !release_) return false;
    const auto helper = staged_->directory / L"updater.exe";
    if (!ordinary(file_) || !CopyFileW(file_.c_str(), helper.c_str(), FALSE)) {
        error_ = L"Couldn’t start the updater. Still kept the current version.";
        return false;
    }
    HANDLE wait{};
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &wait, SYNCHRONIZE, TRUE, 0)) {
        error_ = L"Couldn’t start the updater. Still kept the current version.";
        return false;
    }
    const Handle keep(wait, CloseHandle);
    if (!launch_process(helper, {L"--apply-update", file_.wstring(), std::to_wstring(UINT_PTR(wait)),
        release_->version, release_->digest, profile.wstring()}, wait)) {
        error_ = L"Couldn’t start the updater. Still kept the current version.";
        return false;
    }
    staged_->handed_off = true;
    return true;
}

std::wstring Updates::detail() const {
    if (!error_.empty()) return error_;
    const auto installed = L"Still " + current_;
    switch (state_) {
    case UpdateState::checking: return L"Checking GitHub for updates…";
    case UpdateState::current: return installed + L" is up to date";
    case UpdateState::available: return L"Still " + release_->version + L" is available";
    case UpdateState::downloading: return L"Downloading and verifying Still " + release_->version + L"…";
    case UpdateState::ready: return L"Still " + release_->version + L" is ready to install";
    case UpdateState::error: return L"Couldn’t check for updates";
    default: return installed;
    }
}

int apply_update(const std::vector<std::wstring>& args) {
    if (args.size() != 6) return 1;
    const auto helper = executable();
    const auto folder = helper.parent_path();
    const fs::path target(args[1]);
    const auto offered = version(args[3]), installed = version(file_version(helper));
    if (helper.filename() != L"updater.exe" || !stage_name(folder.filename().wstring()) ||
        folder.parent_path() != target.parent_path() ||
        !ordinary(folder, true) || !ordinary(target) || !offered || !installed || *offered <= *installed ||
        !digest_valid(args[4])) return 1;
    if (args[2].empty() || args[2].size() > 20 || !std::all_of(args[2].begin(), args[2].end(),
        [](wchar_t c) { return c >= L'0' && c <= L'9'; })) return 1;
    const Handle parent(reinterpret_cast<HANDLE>(UINT_PTR(std::stoull(args[2]))), CloseHandle);
    if (!parent || WaitForSingleObject(parent.get(), 35000) != WAIT_OBJECT_0) return 1;
    const auto candidate = folder / L"candidate.exe", backup = folder / L"previous.exe";
    const auto start = [&](std::wstring_view result) {
        std::vector<std::wstring> relaunch{L"--update-result", folder.filename().wstring(), std::wstring(result)};
        if (!args[5].empty()) { relaunch.push_back(L"--profile"); relaunch.push_back(args[5]); }
        return launch_process(target, std::move(relaunch));
    };
    auto key = target.wstring();
    CharLowerBuffW(key.data(), DWORD(key.size()));
    uint64_t hash = 14695981039346656037ull;
    for (const auto ch : key) hash = (hash ^ uint64_t(ch)) * 1099511628211ull;
    const auto name = L"Local\\StillUpdate." + std::to_wstring(hash);
    const Handle mutex(CreateMutexW(nullptr, FALSE, name.c_str()), CloseHandle);
    const auto acquired = mutex ? WaitForSingleObject(mutex.get(), 12000) : WAIT_FAILED;
    if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) {
        start(L"failed");
        return 1;
    }
    struct ReleaseMutexOnExit {
        HANDLE value;
        ~ReleaseMutexOnExit() { ReleaseMutex(value); }
    } release_mutex{mutex.get()};
    if (const auto current = version(file_version(target)); current && *current >= *offered) {
        start(L"installed");
        return 0;
    }
    const auto valid = [&] {
        try {
            std::error_code error;
            const auto size = fs::file_size(candidate, error);
            if (error || !size || size > asset_limit || !ordinary(candidate) || file_version(candidate) != args[3] ||
                file_version(target) != file_version(helper)) return false;
            std::ifstream input(candidate, std::ios::binary);
            Bytes bytes(static_cast<size_t>(size));
            return bool(input.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) &&
                x64_program(bytes) && sha256(bytes) == args[4];
        } catch (...) { return false; }
    };
    if (!valid() || !CopyFileW(target.c_str(), backup.c_str(), TRUE) ||
        !MoveFileExW(candidate.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        start(L"failed");
        return 1;
    }
    if (start(L"installed")) return 0;
    if (MoveFileExW(backup.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        start(L"failed");
    return 1;
}

std::wstring finish_update(std::wstring_view job, std::wstring_view result) {
    if (!stage_name(job) || (result != L"installed" && result != L"failed")) return {};
    const auto directory = executable().parent_path() / job;
    for (int attempt = 0; attempt < 15 && ordinary(directory, true); ++attempt) {
        cleanup(directory);
        if (ordinary(directory, true)) Sleep(50);
    }
    return result == L"installed" ? L"Still was updated." :
        L"Still couldn’t replace its executable. Close other Still windows and try again.";
}
}
