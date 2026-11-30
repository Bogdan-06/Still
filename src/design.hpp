#pragma once
#include "native.hpp"
#include "fluent_icons.hpp"
#include <d2d1.h>
#include <dwrite.h>

namespace still::design {
using Box = D2D1_RECT_F;
using Color = D2D1_COLOR_F;

inline constexpr float grid = 4, xs = 4, sm = 8, md = 12, lg = 16, xl = 24, xxl = 32;
inline constexpr float control_radius = 6, inner_radius = 4, surface_radius = 8;
inline constexpr float control_height = 32, row_height = 36, large_row_height = 48;
inline constexpr unsigned hover_duration_ms = 120;

struct Palette {
    Color canvas, chrome, rail, control, border, text, muted, disabled, accent, on_accent,
          selection, hover, pressed, focus;
    bool high_contrast{};
};

enum class Text { caption, body, body_strong, label, title, display, metric, count };
enum class Surface { subtle, outlined, accent };
enum class TabState { idle, selected, sleeping, loading };
struct State {
    bool enabled{true}, selected{}, pressed{}, focused{};
    float hover{};
};

Color hex(UINT value);
Box rect(float x, float y, float width, float height);
bool contains(Box box, float x, float y);
Color mix(Color from, Color to, float fraction);
Palette palette(bool dark, bool high_contrast = false);
bool high_contrast_enabled();
bool animations_enabled();
bool system_dark();
void window_material(HWND window, bool dark, bool mica);

class Hover {
    int current_{}, previous_{};
    ULONGLONG started_{};
    bool animate_{};
public:
    bool set(int command, bool animate);
    int command() const { return current_; }
    float value(int command) const;
    bool running() const;
};

class Painter {
    HWND window_{};
    UINT dpi_{96};
    Palette colors_{};
    Com<ID2D1Factory> factory_;
    Com<ID2D1DCRenderTarget> target_;
    Com<ID2D1SolidColorBrush> brush_;
    Com<IDWriteFactory> writer_;
    HRESULT status_{S_OK};
    std::array<Com<IDWriteTextFormat>, size_t(Text::count)> type_;
    std::array<Com<ID2D1PathGeometry>, size_t(Icon::count)> icons_;
    void typography();
    ID2D1PathGeometry* geometry(Icon name);
    void surface(Box bounds, State state, Surface treatment);
public:
    explicit Painter(HWND window) : window_(window) {}
    bool begin(HDC dc, UINT dpi, const Palette& colors);
    void end();
    HRESULT status() const { return status_; }
    const Palette& colors() const { return colors_; }
    void clip(Box bounds);
    void unclip();
    void fill(Box bounds, Color color, float radius = 0);
    void wash(Box bounds, D2D1_POINT_2F center, float width, float height, Color color);
    void outline(Box bounds, Color color, float radius = 0, float stroke = 1);
    void line(float x, float y, float to_x, float to_y, Color color, float stroke = 1);
    void text(std::wstring_view value, Box bounds, Text style, Color color, bool center = false);
    void icon(Icon name, Box bounds, Color color, float size = 20);
    void button(Box bounds, Icon name, State state = {}, Surface treatment = Surface::subtle);
    void button(Box bounds, std::wstring_view label, Icon name, State state = {}, Surface treatment = Surface::outlined);
    void field(Box bounds, State state = {});
    void row(Box bounds, State state = {});
    void tab(Box bounds, std::wstring_view title, TabState appearance, bool pinned, State state = {});
    void focus(Box bounds);
};
} // namespace still::design
