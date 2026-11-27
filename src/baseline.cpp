#include "native.hpp"
#include <knownfolders.h>
#include <fstream>

using namespace still;
namespace {
struct Baseline {
    Module loader;
    Com<ICoreWebView2Environment> environment;
    Com<ICoreWebView2Controller> controller;
    Com<ICoreWebView2> view;
    HWND window{}, address{};
    WNDPROC edit_proc{};
    fs::path profile = known_folder(FOLDERID_LocalAppData) / L"StillBaseline" / L"wv";
    fs::path metrics;
    Clock::time_point start = Clock::now();
    std::wstring url = L"about:blank";
    double visible{}, ready{};
    bool closing{};

    void layout() {
        RECT bounds{};
        GetClientRect(window, &bounds);
        const int address_height = MulDiv(30, GetDpiForWindow(window), 96);
        MoveWindow(address, 0, 0, bounds.right, address_height, TRUE);
        bounds.top = address_height;
        if (controller) controller->put_Bounds(bounds);
    }
    void initialize() {
        auto create = loader.load();
        if (!create) { SetWindowTextW(window, L"WebView2 loader unavailable"); return; }
        auto on_environment = callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT hr, ICoreWebView2Environment* value) {
                if (closing) return;
                if (FAILED(hr) || !value) { SetWindowTextW(window, L"WebView2 unavailable"); return; }
                environment = Com(value);
                auto on_controller = callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this](HRESULT result, ICoreWebView2Controller* instance) {
                        if (closing) { if (instance) instance->Close(); return; }
                        if (FAILED(result) || !instance) return;
                        controller = Com(instance);
                        controller->get_CoreWebView2(view.put());
                        if (!view) return;
                        layout();
                        controller->put_IsVisible(TRUE);
                        ready = elapsed_ms(start);
                        SetPropW(window, L"Still.Ready", reinterpret_cast<HANDLE>(1));
                        view->Navigate(url.c_str());
                    });
                environment->CreateCoreWebView2Controller(window, on_controller.get());
            });
        create(nullptr, profile.c_str(), nullptr, on_environment.get());
    }
};
Baseline* app{};
LRESULT CALLBACK edit_proc(HWND win, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_GETDLGCODE) return DLGC_WANTALLKEYS;
    if (msg == WM_CHAR && wp == L'\r') {
        if (app->view) app->view->Navigate(window_text(win).c_str());
        return 0;
    }
    return CallWindowProcW(app->edit_proc, win, msg, wp, lp);
}
LRESULT CALLBACK window_proc(HWND win, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        app->window = win;
        app->address = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", app->url.c_str(),
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, win, nullptr, nullptr, nullptr);
        app->edit_proc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(app->address, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(edit_proc)));
        return 0;
    case WM_SIZE: app->layout(); return 0;
    case WM_APP: app->initialize(); return 0;
    case WM_DESTROY:
        app->closing = true;
        if (app->controller) app->controller->Close();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(win, msg, wp, lp);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    Baseline baseline;
    app = &baseline;
    const auto args = arguments();
    for (size_t i = 0; i < args.size(); ++i) {
        if (i + 1 < args.size() && args[i] == L"--profile") baseline.profile = fs::path(args[++i]) / L"wv";
        else if (i + 1 < args.size() && args[i] == L"--metrics") baseline.metrics = args[++i];
        else baseline.url = args[i];
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = window_proc;
    cls.lpszClassName = L"StillBaseline";
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassW(&cls);
    HWND win = CreateWindowW(cls.lpszClassName, L"Still baseline", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1100, 760, nullptr, nullptr, instance, nullptr);
    if (win) {
        ShowWindow(win, show);
        UpdateWindow(win);
        baseline.visible = elapsed_ms(baseline.start);
        PostMessageW(win, WM_APP, 0, 0);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (!baseline.metrics.empty()) {
        std::ofstream(baseline.metrics) << "{\"app_visible_ms\":" << baseline.visible
            << ",\"app_ready_ms\":" << baseline.ready << "}\n";
    }
    baseline.view.reset();
    baseline.controller.reset();
    baseline.environment.reset();
    CoUninitialize();
    return win ? 0 : 1;
}
