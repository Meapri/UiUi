#pragma once

#include "UiUi/Application/WindowScene.h"
#include "UiUi/Controllers/ViewController.h"
#include "UiUiLinux/LayerTreeOutput.h"
#include "UiUiLinux/LinuxSurface.h"
#include "UiUiLinux/SessionLock.h"
#include <functional>
#include <memory>

namespace uiui {
class VisualEffectView;

// One UiUi scene on one Wayland surface: a window, or a panel of the shell. A process has as many as it
// needs on one WaylandApp, whose loop runs them all.
//
//     auto app = wayland::WaylandApp::connect();
//     auto device = wayland::IprVulkanSurfaceBackend::createDevice();
//     auto osd = LinuxHost::createPanel(
//         *app, wayland::panels::osd({280, 64}), std::make_unique<wayland::IprVulkanSurfaceBackend>(device),
//         [] { return std::make_shared<OSDController>(); });
//     osd->show();
//     return app->run();
//
// Changing any view asks for a frame by itself. At rest the host causes no wakeup.
//
// Compositor glass: on a top or overlay panel, a VisualEffectView with an untinted GlassEffect that lies
// directly on the transparent surface is drawn by the lumen-glass plugin, and its own glass is hidden in
// exactly the frames the compositor draws. Glass over other content of the scene, in a glass container,
// clipped, rotated or with unequal corners stays UiUi's, as does all glass without the plugin.
//
// Pointer: the compositor draws the cursor, and HoverGestureRecognizers follow it.
//
// Text: when the first responder also derives from wayland::TextInputClient, it is what the input method
// edits. Other responders get the typed characters in their KeyEvents.
class LinuxHost final : private wayland::SurfaceDelegate {
    public:
    using RootViewControllerFactory = std::function<std::shared_ptr<ViewController>()>;

    // All are created hidden. The factory runs with the scene's traits already set. Creating a host turns
    // desktop interaction on for the process (BehaviorSettings).
    static std::unique_ptr<LinuxHost> createWindow(
        wayland::WaylandApp &app,
        wayland::ToplevelConfig config,
        std::unique_ptr<wayland::LayerTreeOutput> output,
        const RootViewControllerFactory &makeRootViewController
    );
    // The scene's background is clear: what no view covers shows the desktop.
    static std::unique_ptr<LinuxHost> createPanel(
        wayland::WaylandApp &app,
        wayland::LayerConfig config,
        std::unique_ptr<wayland::LayerTreeOutput> output,
        const RootViewControllerFactory &makeRootViewController
    );
    // A lock screen on one output, see LinuxSurface::createLockSurface. All its glass is UiUi's and refracts
    // what the scene itself draws below it. A focused text view gets the typed characters, without an input
    // method.
    static std::unique_ptr<LinuxHost> createLockScreen(
        wayland::WaylandApp &app,
        wayland::SessionLock &lock,
        std::string outputName,
        std::unique_ptr<wayland::LayerTreeOutput> output,
        const RootViewControllerFactory &makeRootViewController
    );
    ~LinuxHost() override;

    // Hiding ends all input and frees the swapchain and render targets.
    void show();
    void hide();
    bool isShown() const;

    // Title, input region, cursor, layer configuration, window state.
    wayland::LinuxSurface &surface() const;
    const std::shared_ptr<WindowScene> &windowScene() const;
    const std::shared_ptr<Window> &contentWindow() const;

    // Light or dark, from the desktop's setting. Light at first.
    void setAppearance(UserInterfaceStyle style);

    // Follow what is behind the compositor's glass instead, while the compositor tells: dark over dark
    // windows, light over bright ones. Until it does, when it cannot and whenever the host is hidden, the
    // appearance is setAppearance's. Off at first.
    void setAdaptiveAppearance(bool enabled);
    bool adaptiveAppearance() const;
    // The appearance the scene has now.
    UserInterfaceStyle effectiveAppearance() const;
    // Called after the scene took on another appearance, whatever the reason. It must not destroy the host.
    void setEffectiveAppearanceChangedHandler(std::function<void(UserInterfaceStyle)> handler);

    // Off, all glass is UiUi's.
    void setUsesCompositorGlass(bool uses);
    // The material the compositor uses for a view, for example Sheet for a large panel. Otherwise the
    // GlassEffect's style chooses Clear or Regular.
    void setGlassProfile(const std::shared_ptr<VisualEffectView> &view, wayland::GlassProfile profile);

    // The first responder's text or caret changed from outside of an input event.
    void textInputStateDidChange();

    // The window's close button; hides it unless set.
    void setCloseHandler(std::function<void()> handler);
    // The panel's or lock screen's output is gone.
    void setClosedHandler(std::function<void()> handler);
    // Sees every key before the scene. Returning true consumes it.
    void setKeyHandler(std::function<bool(const wayland::KeyInput &)> handler);

    private:
    struct State;

    LinuxHost();
    static std::unique_ptr<LinuxHost>
    create(std::unique_ptr<wayland::LayerTreeOutput> &output, wayland::WaylandApp &app, bool opaque);
    void start(const RootViewControllerFactory &makeRootViewController, wayland::Size size);

    bool surfaceUpdate(wayland::LinuxSurface &, const wayland::FrameInfo &) override;
    void surfaceDidResize(wayland::LinuxSurface &) override;
    void surfaceCloseRequested(wayland::LinuxSurface &) override;
    void surfaceDidClose(wayland::LinuxSurface &) override;
    void surfaceBackdropToneDidChange(wayland::LinuxSurface &) override;
    void surfaceDidHide(wayland::LinuxSurface &) override;
    void surfacePointer(wayland::LinuxSurface &, const wayland::PointerInput &) override;
    void surfaceScroll(wayland::LinuxSurface &, const wayland::ScrollInput &) override;
    void surfaceKey(wayland::LinuxSurface &, const wayland::KeyInput &) override;
    void surfaceTouch(wayland::LinuxSurface &, const wayland::TouchInput &) override;
    void surfaceKeyboardFocus(wayland::LinuxSurface &, bool focused) override;

    std::unique_ptr<State> state_;
};

} // namespace uiui
