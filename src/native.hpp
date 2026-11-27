#pragma once
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <WebView2.h>
#ifndef _MSC_VER
#include "webview_uuids.hpp"
#endif
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace still {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

template<class T> class Com {
    T* ptr_{};
public:
    Com() = default;
    explicit Com(T* ptr) : ptr_(ptr) { if (ptr_) ptr_->AddRef(); }
    Com(const Com& other) : Com(other.ptr_) {}
    Com(Com&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
    ~Com() { reset(); }
    Com& operator=(Com other) noexcept { std::swap(ptr_, other.ptr_); return *this; }
    void reset() { if (auto* ptr = std::exchange(ptr_, nullptr)) ptr->Release(); }
    void attach(T* ptr) { reset(); ptr_ = ptr; }
    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }
    T** put() { reset(); return &ptr_; }
    template<class U> Com<U> as() const {
        Com<U> result;
        if (ptr_) ptr_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(result.put()));
        return result;
    }
};
template<class I, class Signature> struct CallbackBase;
template<class I, class R, class... Args>
struct CallbackBase<I, R (STDMETHODCALLTYPE I::*)(Args...)> {
    template<class F> class Handler final : public I {
        std::atomic<ULONG> count_{1};
        F function_;
    public:
        explicit Handler(F function) : function_(std::move(function)) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
            if (!object) return E_POINTER;
            *object = nullptr;
            if (iid != __uuidof(IUnknown) && iid != __uuidof(I)) return E_NOINTERFACE;
            *object = static_cast<I*>(this);
            AddRef();
            return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++count_; }
        ULONG STDMETHODCALLTYPE Release() override {
            const auto count = --count_;
            if (!count) delete this;
            return count;
        }
        R STDMETHODCALLTYPE Invoke(Args... args) noexcept override {
            try { function_(args...); return S_OK; }
            catch (...) { return E_FAIL; }
        }
    };
};
template<class I, class F> Com<I> callback(F function) {
    using Handler = typename CallbackBase<I, decltype(&I::Invoke)>::template Handler<F>;
    Com<I> result;
    result.attach(new Handler(std::move(function)));
    return result;
}
inline std::wstring take(LPWSTR text) {
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(text, CoTaskMemFree);
    return text ? text : L"";
}
inline fs::path executable() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}
inline fs::path known_folder(REFKNOWNFOLDERID id) {
    LPWSTR data{};
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &data))) return {};
    return take(data);
}
inline std::wstring window_text(HWND win) {
    int count = GetWindowTextLengthW(win);
    std::wstring text(size_t(count) + 1, L'\0');
    text.resize(GetWindowTextW(win, text.data(), count + 1));
    return text;
}
inline std::vector<std::wstring> arguments() {
    int count{};
    auto data = CommandLineToArgvW(GetCommandLineW(), &count);
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> owned(data, LocalFree);
    if (!data || count < 2) return {};
    return {data + 1, data + count};
}
struct Module {
#if defined(STILL_STATIC_WEBVIEW2)
    auto load() const { return &CreateCoreWebView2EnvironmentWithOptions; }
#else
    HMODULE handle{};
    ~Module() { if (handle) FreeLibrary(handle); }
    using CreateEnvironment = HRESULT (STDAPICALLTYPE*)(PCWSTR, PCWSTR,
        ICoreWebView2EnvironmentOptions*, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
    CreateEnvironment load() {
        if (!handle) handle = LoadLibraryExW((executable().parent_path() / L"WebView2Loader.dll").c_str(),
            nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        return handle ? reinterpret_cast<CreateEnvironment>(
            GetProcAddress(handle, "CreateCoreWebView2EnvironmentWithOptions")) : nullptr;
    }
#endif
};

inline double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
} // namespace still
