#include "design.hpp"
#include <algorithm>
#include <dwmapi.h>

namespace still::design {
Color hex(UINT value) { return D2D1::ColorF(value); }
Box rect(float x, float y, float width, float height) { return {x, y, x + width, y + height}; }
bool contains(Box b, float x, float y) { return x >= b.left && x < b.right && y >= b.top && y < b.bottom; }
Color mix(Color a, Color b, float t) { return {a.r+(b.r-a.r)*t, a.g+(b.g-a.g)*t, a.b+(b.b-a.b)*t, a.a+(b.a-a.a)*t}; }

Palette palette(bool dark, bool contrast) {
    if (contrast) {
        const auto system = [](int part) {
            const COLORREF c = GetSysColor(part);
            return D2D1::ColorF(GetRValue(c)/255.f, GetGValue(c)/255.f, GetBValue(c)/255.f);
        };
        const auto canvas = system(COLOR_WINDOW), text = system(COLOR_WINDOWTEXT);
        const auto highlight = system(COLOR_HIGHLIGHT), inverse = system(COLOR_HIGHLIGHTTEXT);
        return {canvas, canvas, canvas, canvas, text, text, text, system(COLOR_GRAYTEXT), highlight,
            inverse, canvas, canvas, canvas, text, true};
    }
    return dark ? Palette{hex(0x181d21), hex(0x20262b), hex(0x191f24), hex(0x292f35), hex(0x3b464e),
        hex(0xf1f4f5), hex(0xb5bfc5), hex(0x78858e), hex(0x85d7c8), hex(0x112928),
        hex(0x294640), hex(0x2c353b), hex(0x354348), hex(0x9ae8d9)}
        : Palette{hex(0xffffff), hex(0xf6f8f8), hex(0xeff3f3), hex(0xffffff), hex(0xd5dfdf),
        hex(0x1c292d), hex(0x4a5c62), hex(0x718087), hex(0x006457), hex(0xffffff),
        hex(0xdbeee9), hex(0xe3ebeb), hex(0xd8e5e3), hex(0x007b70)};
}
bool high_contrast_enabled() {
    HIGHCONTRASTW setting{sizeof(setting)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(setting), &setting, 0) &&
        (setting.dwFlags & HCF_HIGHCONTRASTON);
}
bool animations_enabled() {
    BOOL enabled{};
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && enabled;
}
bool system_dark() {
    DWORD light = 1, bytes = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    return light == 0;
}
void window_material(HWND window, bool dark, bool mica) {
    const BOOL immersive = dark;
    DwmSetWindowAttribute(window, 20, &immersive, sizeof(immersive));
    const DWORD corners = 2, material = mica ? 2u : 1u;
    DwmSetWindowAttribute(window, 33, &corners, sizeof(corners));
    DwmSetWindowAttribute(window, 38, &material, sizeof(material));
}

bool Hover::set(int command, bool animate) {
    if (current_ == command) return false;
    previous_ = current_;
    current_ = command;
    started_ = GetTickCount64();
    animate_ = animate;
    return true;
}
bool Hover::running() const { return animate_ && GetTickCount64() - started_ < hover_duration_ms; }
float Hover::value(int command) const {
    if (!command) return 0;
    if (!running()) return command == current_ ? 1.f : 0.f;
    const float time = float(GetTickCount64() - started_) / hover_duration_ms;
    const float eased = time * (2 - time);
    return command == current_ ? eased : command == previous_ ? 1 - eased : 0;
}

void Painter::typography() {
    if (writer_) return;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(writer_.put())))) return;
    Com<IDWriteFontCollection> fonts;
    writer_->GetSystemFontCollection(fonts.put());
    struct Format { float size; DWRITE_FONT_WEIGHT weight; const wchar_t* family; };
    const Format styles[]{
        {12, DWRITE_FONT_WEIGHT_NORMAL, L"Segoe UI Variable Small"},
        {14, DWRITE_FONT_WEIGHT_NORMAL, L"Segoe UI Variable Text"},
        {14, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Text"},
        {12, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Small"},
        {24, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Display"},
        {36, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Display"},
        {20, DWRITE_FONT_WEIGHT_SEMI_BOLD, L"Segoe UI Variable Display"},
    };
    static_assert(std::size(styles) == size_t(Text::count));
    for (size_t i = 0; i != type_.size(); ++i) {
        auto [size, weight, family] = styles[i];
        UINT32 index{};
        BOOL exists{};
        if (!fonts || FAILED(fonts->FindFamilyName(family, &index, &exists)) || !exists) family = L"Segoe UI";
        auto& format = type_[i];
        if (FAILED(writer_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"en-US", format.put()))) continue;
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        Com<IDWriteInlineObject> sign;
        writer_->CreateEllipsisTrimmingSign(format.get(), sign.put());
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        format->SetTrimming(&trimming, sign.get());
    }
}

bool Painter::begin(HDC dc, UINT dpi, const Palette& colors) {
    colors_ = colors;
    status_ = S_OK;
    RECT area{};
    GetClientRect(window_, &area);
    if (area.right <= 0 || area.bottom <= 0) return false;
    if (!factory_ && FAILED(status_ = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.put()))) return false;
    if (!target_) {
        const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE);
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            format, float(dpi), float(dpi));
        if (FAILED(status_ = factory_->CreateDCRenderTarget(&properties, target_.put())))
            return false;
        if (FAILED(status_ = target_->CreateSolidColorBrush(colors.text, brush_.put()))) {
            target_.reset();
            return false;
        }
        dpi_ = dpi;
    }
    if (dpi != dpi_) {
        target_->SetDpi(float(dpi), float(dpi));
        dpi_ = dpi;
    }
    if (FAILED(status_ = target_->BindDC(dc, &area))) return false;
    typography();
    target_->BeginDraw();
    target_->Clear(colors.canvas);
    return true;
}
void Painter::end() {
    if ((status_ = target_->EndDraw()) == D2DERR_RECREATE_TARGET) {
        brush_.reset();
        target_.reset();
        InvalidateRect(window_, nullptr, FALSE);
    }
}
void Painter::clip(Box box) { target_->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_ALIASED); }
void Painter::unclip() { target_->PopAxisAlignedClip(); }
void Painter::fill(Box bounds, Color color, float radius) {
    brush_->SetColor(color);
    if (radius) target_->FillRoundedRectangle(D2D1::RoundedRect(bounds, radius, radius), brush_.get());
    else target_->FillRectangle(bounds, brush_.get());
}
void Painter::wash(Box bounds, D2D1_POINT_2F center, float width, float height, Color color) {
    auto transparent = color;
    transparent.a = 0;
    const D2D1_GRADIENT_STOP stops[]{{0, color}, {1, transparent}};
    Com<ID2D1GradientStopCollection> ramp;
    if (FAILED(target_->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, ramp.put())))
        return;
    Com<ID2D1RadialGradientBrush> brush;
    if (SUCCEEDED(target_->CreateRadialGradientBrush(
        D2D1::RadialGradientBrushProperties(center, {0, 0}, width, height), ramp.get(), brush.put())))
        target_->FillRectangle(bounds, brush.get());
}
void Painter::outline(Box bounds, Color color, float radius, float stroke) {
    brush_->SetColor(color);
    if (radius) target_->DrawRoundedRectangle(D2D1::RoundedRect(bounds, radius, radius), brush_.get(), stroke);
    else target_->DrawRectangle(bounds, brush_.get(), stroke);
}
void Painter::line(float x, float y, float to_x, float to_y, Color color, float stroke) {
    brush_->SetColor(color);
    target_->DrawLine({x,y}, {to_x,to_y}, brush_.get(), stroke);
}
void Painter::text(std::wstring_view value, Box bounds, Text style, Color color, bool center) {
    auto& format = type_[size_t(style)];
    if (!format || value.empty() || bounds.right <= bounds.left) return;
    format->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    brush_->SetColor(color);
    target_->DrawTextW(value.data(), UINT(value.size()), format.get(), bounds, brush_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
ID2D1PathGeometry* Painter::geometry(Icon name) {
    const auto index = size_t(name);
    auto& path = icons_[index];
    if (path) return path.get();
    Com<ID2D1GeometrySink> sink;
    if (FAILED(factory_->CreatePathGeometry(path.put())) || FAILED(path->Open(sink.put()))) {
        path.reset();
        return nullptr;
    }
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    for (auto& step : icon_paths[index]) {
        const auto& p = step.points;
        switch (step.op) {
        case PathOp::move: sink->BeginFigure({p[0],p[1]}, D2D1_FIGURE_BEGIN_FILLED); break;
        case PathOp::line: sink->AddLine({p[0],p[1]}); break;
        case PathOp::curve: sink->AddBezier(D2D1_BEZIER_SEGMENT{{p[0],p[1]}, {p[2],p[3]}, {p[4],p[5]}}); break;
        case PathOp::quad: sink->AddQuadraticBezier(D2D1_QUADRATIC_BEZIER_SEGMENT{{p[0],p[1]}, {p[2],p[3]}}); break;
        case PathOp::close: sink->EndFigure(D2D1_FIGURE_END_CLOSED); break;
        }
    }
    if (FAILED(sink->Close())) path.reset();
    return path.get();
}
void Painter::icon(Icon name, Box bounds, Color color, float size) {
    auto* path = geometry(name);
    if (!path) return;
    const auto x = (bounds.left + bounds.right - size) * .5f, y = (bounds.top + bounds.bottom - size) * .5f;
    D2D1_MATRIX_3X2_F saved{};
    target_->GetTransform(&saved);
    target_->SetTransform(D2D1::Matrix3x2F::Scale(size, size) * D2D1::Matrix3x2F::Translation(x, y) * saved);
    brush_->SetColor(color);
    target_->FillGeometry(path, brush_.get());
    target_->SetTransform(saved);
}
void Painter::focus(Box b) {
    outline({b.left + 1,b.top + 1,b.right - 1,b.bottom - 1}, colors_.focus, inner_radius, 2);
}
void Painter::surface(Box bounds, State state, Surface treatment) {
    const auto base = treatment == Surface::accent && state.enabled ? colors_.accent : colors_.control;
    if (treatment == Surface::accent && state.enabled) {
        auto shade = colors_.on_accent;
        fill(bounds, mix(base, shade, state.pressed ? .22f : .12f * state.hover), control_radius);
    } else if (state.enabled && (state.pressed || state.selected || state.hover > 0)) {
        const Box transparent = bounds;
        auto color = state.pressed ? colors_.pressed : state.selected ? colors_.selection : colors_.hover;
        if (!state.pressed && !state.selected) color.a = state.hover;
        fill(transparent, color, control_radius);
    } else if (treatment != Surface::subtle) fill(bounds, base, control_radius);
    if (treatment == Surface::outlined) outline(bounds, colors_.border, control_radius);
    if (colors_.high_contrast && state.enabled && (state.selected || state.pressed || state.hover > 0))
        outline(bounds, colors_.accent, control_radius, state.pressed ? 2.f : 1.f);
    if (state.focused && state.enabled) focus(bounds);
}
void Painter::button(Box b, Icon name, State state, Surface treatment) {
    surface(b, state, treatment);
    icon(name, b, !state.enabled ? colors_.disabled : treatment == Surface::accent ? colors_.on_accent :
        state.selected ? colors_.accent : colors_.text, 16);
}
void Painter::button(Box b, std::wstring_view label, Icon name, State state, Surface treatment) {
    surface(b, state, treatment);
    const auto fg = !state.enabled ? colors_.disabled : treatment == Surface::accent ? colors_.on_accent : colors_.text;
    if (name == Icon::count) {
        text(label, {b.left + sm, b.top, b.right - sm, b.bottom}, Text::body_strong, fg, true);
    } else {
        icon(name, {b.left + sm, b.top, b.left + sm + 16, b.bottom}, fg, 16);
        text(label, {b.left + xxl, b.top, b.right - sm, b.bottom}, Text::body, fg);
    }
}
void Painter::field(Box b, State state) {
    fill(b, colors_.control, control_radius);
    outline(b, colors_.border, control_radius);
    if (state.focused && state.enabled) focus(b);
}
void Painter::row(Box b, State state) { surface(b,state,Surface::subtle); }
void Painter::tab(Box b, std::wstring_view title, TabState appearance, bool pinned, State state) {
    state.selected = appearance == TabState::selected;
    surface(b, state, Surface::subtle);
    const auto sleeping = appearance == TabState::sleeping;
    auto marker = appearance == TabState::loading ? Icon::reload : sleeping ? Icon::sleep : pinned ? Icon::pin : Icon::tab;
    if (state.selected) {
        fill(rect(b.left, b.top + sm, 2, b.bottom - b.top - 2*sm), colors_.accent, 1);
        outline(b, colors_.border, control_radius);
    }
    icon(marker, {b.left + sm, b.top, b.left + xl, b.bottom}, state.selected ? colors_.accent : colors_.muted, 16);
    text(title, {b.left + xxl, b.top, b.right - xxl, b.bottom}, state.selected ? Text::body_strong : Text::body,
        sleeping ? colors_.muted : colors_.text);
}
} // namespace still::design
