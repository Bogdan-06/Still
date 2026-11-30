#pragma once
#include "design.hpp"
#include <functional>
#include <optional>

namespace still {
struct PromptChoice {
    int action{};
    std::wstring label, hint;
    bool enabled{true}, checked{};
};
struct PromptField {
    std::wstring label, value;
    int limit{32768};
    bool secret{};
};
struct PromptSpec {
    std::wstring title, detail;
    std::vector<PromptField> fields;
    std::vector<PromptChoice> items, buttons;
    std::optional<POINT> anchor;
    std::function<std::wstring(const std::vector<std::wstring>&)> validate;
    size_t initial_field{};
    int primary{}, enter{};
};
struct PromptResult {
    int action{};
    std::vector<std::wstring> values;
};

class InlinePrompt {
    enum class Kind { field, item, button, detail };
    struct Target {
        Kind kind{};
        size_t index{};
        bool operator==(const Target&) const = default;
    };
    struct Hit { design::Box box; Target target; };

    HWND owner_{}, shade_{}, card_{}, detail_{}, previous_focus_{};
    std::vector<HWND> edits_;
    HFONT font_{};
    HBRUSH field_brush_{}, paper_brush_{};
    PromptSpec spec_;
    PromptResult result_;
    bool active_{}, dark_{};
    UINT dpi_{96}, design_dpi_{};
    float width_{}, height_{}, padding_{}, top_{}, body_height_{}, items_top_{}, footer_{};
    int visible_rows_{}, scroll_{};
    std::wstring error_;
    std::optional<Target> focus_, hover_, pressed_;
    std::vector<Hit> hits_;
    std::unique_ptr<design::Painter> painter_;

    static LRESULT CALLBACK route(HWND hwnd, UINT message, WPARAM wp, LPARAM lp);
    LRESULT message(HWND hwnd, UINT message, WPARAM wp, LPARAM lp);
    bool create();
    void build_fields();
    void draw();
    void finish(int action);
    bool key(const MSG& message);
    void step(int direction, bool items_only = false);
    void focus(Target target);
    void scroll(int amount);
    bool enabled(Target target) const;
    std::optional<Target> hit(int x, int y) const;
    void choose(Target target);
    int px(float value) const;
public:
    explicit InlinePrompt(HWND owner) : owner_(owner) {}
    ~InlinePrompt();
    bool active() const { return active_; }
    void cancel() { if (active_) finish(0); }
    void layout(bool dark);
    PromptResult run(PromptSpec spec, bool dark);
};
}
