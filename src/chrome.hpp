#pragma once
#include "browser.hpp"
#include "design.hpp"
#include <commctrl.h>

namespace still {
class Chrome {
    using Box = design::Box;
    using Icon = design::Icon;
    struct Hit { Box rect; int command; std::wstring hint; bool enabled; };
    HWND window_{}, address_{}, find_edit_{}, home_edit_{}, tooltip_{};
    HFONT edit_font_{};
    HBRUSH edit_background_{};
    COLORREF edit_text_{}, edit_fill_{}, edit_cue_{};
    UINT dpi_{96};
    bool contrast_{}, full_paint_{}, horizontal_{}, sidebar_{}, compact_{}, motion_{}, store_bar_{};
    float width_{}, height_{}, top_{}, nav_top_{}, content_left_{}, panel_top_{};
    int first_tab_{}, panel_scroll_{}, pressed_{}, keyboard_{}, shown_tabs_{1};
    size_t last_active_{size_t(-1)};
    Panel last_panel_{};
    std::vector<Hit> hits_;
    std::vector<size_t> tab_order_;
    design::Painter painter_;
    design::Hover hover_;
    ULONGLONG hint_at_{};

    void draw(const ChromeModel& model);
    void toolbar(const ChromeModel& model);
    void tabs(const ChromeModel& model);
    void body(const ChromeModel& model);
    void new_tab_page(const ChromeModel& model);
    void tab_row(const ChromeModel::TabItem& tab, Box bounds, size_t index);
    void hit(Box box, int command, std::wstring_view hint, bool enabled = true);
    void button(Box box, Icon icon, int command, std::wstring_view hint, bool enabled = true, bool selected = false);
    void label_button(Box box, Icon icon, int command, std::wstring_view label, bool selected = false);
    design::State state(int command, bool enabled = true, bool selected = false) const;
    void hover(int command);
    void show_hint();
    void invalidate();
    Box address_box() const;
    Box find_box() const;
    Box home_search_box() const;
public:
    Chrome(HWND window, HWND address, HWND find_edit, HWND home_edit);
    ~Chrome();
    void edit_style(bool dark);
    void layout(bool find, bool fullscreen, bool horizontal, bool collapsed, bool home, bool store_bar);
    bool store_bar_visible() const { return store_bar_; }
    bool paint(const ChromeModel& model, bool fullscreen);
    void enable_full_paint() { full_paint_ = true; }
    void dpi(UINT value);
    RECT content_rect() const;
    LRESULT edit_color(HDC dc);
    bool paint_edit_cue(HWND edit);
    void motion_tick();
    void mouse_move(int x, int y);
    void leave();
    void press(int x, int y);
    int release(int x, int y);
    void cancel_press();
    int at(int x, int y) const;
    void scroll(int wheel, int screen_x, int screen_y, const ChromeModel& model);
    void advance_focus(bool backwards, bool reset = false);
    void focus_control(int command);
    int focused_command() const { return keyboard_; }
    void clear_focus();
    bool compact() const { return compact_; }
    bool sidebar_visible() const { return sidebar_; }
    void reveal_active_tab() { last_active_ = size_t(-1); }
    POINT anchor(int command) const;
    POINT screen_point(int x, int y) const;
};
} // namespace still
