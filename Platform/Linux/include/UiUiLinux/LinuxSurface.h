#pragma once

#include "UiUiLinux/Geometry.h"
#include "UiUiLinux/InputEvents.h"
#include "UiUiLinux/LumenGlassClient.h"
#include "UiUiLinux/SurfaceBackend.h"
#include "UiUiLinux/TextInputClient.h"
#include "UiUiLinux/WaylandApp.h"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace uiui::wayland {

class LinuxSurface;
class SessionLock;

struct FrameInfo {
    // CLOCK_MONOTONIC seconds.
    double timestamp = 0;
    double refreshInterval = 1.0 / 60;
    // The first frame after the surface was at rest: the time since the last one is not a frame interval.
    bool resumed = true;
};

// The owner of a surface's content. A callback must not destroy the surface; post that to the loop.
class SurfaceDelegate {
    public:
    virtual ~SurfaceDelegate() = default;

    // Advances animations to `frame` and lays out, before drawing. Returns whether something is still moving:
    // the surface then asks for another frame, and otherwise goes to rest after this one.
    virtual bool surfaceUpdate(LinuxSurface &surface, const FrameInfo &frame) = 0;

    // The size or scale changed. Called before surfaceUpdate of the first frame that uses them.
    virtual void surfaceDidResize(LinuxSurface &) {}

    // Activated, maximized or fullscreen changed.
    virtual void surfaceStateDidChange(LinuxSurface &) {}

    // The window's close button or shortcut. Hides the surface unless overridden.
    virtual void surfaceCloseRequested(LinuxSurface &surface);

    // The compositor closed the layer surface, or the output of a lock surface went away. `show` may be called again later.
    virtual void surfaceDidClose(LinuxSurface &) {}

    // The compositor saw another backdrop behind the surface's glass, or no longer tells which
    // (LumenGlassClient::backdropTone). Hiding forgets the tone too, but only calls surfaceDidHide.
    virtual void surfaceBackdropToneDidChange(LinuxSurface &) {}

    // Unmapped, and the output detached.
    virtual void surfaceDidHide(LinuxSurface &) {}

    virtual void surfacePointer(LinuxSurface &, const PointerInput &) {}

    virtual void surfaceScroll(LinuxSurface &, const ScrollInput &) {}

    virtual void surfaceKey(LinuxSurface &, const KeyInput &) {}

    virtual void surfaceTouch(LinuxSurface &, const TouchInput &) {}

    virtual void surfaceKeyboardFocus(LinuxSurface &, bool) {}
};

struct ToplevelConfig {
    std::string title;
    std::string appId;
    // Used while the compositor leaves the size open.
    Size size{960, 640};
    Size minimumSize;
    Size maximumSize;
    // The content covers the whole window without transparency.
    bool opaque = true;
};

// Values are zwlr_layer_shell_v1.layer's.
enum class Layer : uint32_t { Background = 0, Bottom = 1, Top = 2, Overlay = 3 };

// Values are zwlr_layer_surface_v1.anchor's.
enum Anchor : uint32_t { AnchorNone = 0, AnchorTop = 1, AnchorBottom = 2, AnchorLeft = 4, AnchorRight = 8 };

enum class KeyboardInteractivity : uint32_t { None = 0, Exclusive = 1, OnDemand = 2 };

struct Margins {
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
    int32_t left = 0;
    bool operator==(const Margins &) const = default;
};

struct LayerConfig {
    // What compositor rules match ("os-bar"). Changing it or `output` recreates the surface.
    std::string nameSpace;
    // A connector name; empty lets the compositor choose.
    std::string output;
    Layer layer = Layer::Top;
    uint32_t anchors = AnchorNone;
    // Points. Zero stretches between two anchored edges, and is an error without them.
    Size size;
    // Space reserved at the anchored edge; -1 ignores the space others reserve.
    int32_t exclusiveZone = 0;
    Margins margins;
    KeyboardInteractivity keyboard = KeyboardInteractivity::None;
    bool operator==(const LayerConfig &) const = default;
};

