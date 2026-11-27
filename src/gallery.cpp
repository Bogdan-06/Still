#include "design.hpp"
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

using namespace still::design;

namespace {
constexpr UINT_PTR hover_timer = 1;
enum Control { system_mode = 1, light_mode, dark_mode, backdrop, action, favorite, search,
    first_tab, second_tab, pinned_tab, loading_tab, bookmarks, history, last_control = history };
struct Hit { Box bounds; int id; };

struct Gallery {
    HWND window, field{};
    Painter paint;
    Hover hover;
    HFONT font{};
    HBRUSH edit_fill{};
    COLORREF edit_text{}, edit_back{};
    UINT dpi{96};
    int theme{system_mode}, keyboard{system_mode}, pressed{}, selected_tab{first_tab}, selected_row{};
    bool dark{}, mica{}, starred{}, enabled{true}, keyboard_input{}, motion{true}, contrast{};
    std::vector<Hit> hits;

    explicit Gallery(HWND window) : window(window), paint(window) { hits.reserve(last_control); }
    ~Gallery() {
        if (font) DeleteObject(font);
        if (edit_fill) DeleteObject(edit_fill);
    }
    static COLORREF color(Color c) { return RGB(BYTE(c.r * 255), BYTE(c.g * 255), BYTE(c.b * 255)); }
    void appearance() {
        dpi = GetDpiForWindow(window);
        dark = theme == dark_mode || (theme == system_mode && system_dark());
        contrast = high_contrast_enabled();
        motion = animations_enabled() && !contrast;
        window_material(window, dark, mica && !contrast);
        auto p = palette(dark, contrast);
        if (font) DeleteObject(font);
        if (edit_fill) DeleteObject(edit_fill);
        font = CreateFontW(-MulDiv(14, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
            L"Segoe UI Variable Text");
        edit_text = color(p.text);
        edit_back = color(p.control);
        edit_fill = CreateSolidBrush(edit_back);
        SendMessageW(field, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        const auto px = [&](int x) { return MulDiv(x, dpi, 96); };
        SetWindowPos(field, nullptr, px(72), px(347), px(278), px(20), SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(window, nullptr, FALSE);
    }
    void create() {
        field = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            0,0,0,0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(field, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"Search or enter an address"));
        SetWindowSubclass(field, [](HWND wnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR user) -> LRESULT {
            const auto instance = reinterpret_cast<Gallery*>(user);
            if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) InvalidateRect(instance->window, nullptr, FALSE);
            return DefSubclassProc(wnd, msg, wp, lp);
        }, 1, reinterpret_cast<DWORD_PTR>(this));
        appearance();
    }
    State state(int id, bool selected = false, bool available = true) const {
        return {available, selected, pressed == id && hover.command() == id, keyboard_input && keyboard == id,
            hover.value(id)};
    }
    void action_button(Box bounds, int id, std::wstring_view name, Icon icon, Surface surface, bool selected = false,
            bool available = true) {
        paint.button(bounds, name, icon, state(id, selected, available), surface);
        if (available) hits.push_back({bounds, id});
    }
    void tab(Box bounds, int id, std::wstring_view label, TabState background, bool pinned = false) {
        paint.tab(bounds, label, selected_tab == id ? TabState::selected : background, pinned, state(id));
        hits.push_back({bounds, id});
    }
    void row(Box bounds, int id, std::wstring_view label, Icon icon, bool available = true) {
        const auto& p = paint.colors();
        paint.row(bounds, state(id, id && selected_row == id, available));
        paint.icon(icon, rect(bounds.left + 8, bounds.top, 20, 32), available ? p.muted : p.disabled, 16);
        paint.text(label, rect(bounds.left + 36, bounds.top, bounds.right - bounds.left - 48, 32),
            Text::body, available ? p.text : p.disabled);
        if (available) hits.push_back({bounds, id});
    }
    void draw() {
        PAINTSTRUCT ps{};
        const auto dc = BeginPaint(window, &ps);
        auto p = palette(dark, contrast);
        if (paint.begin(dc, dpi, p)) {
            hits.clear();
            paint.text(L"Still Design System", rect(32,24,720,48), Text::display, p.text);
            action_button(rect(32,88,100,32), system_mode, L"System", Icon::system_theme, Surface::outlined, theme == system_mode);
            action_button(rect(140,88,88,32), light_mode, L"Light", Icon::horizontal, Surface::outlined, theme == light_mode);
            action_button(rect(236,88,88,32), dark_mode, L"Dark", Icon::horizontal, Surface::outlined, theme == dark_mode);
            action_button(rect(332,88,112,32), backdrop, L"Mica", Icon::horizontal, Surface::outlined, mica);
            paint.line(32, 136.5f, 800, 136.5f, p.border);

            paint.text(L"Buttons", rect(32,152,320,32), Text::title, p.text);
            action_button(rect(32,192,116,32), action, enabled ? L"Disable" : L"Enable", Icon::tab, Surface::accent);
            action_button(rect(156,192,172,32), favorite, L"Bookmark", starred ? Icon::star_filled : Icon::star,
                Surface::outlined, starred, enabled);
            struct Example { std::wstring_view name; State state; };
            const Example examples[]{{L"Default", {}}, {L"Hover", {.hover=1}}, {L"Pressed", {.pressed=true}},
                {L"Selected", {.selected=true}}, {L"Focused", {.focused=true}}, {L"Disabled", {.enabled=false}}};
            for (int i = 0; i < int(std::size(examples)); ++i) {
                const float x = 32 + float(i) * 116;
                paint.text(examples[i].name, rect(x,236,108,20), Text::caption, p.muted);
                paint.button(rect(x,260,32,32), Icon::star, examples[i].state, Surface::outlined);
                paint.button(rect(x+36,260,32,32), Icon::add, examples[i].state);
            }

            paint.text(L"Fields", rect(32,304,320,32), Text::title, p.text);
            const auto edit = rect(32,340,332,32);
            paint.field(edit, {.focused=GetFocus()==field});
            paint.icon(Icon::search, rect(40,340,24,32), p.muted, 16);
            hits.push_back({edit, search});
            paint.field(rect(380,340,208,32), {.enabled=false});
            paint.text(L"Disabled field", rect(392,340,184,32), Text::body, p.disabled);

            paint.text(L"Tab and list rows", rect(32,392,320,32), Text::title, p.text);
            paint.fill(rect(32,436,332,152), p.rail, surface_radius);
            paint.outline(rect(32,436,332,152), p.border, surface_radius);
            tab(rect(40,444,316,32), first_tab, L"First tab", TabState::idle);
            tab(rect(40,480,316,32), second_tab, L"Sleeping tab", TabState::sleeping);
            tab(rect(40,516,316,32), pinned_tab, L"Pinned tab", TabState::idle, true);
            tab(rect(40,552,316,32), loading_tab, L"Loading tab", TabState::loading);
            paint.fill(rect(380,436,416,152), p.chrome, surface_radius);
            paint.outline(rect(380,436,416,152), p.border, surface_radius);
            row(rect(388,444,400,32), bookmarks, L"Bookmarks", Icon::bookmarks);
            paint.line(396,480.5f,780,480.5f,p.border);
            row(rect(388,488,400,32), history, L"History", Icon::history);
            paint.line(396,524.5f,780,524.5f,p.border);
            row(rect(388,532,400,32), 0, L"Downloads", Icon::downloads, false);

            paint.text(L"Typography", rect(32,600,160,32), Text::title, p.text);
            paint.text(L"Display", rect(32,636,132,44), Text::display, p.text);
            paint.text(L"Title", rect(176,636,96,44), Text::title, p.text);
            paint.text(L"Body", rect(284,636,72,44), Text::body, p.text);
            paint.text(L"Caption", rect(368,636,88,44), Text::caption, p.muted);
            paint.end();
        }
        if (FAILED(paint.status())) {
            wchar_t failure[96]{};
            swprintf_s(failure, L"Still Design System - drawing error %08lX", static_cast<unsigned long>(paint.status()));
            SetWindowTextW(window, failure);
        }
        EndPaint(window, &ps);
    }
    int hit(int x, int y) const {
        for (const auto& item : hits)
            if (contains(item.bounds, float(x) * 96 / dpi, float(y) * 96 / dpi)) return item.id;
        return 0;
    }
    void move(int to) {
        if (!hover.set(to, motion)) return;
        if (motion) SetTimer(window, hover_timer, 16, nullptr);
        InvalidateRect(window, nullptr, FALSE);
    }
    void activate(int id) {
        if (id >= system_mode && id <= dark_mode) theme = id;
        else if (id == backdrop) mica = !mica;
        else if (id == action) enabled = !enabled;
        else if (id == favorite && enabled) starred = !starred;
        else if (id == search) SetFocus(field);
        else if (id >= first_tab && id <= loading_tab) selected_tab = id;
        else if (id == bookmarks || id == history) selected_row = id;
        if (id && id <= backdrop) appearance();
        InvalidateRect(window, nullptr, FALSE);
    }
    void key(WPARAM key, bool backwards) {
        keyboard_input = true;
        if (key == VK_TAB) {
            keyboard = (keyboard - 1 + (backwards ? last_control - 1 : 1)) % last_control + 1;
            if (keyboard == favorite && !enabled) keyboard += backwards ? -1 : 1;
            SetFocus(keyboard == search ? field : window);
        } else if (key == VK_SPACE || key == VK_RETURN) activate(keyboard);
        InvalidateRect(window, nullptr, FALSE);
    }
};

LRESULT CALLBACK route(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* gallery = reinterpret_cast<Gallery*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        gallery = new Gallery(hwnd);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(gallery));
    }
    if (!gallery) return DefWindowProcW(hwnd, message, wp, lp);
    switch (message) {
    case WM_CREATE: gallery->create(); return 0;
    case WM_PAINT: gallery->draw(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: gallery->appearance(); return 0;
    case WM_DPICHANGED: {
        const auto& bounds = *reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, bounds.left, bounds.top, bounds.right-bounds.left, bounds.bottom-bounds.top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        gallery->appearance();
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, gallery->edit_text);
        SetBkColor(dc, gallery->edit_back);
        return reinterpret_cast<LRESULT>(gallery->edit_fill);
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        gallery->move(gallery->hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
        return 0;
    }
    case WM_MOUSELEAVE: gallery->move(0); return 0;
    case WM_LBUTTONDOWN:
        gallery->keyboard_input = false;
        gallery->pressed = gallery->hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const int pressed = std::exchange(gallery->pressed, 0);
        ReleaseCapture();
        if (pressed == gallery->hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) gallery->activate(pressed);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED: gallery->pressed = 0; InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_TIMER:
        if (wp == hover_timer) {
            if (!gallery->hover.running()) KillTimer(hwnd, hover_timer);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete gallery;
        break;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = route;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = L"StillGallery";
    if (!RegisterClassW(&cls)) return 1;
    const auto dpi = GetDpiForSystem();
    HWND hwnd = CreateWindowW(cls.lpszClassName, L"Still Design System", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(860, dpi, 96), MulDiv(744, dpi, 96), nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, show);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_TAB || (msg.hwnd == hwnd &&
            (msg.wParam == VK_SPACE || msg.wParam == VK_RETURN)))) {
            const auto gallery = reinterpret_cast<Gallery*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            gallery->key(msg.wParam, GetKeyState(VK_SHIFT) < 0);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return int(msg.wParam);
}
