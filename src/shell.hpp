// Portable half of the window shell: the app's hooks, key and modifier
// events, and the pointer logic that turns presses on the hits of the
// last frame into `Act`s. The platform window feeds it pointer
// positions in DIPs and carries out what it returns.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "gfx.hpp"
#include "tray.hpp"
#include "view.hpp"

namespace shell {

// Keyboard event for the app (shortcut capture, macro recording).
struct KeyEvent {
    // Windows virtual-key code; other backends translate to it.
    uint16_t vk = 0;
    bool down = false;
    // Right Ctrl/Alt and other extended keys.
    bool extended = false;
    // Auto-repeat of a held key.
    bool repeat = false;

    bool operator==(const KeyEvent&) const = default;
};

enum class Phase {
    Move,
    Done,
};

// Callbacks into the app. Plain fns: the app keeps its own state.
struct Hooks {
    std::vector<view::Hit> (*draw)(gfx::Gfx&, std::optional<view::Act>) = nullptr;
    void (*act)(view::Act) = nullptr;
    void (*drag)(view::Act, size_t, Phase) = nullptr;
    // Mouse wheel at a point (DIPs): notches, positive = away from the user.
    void (*wheel)(float, float, int32_t) = nullptr;
    void (*timer)(size_t) = nullptr;
    void (*tray)(tray::TrayAction) = nullptr;
    void (*hidden)() = nullptr;
    // OS settings changed (e.g. light/dark mode).
    void (*settings)() = nullptr;
    // Returns true when the app consumed the key.
    bool (*key)(KeyEvent) = nullptr;
    // The window lost keyboard focus.
    void (*focus_lost)() = nullptr;
};

// Which file dialog `window::ask_file` shows.
enum class FileAsk {
    Open,
    Save,
};

// Modifier keys held right now (for shortcut capture).
struct Mods {
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool win = false;
};

// Result of a pointer move.
namespace moved {

// A slider drag continues: call `Hooks::drag` with `Phase::Move`.
struct Drag {
    view::Act _0;
    size_t _1 = 0;
};

// The hovered element changed.
struct Redraw {};

struct Nothing {};

} // namespace moved

struct Moved : std::variant<moved::Drag, moved::Redraw, moved::Nothing> {
    using variant::variant;
};

// Result of releasing the button.
namespace released {

// A slider drag ended: release capture, call `Hooks::drag` with `Phase::Done`.
struct Drag {
    view::Act _0;
    size_t _1 = 0;
};

// Pressed and released on the same element.
struct Click {
    view::Act _0;
};

struct Nothing {};

} // namespace released

struct Released : std::variant<released::Drag, released::Click, released::Nothing> {
    using variant::variant;
};

// Pointer state over the hits of the last frame.
class Pointer {
public:
    void set_hits(std::vector<view::Hit> hits);

    // Hovered element, drawn highlighted.
    std::optional<view::Act> hot() const;

    // Something is under or held by the pointer (hand cursor).
    bool busy() const;

    Moved moved(float x, float y);

    // Button down; a value starts a slider drag (capture the pointer, call
    // `Hooks::drag` with `Phase::Move`).
    std::optional<std::pair<view::Act, size_t>> down(float x, float y);

    Released up(float x, float y);

    // The pointer left the window.
    void leave();

    // The point is on the empty part of the title bar: a press there
    // moves the window (the platform window does that, not the app).
    bool caption_at(float x, float y) const;

private:
    std::optional<view::Hit> hit_at(float x, float y) const;
    // Something to press at the point; the caption is not.
    std::optional<view::Hit> control_at(float x, float y) const;

    std::vector<view::Hit> hits_;
    std::optional<view::Act> hot_;
    std::optional<view::Act> pressed_;
    std::optional<view::Hit> drag_;
};

} // namespace shell
