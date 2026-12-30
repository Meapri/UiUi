#pragma once

#include <cstdint>
#include <vector>

// Surface-local geometry in logical points. The Wayland core has no dependency on UiUi or IPR; the UiUi
// host (UiUiLinuxHost.h) converts to ipr::Point and ipr::Rect.
namespace uiui::wayland {

struct Point {
    double x = 0;
    double y = 0;
    bool operator==(const Point &) const = default;
};

struct Size {
    int32_t width = 0;
    int32_t height = 0;
    bool operator==(const Size &) const = default;
};

struct Rect {
    double x = 0;
    double y = 0;
    double width = 0;
    double height = 0;
    bool operator==(const Rect &) const = default;
};

} // namespace uiui::wayland