// The OS shell's panels: their namespace, layer, anchors and keyboard behavior. Sizes are the caller's.
namespace panels {
LayerConfig bar(int32_t height);
LayerConfig startMenu(Size size);
LayerConfig controlCenter(Size size);
LayerConfig osd(Size size);
LayerConfig notifications(Size size);
LayerConfig bubbles(Size size);
LayerConfig windowControls(Size size);
LayerConfig quickAgent(Size size);
LayerConfig agentHub(Size size);
} // namespace panels

// One wl_surface with a role. Created hidden: `show` maps it and creates the swapchain, `hide` unmaps it and
// frees the swapchain. The surface must not outlive its app, and the delegate must outlive the surface.
class LinuxSurface {
    public:
    static std::unique_ptr<LinuxSurface> createToplevel(
        WaylandApp &app,
        ToplevelConfig config,
        std::unique_ptr<VulkanSurfaceOutput> output,
        SurfaceDelegate &delegate
    );
    // Throws std::invalid_argument for a configuration the protocol forbids, std::runtime_error when the
    // compositor has no layer shell.
    static std::unique_ptr<LinuxSurface> createLayer(
        WaylandApp &app,
        LayerConfig config,
        std::unique_ptr<VulkanSurfaceOutput> output,
        SurfaceDelegate &delegate
    );
    // An opaque surface that covers one output while the session is locked. `show` it right after acquiring the
    // lock: the compositor waits for one on every output before it confirms. It does nothing once the lock is
    // gone, without the output, or while another lock surface covers it. The lock hides the surface when it ends.
    //
    // It never has an input method, whatever setTextInputClient says: keys arrive as the keyboard sends them.
    // Throws std::invalid_argument for an unknown output.
    static std::unique_ptr<LinuxSurface> createLockSurface(
        WaylandApp &app,
        SessionLock &lock,
        std::string outputName,
        std::unique_ptr<VulkanSurfaceOutput> output,
        SurfaceDelegate &delegate
    );
    ~LinuxSurface();
    LinuxSurface(const LinuxSurface &) = delete;
    LinuxSurface &operator=(const LinuxSurface &) = delete;

    void show();
    void hide();
    // Between show and hide.
    bool isShown() const;
    // A buffer is on the surface.
    bool isMapped() const;

    // Draws once more, at the next refresh. Everything that changes the content calls this; without it (and
    // with surfaceUpdate at rest) the surface causes no wakeup.
    void requestFrame();

    // Points, and physical pixels per point.
    Size size() const;
    double scale() const;
    Size pixelSize() const;

    VulkanSurfaceOutput &output() const;
    LumenGlassClient &glass() const;
    // Whether the compositor may draw glass for this surface (a top or overlay layer).
    bool canUseCompositorGlass() const;
    // See LumenGlassClient. The handler may be set at any time and stays through hide and show.
    void setBackdropToneHandler(LumenGlassClient::BackdropToneHandler handler);
    std::optional<LumenGlassClient::BackdropTone> backdropTone() const;

    // The part of the surface that takes pointer and touch input: nullopt is all of it, an empty list none.
    // Fractional edges grow outward to whole points. Takes effect without redrawing.
    void setInputRegion(std::optional<std::vector<Rect>> region);
    void setCursor(CursorShape shape);

    // The focused text view, or nullptr. Must stay valid until replaced. Ignored by lock surfaces.
    void setTextInputClient(TextInputClient *client);
    // The client's text, selection or caret moved without the input method's doing.
    void textInputStateDidChange();

    // Toplevel only.
    void setTitle(std::string title);
    void setMaximized(bool maximized);
    void setFullscreen(bool fullscreen);
    void minimize();
    // During a pointer press: the compositor takes the drag over.
    void startMove();
    // `edges` combines Anchor bits.
    void startResize(uint32_t edges);
    bool isActivated() const;
    bool isMaximized() const;
    bool isFullscreen() const;

    // Layer only. Throws as createLayer does.
    void setLayerConfig(LayerConfig config);
    const LayerConfig &layerConfig() const;

    struct Stats {
        uint64_t updates = 0;
        uint64_t presents = 0;
        uint64_t frameCallbacks = 0;
        // Commits without a new buffer.
        uint64_t stateCommits = 0;
    };

    const Stats &stats() const;

    struct State;

    private:
    explicit LinuxSurface(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace uiui::wayland
