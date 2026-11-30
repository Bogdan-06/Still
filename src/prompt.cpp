#include "prompt.hpp"
#include "browser.hpp"
#include "chrome.hpp"
#include <knownfolders.h>

#include <algorithm>
#include <cmath>
#include <windowsx.h>

namespace still {
namespace {
using namespace design;
constexpr float row_height_dip = 32, field_height = 62, outer_margin = 15;
constexpr wchar_t prompt_class[] = L"StillInlinePrompt";
constexpr wchar_t shade_class[] = L"StillPromptBackdrop";
COLORREF rgb(Color c) { return RGB(BYTE(c.r * 255), BYTE(c.g * 255), BYTE(c.b * 255)); }
}

InlinePrompt::~InlinePrompt() {
    if (IsWindow(card_)) DestroyWindow(card_);
    if (IsWindow(shade_)) DestroyWindow(shade_);
    if (font_) DeleteObject(font_);
    if (field_brush_) DeleteObject(field_brush_);
    if (paper_brush_) DeleteObject(paper_brush_);
}

LRESULT CALLBACK InlinePrompt::route(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<InlinePrompt*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<InlinePrompt*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self) {
        try { return self->message(hwnd, message, wp, lp); }
        catch (...) { self->cancel(); }
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

bool InlinePrompt::create() {
    if (card_ && shade_) return true;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW window{};
    window.hInstance = instance;
    window.lpfnWndProc = route;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.lpszClassName = shade_class;
    window.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&window);
    window.lpszClassName = prompt_class;
    window.hbrBackground = nullptr;
    RegisterClassW(&window);
    shade_ = CreateWindowExW(WS_EX_LAYERED, shade_class, nullptr, WS_CHILD | WS_CLIPSIBLINGS,
        0, 0, 0, 0, owner_, nullptr, instance, this);
    card_ = CreateWindowExW(WS_EX_CONTROLPARENT, prompt_class, nullptr, WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0, 0, 0, 0, owner_, nullptr, instance, this);
    if (!card_ || !shade_) {
        if (card_) DestroyWindow(std::exchange(card_, nullptr));
        if (shade_) DestroyWindow(std::exchange(shade_, nullptr));
        return false;
    }
    painter_ = std::make_unique<Painter>(card_);
    return true;
}

void InlinePrompt::build_fields() {
    const auto instance = GetModuleHandleW(nullptr);
    if (!spec_.detail.empty()) {
        std::wstring text;
        for (wchar_t ch : spec_.detail) {
            if (ch == L'\n' && (text.empty() || text.back() != L'\r')) text += L'\r';
            text += ch;
        }
        detail_ = CreateWindowExW(0, L"EDIT", text.c_str(),
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, 0, 0, card_, reinterpret_cast<HMENU>(90), instance, nullptr);
    }
    for (size_t i = 0; i < spec_.fields.size(); ++i) {
        const auto& field = spec_.fields[i];
        const DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | (field.secret ? ES_PASSWORD : 0);
        const auto edit = CreateWindowExW(0, L"EDIT", field.value.c_str(), style, 0, 0, 0, 0, card_,
            reinterpret_cast<HMENU>(UINT_PTR(100 + i)), instance, nullptr);
        SendMessageW(edit, EM_SETLIMITTEXT, WPARAM(field.limit), 0);
        edits_.push_back(edit);
    }
}

int InlinePrompt::px(float value) const { return int(std::round(value * dpi_ / 96.f)); }

void InlinePrompt::layout(bool dark) {
    if (!active_ || !card_) return;
    dark_ = dark;
    const auto window_dpi = GetDpiForWindow(owner_);
    dpi_ = window_dpi ? window_dpi : 96;
    const auto p = palette(dark_, high_contrast_enabled());
    if (design_dpi_ != dpi_ || !font_) {
        design_dpi_ = dpi_;
        if (font_) DeleteObject(font_);
        font_ = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Variable Text");
    }
    if (field_brush_) DeleteObject(field_brush_);
    if (paper_brush_) DeleteObject(paper_brush_);
    field_brush_ = CreateSolidBrush(rgb(p.control));
    paper_brush_ = CreateSolidBrush(rgb(p.chrome));

    RECT client{};
    GetClientRect(owner_, &client);
    if (IsRectEmpty(&client)) return;
    const float wide = float(client.right) * 96 / dpi_, tall = float(client.bottom) * 96 / dpi_;
    const bool menu = spec_.anchor.has_value();
    width_ = std::max(120.f, std::min(wide - 2 * outer_margin, menu ? 326.f : 532.f));
    padding_ = menu ? 7.f : 22.f;
    top_ = padding_ + (spec_.title.empty() ? 0.f : menu ? 32.f : 43.f);
    body_height_ = 0;
    if (detail_) {
        const auto dc = GetDC(card_);
        const auto old = SelectObject(dc, font_);
        RECT measured{0, 0, px(width_ - 2 * padding_ - 24), 0};
        DrawTextW(dc, spec_.detail.c_str(), -1, &measured, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(dc, old);
        ReleaseDC(card_, dc);
        body_height_ = std::clamp(float(measured.bottom) * 96 / dpi_ + 9.f, 27.f,
            spec_.fields.size() > 1 ? 92.f : spec_.items.empty() ? 175.f : 70.f);
    }
    items_top_ = top_ + body_height_ + float(edits_.size()) * field_height;
    const float footer_height = spec_.buttons.empty() ? 0.f : 44.f;
    const float error_height = spec_.validate ? 22.f : 0.f;
    const float fixed = items_top_ + padding_ + footer_height + error_height;
    visible_rows_ = std::min(int(spec_.items.size()),
        std::max(1, int((tall - 2 * outer_margin - fixed) / row_height_dip)));
    scroll_ = std::clamp(scroll_, 0, int(spec_.items.size()) - visible_rows_);
    footer_ = items_top_ + float(visible_rows_) * row_height_dip + error_height;
    height_ = std::min(tall, fixed + float(visible_rows_) * row_height_dip);

    float x = (wide - width_) / 2, y = (tall - height_) / 2;
    if (spec_.anchor) {
        POINT point = *spec_.anchor;
        ScreenToClient(owner_, &point);
        const auto ax = float(point.x) * 96 / dpi_, ay = float(point.y) * 96 / dpi_;
        x = std::clamp(ax, 0.f, std::max(0.f, wide - width_ - 7));
        y = std::clamp(ay + (ay + height_ + 7 > tall ? -height_ - 4 : 4), 0.f, std::max(0.f, tall - height_ - 7));
    }
    SetLayeredWindowAttributes(shade_, 0, menu ? 1 : 108, LWA_ALPHA);
    SetWindowPos(shade_, HWND_TOP, 0, 0, client.right, client.bottom, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetWindowPos(card_, HWND_TOP, px(x), px(y), px(width_), px(height_), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    const int radius = px(menu ? 14.f : 22.f);
    if (auto region = CreateRoundRectRgn(0, 0, px(width_) + 1, px(height_) + 1, radius, radius))
        if (!SetWindowRgn(card_, region, TRUE)) DeleteObject(region);

    if (detail_) {
        SendMessageW(detail_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SetWindowPos(detail_, nullptr, px(padding_), px(top_), px(width_ - 2 * padding_),
            px(body_height_ - 6), SWP_NOACTIVATE | SWP_NOZORDER);
    }
    for (size_t i = 0; i < edits_.size(); ++i) {
        const float y_field = top_ + body_height_ + float(i) * field_height;
        SendMessageW(edits_[i], WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SetWindowPos(edits_[i], nullptr, px(padding_ + 10), px(y_field + 31), px(width_ - 2 * padding_ - 20),
            px(21), SWP_NOACTIVATE | SWP_NOZORDER);
    }
    InvalidateRect(card_, nullptr, FALSE);
}
void InlinePrompt::draw() {
    PAINTSTRUCT ps{};
    const auto dc = BeginPaint(card_, &ps);
    const auto p = palette(dark_, high_contrast_enabled());
    hits_.clear();
    if (!painter_->begin(dc, dpi_, p)) {
        FillRect(dc, &ps.rcPaint, paper_brush_);
        EndPaint(card_, &ps);
        return;
    }
    const auto radius = spec_.anchor ? 7.f : 11.f;
    painter_->fill(rect(0, 0, width_, height_), p.chrome);
    painter_->outline(rect(.5f, .5f, width_ - 1, height_ - 1), p.border, radius);
    if (!spec_.title.empty())
        painter_->text(spec_.title, rect(padding_, padding_ - 2, width_ - 2 * padding_, spec_.anchor ? 31.f : 34.f),
            spec_.anchor ? Text::body_strong : Text::title, p.text);
    for (size_t i = 0; i < spec_.fields.size(); ++i) {
        const float y = top_ + body_height_ + float(i) * field_height;
        painter_->text(spec_.fields[i].label, rect(padding_, y, width_ - 2 * padding_, 22), Text::label, p.muted);
        painter_->field(rect(padding_, y + 24, width_ - 2 * padding_, 34), {.focused = GetFocus() == edits_[i]});
    }
    for (int offset = 0; offset < visible_rows_; ++offset) {
        const size_t index = size_t(scroll_ + offset);
        const auto& item = spec_.items[index];
        const float y = items_top_ + row_height_dip * offset;
        const auto bounds = rect(padding_, y, width_ - 2 * padding_ - (visible_rows_ < int(spec_.items.size()) ? 6.f : 0.f), row_height_dip);
        if (!item.action && item.label.empty()) {
            painter_->line(bounds.left + 8, y + 15.5f, bounds.right - 8, y + 15.5f, p.border);
            continue;
        }
        const Target target{Kind::item, index};
        painter_->row(bounds, {.enabled = item.enabled, .pressed = pressed_ == target,
            .focused = focus_ == target, .hover = hover_ == target ? 1.f : 0.f});
        if (item.checked) painter_->icon(Icon::check, rect(bounds.left + 5, y, 20, 32), p.accent, 14);
        const float text_left = bounds.left + 29;
        const float hint_width = item.hint.empty() ? 0.f : std::min(104.f, 8.f + float(item.hint.size()) * 6.f);
        painter_->text(item.label, rect(text_left, y, bounds.right - text_left - hint_width - 8, 32),
            Text::body, item.enabled ? p.text : p.disabled);
        if (hint_width) painter_->text(item.hint, rect(bounds.right - hint_width, y, hint_width - 4, 32),
            Text::caption, p.muted);
        if (item.enabled) hits_.push_back({bounds, target});
    }
    if (visible_rows_ < int(spec_.items.size()) && visible_rows_ > 0) {
        const float track = float(visible_rows_) * row_height_dip - 6;
        const float thumb = std::max(12.f, track * visible_rows_ / float(spec_.items.size()));
        const float offset = (track - thumb) * scroll_ / float(int(spec_.items.size()) - visible_rows_);
        painter_->fill(rect(width_ - padding_ - 3, items_top_ + 3 + offset, 3, thumb), p.border, 1.5f);
    }
    if (!error_.empty())
        painter_->text(error_, rect(padding_, footer_ - 22, width_ - 2 * padding_, 22),
            Text::caption, p.accent);
    float right = width_ - padding_;
    for (size_t i = spec_.buttons.size(); i > 0; --i) {
        const auto& item = spec_.buttons[i - 1];
        const Target target{Kind::button, i - 1};
        const float width = std::max(78.f, 28.f + float(item.label.size()) * 7.f);
        const auto b = rect(right - width, footer_ + 7, width, 34);
        painter_->button(b, item.label, Icon::count, {.enabled = item.enabled, .pressed = pressed_ == target,
            .focused = focus_ == target, .hover = hover_ == target ? 1.f : 0.f},
            item.action == spec_.primary ? Surface::accent : Surface::outlined);
        if (item.enabled) hits_.push_back({b, target});
        right -= width + 8;
    }
    painter_->end();
    EndPaint(card_, &ps);
}

bool InlinePrompt::enabled(Target target) const {
    if (target.kind == Kind::item) return target.index < spec_.items.size() && spec_.items[target.index].action
        && spec_.items[target.index].enabled;
    if (target.kind == Kind::button) return target.index < spec_.buttons.size() && spec_.buttons[target.index].enabled;
    if (target.kind == Kind::detail) return detail_ != nullptr;
    return target.index < edits_.size() && edits_[target.index];
}
void InlinePrompt::scroll(int amount) {
    scroll_ = std::clamp(scroll_ + amount, 0, int(spec_.items.size()) - visible_rows_);
    InvalidateRect(card_, nullptr, FALSE);
}
void InlinePrompt::focus(Target target) {
    focus_ = target;
    if (target.kind == Kind::field) SetFocus(edits_[target.index]);
    else if (target.kind == Kind::detail) SetFocus(detail_);
    else {
        SetFocus(card_);
        if (target.kind == Kind::item) {
            const int index = int(target.index);
            if (index < scroll_) scroll(index - scroll_);
            if (index >= scroll_ + visible_rows_) scroll(index - scroll_ - visible_rows_ + 1);
        }
    }
    InvalidateRect(card_, nullptr, FALSE);
}
void InlinePrompt::step(int direction, bool items_only) {
    std::vector<Target> choices;
    const auto add = [&](Target target) { if (enabled(target)) choices.push_back(target); };
    if (!items_only) {
        add({Kind::detail, 0});
        for (size_t i = 0; i < edits_.size(); ++i) add({Kind::field, i});
    }
    for (size_t i = 0; i < spec_.items.size(); ++i) add({Kind::item, i});
    if (!items_only)
        for (size_t i = 0; i < spec_.buttons.size(); ++i) add({Kind::button, i});
    if (choices.empty()) return;
    const auto selected = focus_ ? std::find(choices.begin(), choices.end(), *focus_) : choices.end();
    const auto count = int(choices.size());
    const int index = selected == choices.end() ? (direction < 0 ? count - 1 : 0)
        : (int(selected - choices.begin()) + direction + count) % count;
    focus(choices[size_t(index)]);
}
std::optional<InlinePrompt::Target> InlinePrompt::hit(int x, int y) const {
    for (const auto& item : hits_)
        if (contains(item.box, float(x) * 96 / dpi_, float(y) * 96 / dpi_)) return item.target;
    return {};
}
void InlinePrompt::choose(Target target) {
    if (!enabled(target)) return;
    if (target.kind == Kind::item) finish(spec_.items[target.index].action);
    else if (target.kind == Kind::button) finish(spec_.buttons[target.index].action);
}

bool InlinePrompt::key(const MSG& msg) {
    if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN) {
        if (msg.message == WM_MOUSEWHEEL && detail_ && msg.hwnd == detail_) {
            SendMessageW(detail_, EM_LINESCROLL, 0, GET_WHEEL_DELTA_WPARAM(msg.wParam) > 0 ? -3 : 3);
            return true;
        }
        if (msg.message == WM_MOUSEWHEEL && !spec_.items.empty()) {
            scroll(GET_WHEEL_DELTA_WPARAM(msg.wParam) > 0 ? -3 : 3);
            return true;
        }
        return false;
    }
    if (msg.wParam == VK_ESCAPE) { cancel(); return true; }
    if (msg.wParam == VK_TAB) { step(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return true; }
    if (msg.wParam == VK_RETURN) {
        if (focus_ && (focus_->kind == Kind::item || focus_->kind == Kind::button)) choose(*focus_);
        else if (!spec_.buttons.empty()) finish(spec_.enter);
        else if (!spec_.items.empty()) step(1, true);
        return true;
    }
    const bool typing = GetFocus() == detail_ || std::find(edits_.begin(), edits_.end(), GetFocus()) != edits_.end();
    if (!typing && !spec_.items.empty() && (msg.wParam == VK_UP || msg.wParam == VK_DOWN)) {
        step(msg.wParam == VK_UP ? -1 : 1, true);
        return true;
    }
    if (!typing && msg.wParam == VK_SPACE && focus_) { choose(*focus_); return true; }
    return false;
}

void InlinePrompt::finish(int action) {
    if (!active_) return;
    if (action) {
        auto values = std::vector<std::wstring>{};
        values.reserve(edits_.size());
        for (auto edit : edits_) values.push_back(window_text(edit));
        if (spec_.validate && action == spec_.primary) {
            error_ = spec_.validate(values);
            if (!error_.empty()) {
                InvalidateRect(card_, nullptr, FALSE);
                return;
            }
        }
        result_ = {action, std::move(values)};
    }
    active_ = false;
    ShowWindow(card_, SW_HIDE);
    ShowWindow(shade_, SW_HIDE);
}

LRESULT InlinePrompt::message(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (hwnd == shade_ && (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN)) {
        cancel();
        return 0;
    }
    if (hwnd != card_) return DefWindowProcW(hwnd, message, wp, lp);
    switch (message) {
    case WM_PAINT: draw(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: {
        auto dc = reinterpret_cast<HDC>(wp);
        const auto p = palette(dark_, high_contrast_enabled());
        const bool details = reinterpret_cast<HWND>(lp) == detail_;
        SetTextColor(dc, rgb(details ? p.muted : p.text));
        SetBkColor(dc, rgb(details ? p.chrome : p.control));
        return reinterpret_cast<LRESULT>(details ? paper_brush_ : field_brush_);
    }
    case WM_COMMAND:
        if (HIWORD(wp) == EN_SETFOCUS) {
            if (LOWORD(wp) == 90) focus_ = Target{Kind::detail, 0};
            else if (LOWORD(wp) >= 100) focus_ = Target{Kind::field, size_t(LOWORD(wp) - 100)};
            InvalidateRect(card_, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE: {
        const auto target = hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (hover_ != target) { hover_ = target; InvalidateRect(card_, nullptr, FALSE); }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, card_, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE: hover_.reset(); InvalidateRect(card_, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN:
        pressed_ = hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (pressed_) SetCapture(card_);
        InvalidateRect(card_, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const auto pressed = std::exchange(pressed_, {});
        if (GetCapture() == card_) ReleaseCapture();
        if (pressed && pressed == hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) choose(*pressed);
        else InvalidateRect(card_, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED: pressed_.reset(); return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

PromptResult InlinePrompt::run(PromptSpec spec, bool dark) {
    if (active_ || !create()) return {};
    spec_ = std::move(spec);
    SetWindowTextW(card_, spec_.title.c_str());
    result_ = {};
    error_.clear();
    focus_.reset();
    hover_.reset();
    pressed_.reset();
    scroll_ = 0;
    previous_focus_ = GetFocus();
    build_fields();
    active_ = true;
    layout(dark);
    SetFocus(card_);
    if (!edits_.empty()) {
        const auto index = std::min(spec_.initial_field, edits_.size() - 1);
        focus({Kind::field, index});
        SendMessageW(edits_[index], EM_SETSEL, 0, -1);
    } else if (spec_.anchor) {
        if (GetKeyState(VK_MENU) < 0) step(1, true);
    } else {
        const auto button = std::find_if(spec_.buttons.begin(), spec_.buttons.end(),
            [&](const PromptChoice& choice) { return choice.action == spec_.enter; });
        if (button != spec_.buttons.end()) focus({Kind::button, size_t(button - spec_.buttons.begin())});
    }

    MSG msg{};
    while (active_) {
        const auto queued = GetMessageW(&msg, nullptr, 0, 0);
        if (queued <= 0) {
            cancel();
            if (queued == 0) PostQuitMessage(int(msg.wParam));
            break;
        }
        if (key(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    for (size_t i = 0; i < edits_.size(); ++i) {
        if (spec_.fields[i].secret) SetWindowTextW(edits_[i], L"");
        DestroyWindow(edits_[i]);
    }
    edits_.clear();
    if (detail_) DestroyWindow(std::exchange(detail_, nullptr));
    spec_ = {};
    if (IsWindow(owner_))
        SetFocus(IsWindowVisible(previous_focus_) && IsChild(owner_, previous_focus_) ? previous_focus_ : owner_);
    return std::move(result_);
}

bool Browser::prompt_open() const { return prompt_ && prompt_->active(); }

PromptResult Browser::ask(PromptSpec spec) {
    if (closing_ || !prompt_ || prompt_open()) return {};
    chrome_->clear_focus();
    chrome_->leave();
    return prompt_->run(std::move(spec), dark_);
}

bool Browser::confirm(std::wstring title, std::wstring detail, std::wstring accept) {
    PromptSpec spec;
    spec.title = std::move(title);
    spec.detail = std::move(detail);
    spec.buttons = {{IDCANCEL, L"Cancel"}, {IDYES, std::move(accept)}};
    spec.primary = IDYES;
    spec.enter = IDCANCEL;
    return ask(std::move(spec)).action == IDYES;
}

void Browser::inform(std::wstring title, std::wstring detail) {
    PromptSpec spec;
    spec.title = std::move(title);
    spec.detail = std::move(detail);
    spec.buttons = {{IDOK, L"OK"}};
    spec.primary = spec.enter = IDOK;
    ask(std::move(spec));
}

std::optional<std::wstring> Browser::edit_value(std::wstring title, std::wstring detail, std::wstring value, int limit) {
    PromptSpec spec;
    spec.title = std::move(title);
    spec.detail = std::move(detail);
    spec.fields.push_back({L"Value", std::move(value), limit});
    spec.buttons = {{IDCANCEL, L"Cancel"}, {IDOK, L"Save"}};
    spec.primary = spec.enter = IDOK;
    auto reply = ask(std::move(spec));
    if (reply.action != IDOK) return {};
    return std::move(reply.values.front());
}

std::optional<int> Browser::edit_number(std::wstring title, std::wstring detail, int initial, int maximum) {
    PromptSpec spec;
    spec.title = std::move(title);
    spec.detail = std::move(detail);
    spec.fields.push_back({L"Value", std::to_wstring(initial), 7});
    spec.buttons = {{IDCANCEL, L"Cancel"}, {IDOK, L"Save"}};
    spec.primary = spec.enter = IDOK;
    spec.validate = [maximum](const auto& fields) -> std::wstring {
        const auto& text = fields.front();
        if (!text.empty() && std::all_of(text.begin(), text.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })
            && std::stoi(text) <= maximum) return {};
        return L"Enter a whole number from 0 to " + std::to_wstring(maximum) + L".";
    };
    const auto reply = ask(std::move(spec));
    return reply.action == IDOK ? std::optional(std::stoi(reply.values.front())) : std::nullopt;
}

std::optional<fs::path> Browser::pick_local_path(bool folder) {
    auto location = known_folder(folder ? FOLDERID_Desktop : FOLDERID_Downloads);
    std::error_code error;
    if (location.empty()) location = fs::current_path(error);
    std::wstring input = location.wstring(), failure;
    const auto is_folder = [](const fs::path& path) {
        std::error_code error;
        return fs::is_directory(path, error);
    };
    const auto is_csv = [](const fs::path& path) {
        std::error_code error;
        return _wcsicmp(path.extension().c_str(), L".csv") == 0 && fs::is_regular_file(path, error);
    };

    while (!closing_) {
        PromptSpec spec;
        spec.title = folder ? L"Choose an extension folder" : L"Import Firefox passwords";
        spec.detail = failure.empty() ? (folder ? L"Choose the folder containing manifest.json." :
            L"Choose the CSV file exported from Firefox.") : failure;
        spec.fields.push_back({folder ? L"Folder path" : L"CSV path or folder", input});
        spec.buttons = {{IDCANCEL, L"Cancel"}, {IDOK, folder ? L"Use folder" : L"Open"}};
        spec.primary = spec.enter = IDOK;

        std::vector<fs::path> paths;
        const auto add = [&](fs::path path, std::wstring name, std::wstring hint) {
            spec.items.push_back({100 + int(paths.size()), std::move(name), std::move(hint)});
            paths.push_back(std::move(path));
        };
        const auto parent = location.parent_path();
        if (!parent.empty() && parent != location) add(parent, L"Parent folder", L"Up");
        for (const auto& [id, name] : std::array<std::pair<const KNOWNFOLDERID*, const wchar_t*>, 3>{{
            {&FOLDERID_Desktop, L"Desktop"}, {&FOLDERID_Downloads, L"Downloads"}, {&FOLDERID_Documents, L"Documents"}
        }}) {
            auto path = known_folder(*id);
            if (!path.empty() && path != location) add(std::move(path), name, L"Location");
        }
        if (location == location.root_path()) {
            const DWORD drives = GetLogicalDrives();
            for (unsigned i = 0; i < 26; ++i) if (drives & (1ul << i)) {
                std::wstring drive{wchar_t(L'A' + i), L':', L'\\'};
                if (location != fs::path(drive)) add(fs::path(drive), drive, L"Drive");
            }
        }

        error.clear();
        std::vector<std::pair<fs::path, bool>> entries;
        for (fs::directory_iterator it(location, fs::directory_options::skip_permission_denied, error), end;
             !error && it != end && entries.size() < 4096; it.increment(error)) {
            const auto& path = it->path();
            if (is_folder(path)) entries.emplace_back(path, true);
            else if (!folder && is_csv(path)) entries.emplace_back(path, false);
        }
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) return a.second;
            return _wcsicmp(a.first.filename().c_str(), b.first.filename().c_str()) < 0;
        });
        for (auto& [path, directory] : entries) {
            auto name = path.filename().wstring();
            add(std::move(path), std::move(name), directory ? L"Folder" : L"CSV");
        }

        auto response = ask(std::move(spec));
        if (!response.action || response.action == IDCANCEL) return {};
        fs::path selection;
        if (response.action >= 100 && size_t(response.action - 100) < paths.size())
            selection = std::move(paths[size_t(response.action - 100)]);
        else if (response.action == IDOK) {
            auto value = std::move(response.values.front());
            const auto first = value.find_first_not_of(L" \t");
            if (first != std::wstring::npos) {
                value = value.substr(first, value.find_last_not_of(L" \t") - first + 1);
                if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
                    value = value.substr(1, value.size() - 2);
                if (!value.empty()) {
                    selection = value;
                    if (selection.is_relative()) selection = location / selection;
                    selection = selection.lexically_normal();
                }
            }
        }
        failure.clear();
        if (is_folder(selection)) {
            if (folder && response.action == IDOK) {
                if (fs::is_regular_file(selection / L"manifest.json", error)) return selection;
                failure = L"This folder needs a manifest.json file. Choose the extension’s folder.";
            }
            location = std::move(selection);
            input = location.wstring();
        } else if (!folder && is_csv(selection)) return selection;
        else {
            failure = folder ? L"Enter the path to an extension folder." : L"Enter the path to a Firefox CSV file.";
            if (!selection.empty()) input = selection.wstring();
        }
    }
    return {};
}
}
