#pragma once

#include "UiUiLinux/EventLoop.h"
#include "UiUiLinux/Geometry.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct wl_display;

namespace uiui::wayland {

struct OutputInfo {
    // The connector ("eDP-1"), as LayerConfig::output takes it.
    std::string name;
    std::string description;
    Size pixelSize;
    // In the compositor's space, in points.
    Point position;
    Size size;
    double scale = 1;
    double refreshHz = 60;
};

// The Wayland connection and its event loop: one per process, on one thread.
class WaylandApp {
    public:
    // nullptr when there is no compositor; `error` then says why.
    static std::unique_ptr<WaylandApp> connect(std::string *error = nullptr, const char *display = nullptr);
    // Surfaces must be destroyed first.
    ~WaylandApp();
    WaylandApp(const WaylandApp &) = delete;
    WaylandApp &operator=(const WaylandApp &) = delete;

    // Where external descriptors join: sd-bus, Hyprland IPC, the agent socket.
    EventLoop &loop();
    wl_display *display() const;

    // Runs until `quit`, or returns 1 when the connection breaks (`connectionError`).
    int run();
    void quit(int code = 0);
    const std::string &connectionError() const;

    // Waits until the compositor handled everything sent so far. Not for use inside event handlers.
    bool roundtrip();

    std::vector<OutputInfo> outputs() const;
    // Called after `outputs` changed, possibly several times for one change.
    void setOutputsChangedHandler(std::function<void()> handler);

    // What the compositor offers. `lumenGlass` changes when the plugin is loaded or unloaded.
    struct Capabilities {
        bool layerShell = false;
        bool fractionalScale = false;
        bool cursorShape = false;
        bool textInput = false;
        bool serverDecorations = false;
        bool lumenGlass = false;
    };

    Capabilities capabilities() const;
    // The compositor has ext-session-lock-v1 (SessionLock).
    bool hasSessionLock() const;

    struct Impl;

    private:
    friend class LinuxSurface;
    friend class SessionLock;
    WaylandApp();
    std::unique_ptr<Impl> impl_;
};

} // namespace uiui::wayland
