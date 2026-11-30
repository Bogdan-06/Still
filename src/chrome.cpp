#include "chrome.hpp"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace still {
namespace {
using namespace design;
constexpr float toolbar_height = 48, horizontal_height = 40, find_height = 40, rail_width = 224;
constexpr float compact_width = 800, tab_stride = 36, panel_stride = 52;
constexpr auto address_cue = L"Search or enter an address";
constexpr auto find_cue = L"Find in page";
COLORREF rgb(Color c) { return RGB(BYTE(c.r * 255), BYTE(c.g * 255), BYTE(c.b * 255)); }
}

Chrome::Chrome(HWND window, HWND address, HWND find_edit)
    : window_(window), address_(address), find_edit_(find_edit), painter_(window) {
    hits_.reserve(48);
    SendMessageW(address_, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(address_cue));
    SendMessageW(find_edit_, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(find_cue));
}
Chrome::~Chrome() {
    if (edit_font_) DeleteObject(edit_font_);
    if (edit_background_) DeleteObject(edit_background_);
}
void Chrome::dpi(UINT value) {
    if (dpi_ == value && edit_font_) return;
    dpi_ = value ? value : 96;
    if (edit_font_) DeleteObject(edit_font_);
    edit_font_ = CreateFontW(-MulDiv(14, dpi_, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
        L"Segoe UI Variable Text");
    SendMessageW(address_, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
    SendMessageW(find_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
}
void Chrome::edit_style(bool dark) {
    contrast_ = high_contrast_enabled();
    motion_ = animations_enabled() && !contrast_;
    const auto p = palette(dark, contrast_);
    const auto text = rgb(p.text), fill = rgb(p.control), cue = rgb(p.muted);
    if (edit_background_ && text == edit_text_ && fill == edit_fill_ && cue == edit_cue_) return;
    edit_text_ = text;
    edit_fill_ = fill;
    edit_cue_ = cue;
    if (edit_background_) DeleteObject(edit_background_);
    edit_background_ = CreateSolidBrush(edit_fill_);
    InvalidateRect(address_, nullptr, TRUE);
    InvalidateRect(find_edit_, nullptr, TRUE);
}
LRESULT Chrome::edit_color(HDC dc) {
    SetTextColor(dc, edit_text_);
    SetBkColor(dc, edit_fill_);
    return reinterpret_cast<LRESULT>(edit_background_);
}
bool Chrome::paint_edit_cue(HWND edit) {
    if (!edit_background_ || GetFocus() == edit || GetWindowTextLengthW(edit)) return false;
    PAINTSTRUCT paint{};
    auto dc = BeginPaint(edit, &paint);
    FillRect(dc, &paint.rcPaint, edit_background_);
    const auto old_font = SelectObject(dc, edit_font_);
    SetTextColor(dc, edit_cue_);
    SetBkMode(dc, TRANSPARENT);
    RECT text{};
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
    RECT client{};
    GetClientRect(edit, &client);
    text.top = client.top;
    text.bottom = client.bottom;
    DrawTextW(dc, edit == address_ ? address_cue : find_cue, -1, &text,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (old_font) SelectObject(dc, old_font);
    EndPaint(edit, &paint);
    return true;
}
Chrome::Box Chrome::address_box() const { return rect(152, nav_top_ + sm, width_ - 292, control_height); }
Chrome::Box Chrome::find_box() const { return rect(width_ - 352, nav_top_ + toolbar_height + xs, 340, control_height); }
void Chrome::layout(bool find, bool fullscreen, bool horizontal, bool collapsed) {
    RECT bounds{};
    GetClientRect(window_, &bounds);
    width_ = float(bounds.right) * 96.f / dpi_;
    height_ = float(bounds.bottom) * 96.f / dpi_;
    if (horizontal_ != horizontal) { first_tab_ = 0; last_active_ = size_t(-1); }
    horizontal_ = horizontal;
    compact_ = !horizontal && width_ < compact_width;
    sidebar_ = !fullscreen && !horizontal && !compact_ && !collapsed;
    content_left_ = sidebar_ ? rail_width : 0;
    nav_top_ = horizontal ? horizontal_height : 0;
    top_ = fullscreen ? 0 : nav_top_ + toolbar_height + (find ? find_height : 0);
    if (IsRectEmpty(&bounds)) return;
    auto position = [&](HWND control, Box r, bool visible) {
        if (visible) {
            auto px = [&](float v) { return int(std::round(v * dpi_ / 96.f)); };
            RECT area{};
            GetWindowRect(control, &area);
            POINT begin{area.left, area.top};
            ScreenToClient(window_, &begin);
            const int x = px(r.left), y = px(r.top), w = px(std::max(0.f,r.right-r.left)), h = px(r.bottom-r.top);
            if (begin.x != x || begin.y != y || area.right-area.left != w || area.bottom-area.top != h)
                SetWindowPos(control, nullptr, x,y,w,h, SWP_NOACTIVATE | SWP_NOZORDER);
        }
        if ((IsWindowVisible(control) != FALSE) != visible) ShowWindow(control, visible ? SW_SHOWNA : SW_HIDE);
    };
    auto omni = address_box();
    position(address_, {omni.left + 36, omni.top + 6, omni.right - 36, omni.bottom - 5}, !fullscreen);
    auto bar = find_box();
    position(find_edit_, {bar.left + md, bar.top + 6, bar.left + 176, bar.bottom - 5}, !fullscreen && find);
}
RECT Chrome::content_rect() const {
    RECT r{};
    GetClientRect(window_, &r);
    r.left = std::min(r.right, LONG(std::round(content_left_ * dpi_ / 96.f)));
    r.top = std::min(r.bottom, LONG(std::round(top_ * dpi_ / 96.f)));
    return r;
}
bool Chrome::paint(const ChromeModel& model, bool fullscreen) {
    PAINTSTRUCT ps{};
    const auto dc = BeginPaint(window_, &ps);
    const auto colors = palette(model.dark, contrast_);
    bool painted = false;
    if (!full_paint_ || !painter_.begin(dc, dpi_, colors)) {
        auto brush = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, rgb(colors.canvas));
        FillRect(dc, &ps.rcPaint, brush);
        if (!fullscreen) {
            const auto viewport = content_rect();
            SetDCBrushColor(dc, rgb(colors.chrome));
            const RECT toolbar{0,0, LONG(width_ * dpi_ / 96.f), viewport.top};
            FillRect(dc, &toolbar, brush);
            const RECT dock{0,viewport.top,viewport.left,viewport.bottom};
            FillRect(dc, &dock, brush);
        }
    } else {
        if (last_panel_ != model.panel) { last_panel_ = model.panel; panel_scroll_ = 0; }
        hits_.clear();
        if (!fullscreen) draw(model);
        painter_.end();
        painted = SUCCEEDED(painter_.status());
    }
    EndPaint(window_, &ps);
    return painted;
}
void Chrome::draw(const ChromeModel& m) {
    toolbar(m);
    tabs(m);
    body(m);
}
void Chrome::hit(Box box, int command, std::wstring_view hint, bool enabled) {
    if (command && box.right > box.left && box.bottom > box.top)
        hits_.push_back({box, command, std::wstring(hint), enabled});
}
State Chrome::state(int command, bool enabled, bool selected) const {
    return {enabled, selected, command != 0 && pressed_ == command && hover_.command() == command,
        command != 0 && keyboard_ == command && GetFocus() == window_, hover_.value(command)};
}
void Chrome::button(Box box, Icon icon, int command, std::wstring_view hint, bool enabled, bool selected) {
    painter_.button(box, icon, state(command, enabled, selected));
    hit(box, command, hint, enabled);
}
void Chrome::label_button(Box box, Icon icon, int command, std::wstring_view label, bool selected) {
    painter_.button(box, label, icon, state(command, true, selected), Surface::subtle);
    hit(box, command, label);
}

void Chrome::toolbar(const ChromeModel& m) {
    const auto p = painter_.colors();
    const float y = nav_top_;
    painter_.fill(rect(0, 0, width_, top_), p.chrome);
    button(rect(8,y+8,32,32), sidebar_ ? Icon::sidebar_hide : Icon::sidebar,
        horizontal_ ? ToggleTabLayout : ToggleSidebar,
        horizontal_ ? L"Use vertical tabs" : compact_ ? L"Show tabs" : sidebar_ ? L"Hide sidebar" : L"Show sidebar");
    button(rect(44,y+8,32,32), Icon::back, Back, L"Back (Alt+Left)", m.back || m.panel != Panel::None);
    button(rect(80,y+8,32,32), Icon::forward, Forward, L"Forward (Alt+Right)", m.forward);
    button(rect(116,y+8,32,32), m.stop ? Icon::dismiss : Icon::reload, m.stop ? Stop : Reload,
        m.stop ? L"Stop loading" : L"Reload (Ctrl+R)", !m.drawing_home || m.engine_failed || m.panel != Panel::None);
    const auto omni = address_box();
    painter_.field(omni, {.focused=m.address_focus || (GetFocus()==window_ && keyboard_==FocusAddress)});
    hit(omni, FocusAddress, L"Address and search (Ctrl+L)");
    const auto badge = rect(omni.left+4,omni.top,28,32);
    if (m.private_mode) painter_.icon(Icon::private_view, badge, p.accent, 16);
    else if (m.drawing_home && !m.engine_failed) painter_.icon(Icon::search, badge, p.muted, 16);
    else button(badge,m.https ? Icon::secure : Icon::globe,ShowStatus,L"Page address");
    if (!m.private_mode && !m.drawing_home)
        button(rect(omni.right-32,omni.top+4,28,24),m.pinned_site ? Icon::pin : m.bookmarked ? Icon::star_filled : Icon::star,
            ToggleBookmark,L"Bookmark this page (Ctrl+D)",true,m.bookmarked);
    if (!sidebar_ && !horizontal_) button(rect(width_-136,y+8,32,32),Icon::add,NewTab,L"New tab (Ctrl+T)");
    else button(rect(width_-136,y+8,32,32),Icon::all_tabs,AllTabs,L"All tabs");
    button(rect(width_-104,y+8,32,32),Icon::gaming,ToggleGaming,L"Gaming Mode",true,m.gaming);
    button(rect(width_-72,y+8,32,32),Icon::performance,ShowPerformance,L"Performance (Ctrl+Shift+P)",true,m.panel==Panel::Performance);
    button(rect(width_-40,y+8,32,32),Icon::menu,Menu,L"Still menu (F10)");
    if (m.find) {
        const auto find = find_box();
        painter_.field(find,{.focused=GetFocus()==find_edit_});
        painter_.text(m.find_count,rect(find.left+180,find.top,68,32),Text::caption,p.muted,true);
        button(rect(find.right-88,find.top+4,24,24),Icon::up,FindPrevious,L"Previous match (Shift+F3)");
        button(rect(find.right-60,find.top+4,24,24),Icon::down,FindNext,L"Next match (F3)");
        button(rect(find.right-32,find.top+4,24,24),Icon::dismiss,HideFind,L"Close find (Esc)");
    }
    painter_.line(0,top_-.5f,width_,top_-.5f,p.border);
}

void Chrome::tab_row(const ChromeModel::TabItem& t, Box b, size_t index) {
    const auto command = SelectTab + int(index);
    const auto close = TabClose + int(index);
    const bool sleeping = t.state == ResourceState::Unloaded || t.state == ResourceState::Suspended;
    auto emphasis = t.selected ? TabState::selected : sleeping ? TabState::sleeping : t.loading ? TabState::loading : TabState::idle;
    auto appearance = state(command);
    appearance.hover = std::max(appearance.hover, hover_.value(close));
    painter_.tab(b,t.title,emphasis,t.pinned,appearance);
    auto label = t.title;
    if (t.pinned) label += L", pinned";
    if (sleeping) label += L", sleeping";
    hit(b,command,label);
    const auto x = rect(b.right - 28,b.top+4,24,24);
    if (t.selected || appearance.hover > 0 || keyboard_ == close)
        painter_.button(x,Icon::dismiss,state(close));
    hit(x,close,L"Close tab");
}
void Chrome::tabs(const ChromeModel& m) {
    if (!sidebar_ && !horizontal_) return;
    auto p = painter_.colors();
    tab_order_.clear();
    for (bool pinned : {true,false})
        for (size_t i = 0; i != m.tabs.size(); ++i) if (m.tabs[i].pinned == pinned) tab_order_.push_back(i);

    float x = sm, y = xs, width{}, bottom{};
    const auto previous_capacity = shown_tabs_;
    if (sidebar_) {
        painter_.fill(rect(0,top_,rail_width,height_-top_),p.rail);
        painter_.line(rail_width-.5f,top_,rail_width-.5f,height_,p.border);
        y = top_ + md;
        const auto pin_count = height_ < 460 ? std::min(m.pinned_sites.size(),size_t(1)) : m.pinned_sites.size();
        if (pin_count) {
            painter_.text(L"Pinned sites",rect(lg,y,132,24),Text::label,p.muted);
            y += 24;
            for (size_t i=0; i<pin_count; ++i,y+=32)
                label_button(rect(sm,y,rail_width-16,32),Icon::pin,OpenPinned+int(i),m.pinned_sites[i]);
            y += sm;
            painter_.line(lg,y-.5f,rail_width-lg,y-.5f,p.border);
            y += sm;
        }
        painter_.text(L"Tabs",rect(lg,y,124,32),Text::label,p.muted);
        button(rect(rail_width-40,y,32,32),Icon::add,NewTab,L"New tab (Ctrl+T)");
        y += 36;
        bottom = height_ - 52;
        width = rail_width - 16;
        shown_tabs_ = std::max(1,int((bottom-y)/tab_stride));
    } else {
        const float space = std::max(112.f,width_-76);
        shown_tabs_ = std::max(1,int(space/112));
        const float visible = float(std::max(1,std::min(shown_tabs_,int(tab_order_.size()))));
        width = std::min(216.f,std::floor(space / visible / grid) * grid) - xs;
    }
    const int limit = std::max(0,int(tab_order_.size())-shown_tabs_);
    first_tab_ = std::clamp(first_tab_,0,limit);
    if (m.active_index != last_active_ || previous_capacity != shown_tabs_) {
        const auto active = std::find(tab_order_.begin(),tab_order_.end(),m.active_index);
        if (active != tab_order_.end()) {
            const int i = int(active - tab_order_.begin());
            if (i < first_tab_) first_tab_ = i;
            else if (i >= first_tab_ + shown_tabs_) first_tab_ = i-shown_tabs_+1;
        }
        last_active_ = m.active_index;
    }
    const float start = y;
    for (int offset=0; offset<shown_tabs_ && first_tab_+offset<int(tab_order_.size()); ++offset) {
        const auto index = tab_order_[size_t(first_tab_+offset)];
        tab_row(m.tabs[index],rect(x,y,width,32),index);
        if (sidebar_) y += tab_stride;
        else x += width+xs;
    }
    if (sidebar_) {
        if (limit > 0 && bottom > start) {
            const auto rail = bottom-start;
            const auto thumb = std::clamp(rail*float(shown_tabs_)/float(tab_order_.size()), 12.f, std::max(12.f,rail));
            painter_.fill(rect(rail_width-4,start+(rail-thumb)*first_tab_/limit,2,thumb),p.border,1);
        }
        painter_.line(lg,height_-48.5f,rail_width-lg,height_-48.5f,p.border);
        const float footer = height_-40;
        button(rect(28,footer,32,32),Icon::bookmarks,ShowBookmarks,L"Bookmarks (Ctrl+Shift+B)",!m.private_mode,m.panel==Panel::Bookmarks);
        button(rect(72,footer,32,32),Icon::history,ShowHistory,L"History (Ctrl+H)",!m.private_mode,m.panel==Panel::History);
        button(rect(116,footer,32,32),Icon::downloads,ShowDownloads,L"Downloads (Ctrl+J)",true,m.panel==Panel::Downloads);
        button(rect(160,footer,32,32),Icon::settings,ShowSettings,L"Settings",true,m.panel==Panel::Settings);
    } else button(rect(x,y,32,32),Icon::add,NewTab,L"New tab (Ctrl+T)");
}

void Chrome::body(const ChromeModel& m) {
    const auto p = painter_.colors();
    const float available = width_ - content_left_;
    const float gutter = std::max(xl, std::floor((available - 880) / 2 / grid) * grid);
    const float left = content_left_ + gutter, right = width_ - gutter;
    if (m.panel != Panel::None) {
        painter_.text(m.header, rect(left,top_+20,right-left-44,40), Text::title,p.text);
        button(rect(right-32,top_+24,32,32),Icon::dismiss,ClosePanel,L"Close panel (Esc)");
        painter_.line(left,top_+68.5f,right,top_+68.5f,p.border);
        panel_top_ = top_+72;
        const float bottom = height_ - (m.status.empty() ? 16 : 48);
        const int visible = std::max(1,int((bottom-panel_top_)/panel_stride));
        const int limit = std::max(0,int(m.rows.size())-visible);
        panel_scroll_ = std::clamp(panel_scroll_,0,limit);
        painter_.clip(rect(left,panel_top_,right-left,std::max(0.f,bottom-panel_top_)));
        for (int offset=0; offset<visible && offset+panel_scroll_<int(m.rows.size()); ++offset) {
            const auto& line = m.rows[size_t(offset + panel_scroll_)];
            const float y = panel_top_ + offset*panel_stride;
            const auto b = rect(left,y,right-left,panel_stride);
            const bool interactive = line.command != 0;
            painter_.row(b,state(line.command,interactive));
            const bool metric = m.panel == Panel::Performance && !interactive;
            const float value_width = line.value.empty() ? 0 : std::min((right-left)*.43f,280.f);
            const float reserve = line.secondary ? 40.f : 8.f;
            const float label_width = right-left-value_width-reserve-md;
            if (!line.detail.empty()) {
                painter_.text(line.heading,rect(left+sm,y+4,label_width,24),Text::body_strong,p.text);
                painter_.text(line.detail,rect(left+sm,y+26,label_width,20),Text::caption,p.muted);
            } else painter_.text(line.heading,rect(left+sm,y,label_width,panel_stride),Text::body,p.text);
            if (!line.value.empty())
                painter_.text(line.value,rect(right-reserve-value_width,y,value_width,panel_stride),
                    metric ? Text::body_strong : Text::body, metric ? p.text : interactive ? p.accent : p.muted);
            if (interactive) hit(b,line.command,line.heading + (line.value.empty() ? L"" : L", " + line.value));
            if (line.secondary) {
                const bool permissions = m.panel == Panel::Permissions;
                button(rect(right-36,y+10,28,32),permissions ? Icon::reload : Icon::remove,
                    PanelSecondary + line.command - PanelRow, permissions ? L"Reset permission" :
                    m.panel == Panel::Extensions ? L"Remove extension" :
                    line.value == L"In progress" ? L"Cancel download" : L"Remove entry");
            }
            painter_.line(left+sm,y+panel_stride-.5f,right-sm,y+panel_stride-.5f,p.border);
        }
        painter_.unclip();
        if (limit && bottom > panel_top_) {
            const float rail = bottom-panel_top_;
            const float thumb = std::min(rail,std::max(16.f,rail*float(visible)/float(m.rows.size())));
            painter_.fill(rect(right+8,panel_top_+(rail-thumb)*panel_scroll_/limit,4,thumb),p.border,2);
        }
    } else if (m.drawing_home) {
        const float center = content_left_ + available*.5f;
        const float y = top_+std::max(32.f,std::floor((height_-top_-152)*.40f/grid)*grid);
        painter_.text(m.engine_failed ? L"Page unavailable" : m.private_mode ? L"Private browsing" : L"Still",
            rect(left,y,right-left,52),Text::display,p.text,true);
        const float button_width = std::min(352.f,right-left);
        const auto primary = rect(center-button_width*.5f,y+64,button_width,40);
        const int command = m.engine_failed ? RetryEngine : FocusAddress;
        painter_.button(primary,m.engine_failed ? L"Retry tab" : L"Search or enter an address",
            m.engine_failed ? Icon::reload : Icon::search,state(command),Surface::outlined);
        if (!m.engine_failed) painter_.text(L"Ctrl+L",rect(primary.right-56,primary.top,48,40),Text::caption,p.muted,true);
        hit(primary,command,m.engine_failed ? L"Retry tab" : L"Search or enter an address (Ctrl+L)");
        if (m.engine_failed)
            painter_.text(L"Check the Microsoft Edge WebView2 Runtime installation.",rect(left,y+112,right-left,32),Text::body,p.muted,true);
    }
    if (!m.status.empty() && (m.panel != Panel::None || m.drawing_home)) {
        const auto b = rect(left,height_-40,std::min(540.f,right-left),28);
        painter_.fill(b,p.selection,inner_radius);
        painter_.text(m.status,rect(b.left+sm,b.top,b.right-b.left-16,28),Text::caption,p.text);
    }
}

void Chrome::invalidate() { InvalidateRect(window_, nullptr, FALSE); }
void Chrome::hover(int command) {
    if (!hover_.set(command,motion_)) return;
    if (motion_) SetTimer(window_,chrome_motion_timer,16,nullptr);
    if (!tooltip_ && command) {
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,
            CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,window_,nullptr,GetModuleHandleW(nullptr),nullptr);
        tool_.cbSize = sizeof(tool_);
        tool_.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool_.hwnd = window_;
        tool_.uId = reinterpret_cast<UINT_PTR>(window_);
        tool_.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(tooltip_,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&tool_));
    }
    if (tooltip_) {
        const auto info = std::find_if(hits_.begin(),hits_.end(),[&](const Hit& target) { return target.command == command; });
        hint_ = info == hits_.end() ? L"" : info->hint;
        SendMessageW(tooltip_,TTM_POP,0,0);
        tool_.lpszText = hint_.data();
        SendMessageW(tooltip_,TTM_UPDATETIPTEXTW,0,reinterpret_cast<LPARAM>(&tool_));
    }
    invalidate();
}
void Chrome::motion_tick() {
    if (!hover_.running()) KillTimer(window_,chrome_motion_timer);
    invalidate();
}
void Chrome::mouse_move(int x, int y) {
    const auto command = at(x,y);
    if (command == hover_.command()) return;
    hover(command);
    SetCursor(LoadCursorW(nullptr,command ? IDC_HAND : IDC_ARROW));
    TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,window_,0};
    TrackMouseEvent(&tracking);
}
void Chrome::leave() { hover(0); }
void Chrome::press(int x, int y) {
    clear_focus();
    pressed_ = at(x,y);
    if (pressed_) SetCapture(window_);
    hover(pressed_);
    invalidate();
}
int Chrome::release(int x, int y) {
    const int pressed = std::exchange(pressed_,0);
    if (GetCapture() == window_) ReleaseCapture();
    invalidate();
    return pressed == at(x,y) ? pressed : 0;
}
void Chrome::cancel_press() { if (std::exchange(pressed_,0)) invalidate(); }
int Chrome::at(int x, int y) const {
    const float a = float(x)*96/dpi_, b = float(y)*96/dpi_;
    for (auto it=hits_.rbegin(); it!=hits_.rend(); ++it)
        if (contains(it->rect,a,b)) return it->enabled ? it->command : 0;
    return 0;
}
void Chrome::scroll(int wheel, int x, int y, const ChromeModel& m) {
    if (!wheel) return;
    POINT p{x,y};
    ScreenToClient(window_,&p);
    const float px = float(p.x)*96/dpi_, py = float(p.y)*96/dpi_;
    if ((sidebar_ && px < content_left_ && py >= top_) || (horizontal_ && py < horizontal_height)) {
        first_tab_ = std::clamp(first_tab_ - (wheel>0 ? 2 : -2),0,std::max(0,int(m.tabs.size())-shown_tabs_));
        invalidate();
    } else if (m.panel != Panel::None && py >= top_) {
        panel_scroll_ = std::max(0,panel_scroll_ - (wheel>0 ? 2 : -2));
        invalidate();
    }
}
void Chrome::advance_focus(bool backwards, bool reset) {
    std::vector<int> choices;
    for (const auto& item : hits_)
        if (item.enabled && std::find(choices.begin(),choices.end(),item.command)==choices.end())
            choices.push_back(item.command);
    if (choices.empty()) return;
    const auto found = reset ? choices.end() : std::find(choices.begin(),choices.end(),keyboard_);
    if (found == choices.end()) keyboard_ = backwards ? choices.back() : choices.front();
    else {
        const auto index = size_t(found-choices.begin());
        keyboard_ = choices[(index + (backwards ? choices.size()-1 : 1)) % choices.size()];
    }
    invalidate();
}
void Chrome::clear_focus() { if (std::exchange(keyboard_,0)) invalidate(); }
POINT Chrome::anchor(int command) const {
    for (const auto& item : hits_)
        if (item.command == command) return screen_point(int(item.rect.left*dpi_/96),int(item.rect.bottom*dpi_/96));
    return screen_point(20,30);
}
POINT Chrome::screen_point(int x, int y) const {
    POINT p{x,y};
    ClientToScreen(window_,&p);
    return p;
}

