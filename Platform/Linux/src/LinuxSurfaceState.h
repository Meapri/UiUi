#pragma once

#include "UiUiLinux/LinuxSurface.h"
#include "SessionLockImpl.h"
#include "WaylandAppImpl.h"

namespace uiui::wayland {

struct LinuxSurface::State {
    WaylandApp::Impl &app;
    std::unique_ptr<VulkanSurfaceOutput> output;
    SurfaceDelegate &delegate;
    LinuxSurface *owner = nullptr;

    bool isLayer = false;
    ToplevelConfig toplevel;
    LayerConfig layer;
    bool isLock = false;
    // Null once the lock is gone.
    SessionLock::Impl *lock = nullptr;
    std::string lockOutput;

    // Declared in creation order, so members are destroyed role first and wl_surface last.
    Proxy<wl_surface> surface;
    Proxy<wp_viewport> viewport;
    Proxy<wp_fractional_scale_v1> fractional;
    Proxy<zwlr_layer_surface_v1> layerSurface;
    Proxy<ext_session_lock_surface_v1> lockSurface;
    Proxy<xdg_surface> xdgSurface;
    Proxy<xdg_toplevel> xdgToplevel;
    Proxy<zxdg_toplevel_decoration_v1> decoration;
    Proxy<wl_callback> frameCallback;
    // Set while a frame waits for the compositor to say whether it draws the glass.
    Proxy<wl_callback> glassAnswer;
    LumenGlassClient glass;
    // Who drew the glass in the last frame.
    bool drewWithCompositorGlass = false;
    wl_output *currentOutput = nullptr;

    bool shown = false;
    bool mapped = false;
    // A configure arrived since show; `configureSerial` is set while it is not acknowledged.
    bool configured = false;
    std::optional<uint32_t> configureSerial;
    Size configuredSize;
    // The size and scale of the current buffer.
    Size size;
    double scale = 1;
    Size pixelSize;
    // From fractional-scale-v1, else wl_surface.preferred_buffer_scale. 0 until the first role exists.
    double preferredScale = 0;
    bool sizeDirty = true;

    bool activated = false;
    bool maximized = false;
    bool fullscreen = false;
    bool pendingActivated = false;
    bool pendingMaximized = false;
    bool pendingFullscreen = false;

    std::optional<std::vector<Rect>> inputRegion;
    bool inputRegionDirty = false;
    // Requests are waiting for a commit that needs no new buffer.
    bool stateDirty = false;
    CursorShape cursor = CursorShape::Default;
    TextInputClient *textInput = nullptr;

    bool frameWanted = false;
    // requestFrame during the frame itself is about that frame.
    bool inFrame = false;
    bool moving = false;
    // Without a frame callback, frames keep the refresh interval by themselves.
    double nextFrameTime = 0;
    Timer paceTimer;
    Timer pollTimer;
    Stats stats;

    State(WaylandApp::Impl &app, std::unique_ptr<VulkanSurfaceOutput> output, SurfaceDelegate &delegate);
    ~State();

    void createRole();
    void destroyRole();
    void sendLayerState();
    void sendToplevelState();
    void show();
    void hide();
    void requestFrame();
    // Called before the loop sleeps: draws or commits what is due.
    void pump();
    void drawFrame(double now);
    void applyConfigure();
    void applyRegions();
    void commitState();
    void attachGlass();
    void didConfigure(uint32_t serial);
    void didClose();
    void setPreferredScale(double value);
};

} // namespace uiui::wayland
