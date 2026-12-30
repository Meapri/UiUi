#pragma once

#include "UiUiLinux/Geometry.h"
#include <cstdint>
#include <string>

// Input as the seat reports it, in surface-local points and CLOCK_MONOTONIC seconds.
namespace uiui::wayland {

// Values agree with uiui::InputModifier.
enum Modifier : uint32_t {
    ModifierShift = 1,
    ModifierControl = 2,
    ModifierAlt = 4,
    ModifierLogo = 8,
    ModifierCapsLock = 16,
};

struct PointerInput {
    enum class Kind { Enter, Leave, Motion, Press, Release };

    Kind kind = Kind::Motion;
    Point location;
    // The evdev code (BTN_LEFT) of a press or release.
    uint32_t button = 0;
    // Buttons held after the event: bit 0 left, bit 1 right, bit 2 middle, then side buttons.
    uint32_t buttons = 0;
    uint32_t modifiers = 0;
    double time = 0;
};

struct ScrollInput {
    enum class Source { Wheel, Finger, Continuous };

    Point location;
    // How far the view would scroll: positive y scrolls down.
    Point delta;
    // Wheel notches in the same direction, fractional on high-resolution wheels; zero for other sources.
    Point notches;
    Source source = Source::Wheel;
    // The fingers left the trackpad. Such an event carries no delta.
    bool stopped = false;
    // The compositor applies natural scrolling.
    bool inverted = false;
    uint32_t modifiers = 0;
    double time = 0;
};

struct KeyInput {
    // evdev code (KEY_ENTER) and XKB keysym (XKB_KEY_Return).
    uint32_t keycode = 0;
    uint32_t keysym = 0;
    // UTF-8 the key types, after dead keys; without control characters. A letter keeps its text while
    // Control is held, so shortcuts can match it.
    std::string text;
    bool pressed = false;
    bool repeats = false;
    uint32_t modifiers = 0;
    double time = 0;
};

struct TouchInput {
    enum class Phase { Began, Moved, Ended, Cancelled };

    int32_t id = 0;
    Phase phase = Phase::Began;
    Point location;
    uint32_t modifiers = 0;
    double time = 0;
};

// wp_cursor_shape_device_v1 shapes; the values are the protocol's.
enum class CursorShape : uint32_t {
    Hidden = 0,
    Default = 1,
    ContextMenu = 2,
    Help = 3,
    Pointer = 4,
    Progress = 5,
    Wait = 6,
    Crosshair = 8,
    Text = 9,
    VerticalText = 10,
    Copy = 12,
    Move = 13,
    NotAllowed = 15,
    Grab = 16,
    Grabbing = 17,
    EastResize = 18,
    NorthResize = 19,
    NorthEastResize = 20,
    NorthWestResize = 21,
    SouthResize = 22,
    SouthEastResize = 23,
    SouthWestResize = 24,
    WestResize = 25,
    HorizontalResize = 26,
    VerticalResize = 27,
    ColumnResize = 30,
    RowResize = 31,
    AllScroll = 32,
};

} // namespace uiui::wayland