namespace {
struct InputState {
    const wchar_t* label{};
    std::wstring initial;
    std::optional<std::wstring> result;
    int limit{};
};
INT_PTR CALLBACK input_proc(HWND win, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<InputState*>(GetWindowLongPtrW(win, DWLP_USER));
    if (msg == WM_INITDIALOG) {
        state = reinterpret_cast<InputState*>(lp);
        SetWindowLongPtrW(win, DWLP_USER, lp);
        SetDlgItemTextW(win, 101, state->label);
        SetDlgItemTextW(win, 102, state->initial.c_str());
        SendDlgItemMessageW(win, 102, EM_SETLIMITTEXT, state->limit, 0);
        SetFocus(GetDlgItem(win, 102));
        SendDlgItemMessageW(win, 102, EM_SETSEL, 0, -1);
        return FALSE;
    }
    if (state && msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        if (LOWORD(wp) == IDOK) state->result = window_text(GetDlgItem(win, 102));
        EndDialog(win, LOWORD(wp));
        return TRUE;
    }
    if (msg == WM_CLOSE) { EndDialog(win, IDCANCEL); return TRUE; }
    return FALSE;
}
struct DialogTemplate {
    std::vector<WORD> words;
    void short_value(int value) { words.push_back(WORD(value)); }
    void long_value(DWORD value) { short_value(LOWORD(value)); short_value(HIWORD(value)); }
    void string(const wchar_t* value) {
        for (; *value; ++value) short_value(*value);
        short_value(0);
    }
    void control(DWORD style, int x, int y, int cx, int cy, int id, int type, const wchar_t* title) {
        if (words.size() % 2) short_value(0);
        long_value(style | WS_CHILD | WS_VISIBLE);
        long_value(0);
        for (auto n : {x, y, cx, cy, id, 0xffff, type}) short_value(n);
        string(title);
        short_value(0);
    }
};
}
std::optional<std::wstring> edit_dialog(HWND owner, const wchar_t* title, const wchar_t* label,
    std::wstring initial, int limit) {
    InputState state{label, std::move(initial), {}, limit};
    DialogTemplate layout;
    layout.long_value(WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP);
    layout.long_value(0);
    for (auto n : {4, 0, 0, 274, 82, 0, 0}) layout.short_value(n);
    layout.string(title);
    layout.short_value(9);
    layout.string(L"Segoe UI Variable Text");
    layout.control(SS_LEFT, 12, 10, 250, 18, 101, 0x82, L"");
    layout.control(WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 12, 31, 250, 14, 102, 0x81, L"");
    layout.control(WS_TABSTOP | BS_DEFPUSHBUTTON, 151, 56, 52, 15, IDOK, 0x80, L"Save");
    layout.control(WS_TABSTOP | BS_PUSHBUTTON, 210, 56, 52, 15, IDCANCEL, 0x80, L"Cancel");
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<const DLGTEMPLATE*>(layout.words.data()),
        owner, input_proc, reinterpret_cast<LPARAM>(&state));
    return std::move(state.result);
}
} // namespace still
