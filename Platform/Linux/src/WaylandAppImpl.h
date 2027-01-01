#pragma once

#include "UiUiLinux/WaylandApp.h"
#include "UiUiLinux/LinuxSurface.h"
#include "Protocols.h"
#include <list>
#include <string>
#include <vector>

namespace uiui::wayland {

class Seat;

struct Output {
    WaylandApp::Impl *app = nullptr;
    uint32_t globalName = 0;
    wl_output *output = nullptr;
    zxdg_output_v1 *logical = nullptr;
    bool turned = false;
    OutputInfo info;
};

struct WaylandApp::Impl final : EventLoop::Participant {
    // First, so that every timer and watch below is gone before it.
    EventLoop loop;
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;

    wl_compositor *compositor = nullptr;
    wp_viewporter *viewporter = nullptr;
    wp_fractional_scale_manager_v1 *fractionalScale = nullptr;
    zwlr_layer_shell_v1 *layerShell = nullptr;
    zxdg_decoration_manager_v1 *decorations = nullptr;
    wp_cursor_shape_manager_v1 *cursorShape = nullptr;
    zwp_text_input_manager_v3 *textInput = nullptr;
    zxdg_output_manager_v1 *xdgOutput = nullptr;
    ext_session_lock_manager_v1 *sessionLock = nullptr;
    // Bound with the first window. Compositors ping clients of xdg_wm_base, and a shell that only has layer
    // surfaces should not be woken for it.
    xdg_wm_base *wmBase = nullptr;
    uint32_t wmBaseName = 0;
    uint32_t wmBaseVersion = 0;
    lumen_glass_manager_v1 *glass = nullptr;
    uint32_t glassName = 0;
    // The glass global is gone, but its last events may still be on the way: the revocations follow the
    // removal. Set until the compositor has answered a sync.
    Proxy<wl_callback> glassFarewell;

    std::list<Output> outputs;
    std::unique_ptr<Seat> seat;
    uint32_t seatName = 0;
    std::vector<LinuxSurface::State *> surfaces;
    std::vector<LinuxSurface::State *> pumpScratch;
    std::function<void()> outputsChanged;
    std::string error;
    bool writable = true;

    ~Impl() override;

    xdg_wm_base *windowManager();
    wl_output *outputNamed(const std::string &name) const;
    double refreshInterval(wl_output *output) const;
    void global(uint32_t name, const char *interface, uint32_t version);
    void globalRemoved(uint32_t name);
    void describe(Output &output);
    void dropGlass();
    // The likely scale of a surface before the compositor tells: that of its output, else of the first one.
    double expectedScale(const std::string &outputName) const;
    void connectionLost();
    void pump();
    // Reads and dispatches what the compositor has sent so far, without waiting. False when the connection is
    // lost.
    bool dispatchArrived();

    bool prepareToSleep() override;
    void didWake(uint32_t ready) override;
    int fd() const override;
    uint32_t events() const override;
};

} // namespace uiui::wayland
