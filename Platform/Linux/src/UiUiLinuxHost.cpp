#include "UiUiLinux/UiUiLinuxHost.h"
#include "Diagnostics/Diagnostics.h"
#include "GlassCollector.h"
#include "Vulkan/LayerRenderer.h"
#include "UiUi/Application/Application.h"
#include "UiUi/Configuration/BehaviorSettings/BehaviorSettings.h"
#include "UiUi/Events/InputEvents.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <vector>

namespace uiui {
namespace {
constexpr const char *kLogCategory = "UiUiLinux";
// A wheel notch is 15 axis units, and scrolls about three lines of text.
constexpr double kPointsPerWheelUnit = 3.5;
// Only fingers say when they stop.
constexpr auto kScrollPause = std::chrono::milliseconds(140);
constexpr auto kIdleTrimDelay = std::chrono::milliseconds(150);
constexpr int kMousePointer = -1;

Key keyFor(uint32_t keysym) {
    switch (keysym) {
        case XKB_KEY_Escape:
            return Key::Escape;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            return Key::Return;
        case XKB_KEY_space:
            return Key::Space;
        case XKB_KEY_Tab:
        case XKB_KEY_ISO_Left_Tab:
            return Key::Tab;
        case XKB_KEY_Left:
        case XKB_KEY_KP_Left:
            return Key::Left;
        case XKB_KEY_Right:
        case XKB_KEY_KP_Right:
            return Key::Right;
        case XKB_KEY_Up:
        case XKB_KEY_KP_Up:
            return Key::Up;
        case XKB_KEY_Down:
        case XKB_KEY_KP_Down:
            return Key::Down;
        case XKB_KEY_BackSpace:
        case XKB_KEY_Delete:
        case XKB_KEY_KP_Delete:
            return Key::Delete;
        default:
            return Key::Unknown;
    }
}

ipr::Point toPoint(wayland::Point point) {
    return {point.x, point.y};
}

// A view's exception must not leave through the C callbacks of libwayland.
template <typename Body> void guarded(const char *what, Body &&body) {
    try {
        body();
    } catch (const std::exception &error) {
        IPR_REPORT_ERROR(kLogCategory, what, " failed: ", error.what());
    }
}
} // namespace

struct LinuxHost::State {
    std::shared_ptr<WindowScene> scene = std::make_shared<WindowScene>();
    std::shared_ptr<Window> window = std::make_shared<Window>();
    std::shared_ptr<ViewController> controller;
    ipr::LayerRenderer *renderer = nullptr;
    ipr::vulkan::LayerRenderer *vulkanRenderer = nullptr;
    std::unique_ptr<wayland::LinuxSurface> surface;

    // The desktop's setting, and what the scene has.
    UserInterfaceStyle systemAppearance = UserInterfaceStyle::Light;
    UserInterfaceStyle appearance = UserInterfaceStyle::Light;
    bool adaptiveAppearance = false;
    // Of the surface while it is shown.
    std::optional<wayland::LumenGlassClient::BackdropTone> backdropTone;
    std::function<void(UserInterfaceStyle)> appearanceHandler;
    bool isClosing = false;
    ipr::Size size;
    double scale = 1;
    double lastTarget = 0;

    GlassCollector glass;
    bool usesCompositorGlass = true;

    struct Contact {
        int pointer = 0;
        TouchContact contact;
    };

    std::vector<Contact> contacts;
    uint64_t lastIdentifier = 0;
    double lastInputTime = 0;
    wayland::Point pointer;
    bool isHovering = false;
    std::optional<ScrollFrame> scroll;
    wayland::Timer scrollPause;
    wayland::Timer idleTrim;
    // Keeps the view alive while the surface points at its TextInputClient.
    std::shared_ptr<Responder> textResponder;
    // The text responder while the surface has the keyboard.
    std::shared_ptr<Responder> activeResponder;
    bool hasKeyboard = false;
    bool drawsPointer = false;
    bool textInputPresenceDirty = true;
    bool hasTextInputViews = false;
    wayland::EventLoop &loop;

    std::function<void()> closeHandler;
    std::function<void()> closedHandler;
    std::function<bool(const wayland::KeyInput &)> keyHandler;

    explicit State(wayland::EventLoop &eventLoop)
        : scrollPause(eventLoop, [this] { endScroll(); }),
          idleTrim(eventLoop, [this] { trimIdleRenderer(); }),
          loop(eventLoop) {}

    void trimIdleRenderer() {
        if (vulkanRenderer) {
            vulkanRenderer->trimIdleResources();
        }
    }

    ~State() {
        if (scene && scene->layer()) {
            scene->layer()->removeRenderingObserver(this);
        }
    }

    void wake() const {
        if (surface) {
            surface->requestFrame();
        }
    }

    // Velocities are measured from event times, which must not run backwards.
    double inputTime(double time) {
        lastInputTime = std::max(lastInputTime, time);
        return lastInputTime;
    }

    void applyTraits() {
        TraitCollection traits;
        traits.userInterfaceStyle = appearance;
        traits.userInterfaceLevel = UserInterfaceLevel::Base;
        traits.accessibilityContrast = AccessibilityContrast::Normal;
        traits.displayScale = scale;
        // A small panel is still part of a desktop: only its width is compact.
        traits.userInterfaceIdiom = UserInterfaceIdiom::Pad;
        traits.horizontalSizeClass =
            size.width >= 700 ? UserInterfaceSizeClass::Regular : UserInterfaceSizeClass::Compact;
        traits.verticalSizeClass = UserInterfaceSizeClass::Regular;
        traits.preferredContentSizeCategory = ContentSizeCategory::Large;
        traits.legibilityWeight = LegibilityWeight::Regular;
        traits.layoutDirection =
            Application::userInterfaceLayoutDirection() == UserInterfaceLayoutDirection::RightToLeft
                ? TraitEnvironmentLayoutDirection::RightToLeft
                : TraitEnvironmentLayoutDirection::LeftToRight;
        guarded("Trait update", [&] {
            // All hosts of the process share the fallback; what is behind this one says nothing about them.
            auto fallback = traits;
            fallback.userInterfaceStyle = systemAppearance;
            Application::setBaseFallbackTraitCollection(fallback);
            scene->setTraitCollection(traits);
        });
    }

    // After the desktop's setting, the backdrop or the choice between them changed. False when the scene
    // stays as it is.
    bool updateAppearance() {
        auto next = systemAppearance;
        if (adaptiveAppearance && backdropTone) {
            next = *backdropTone == wayland::LumenGlassClient::BackdropTone::Dark ? UserInterfaceStyle::Dark
                                                                                  : UserInterfaceStyle::Light;
        }
        if (isClosing || next == appearance) {
            return false;
        }
        appearance = next;
        applyTraits();
        if (appearanceHandler) {
            guarded("Appearance handler", [&] { appearanceHandler(next); });
        }
        wake();
        return true;
    }

    void applyGeometry(ipr::Size nextSize, double nextScale) {
        size = nextSize;
        scale = nextScale;
        const ipr::Rect bounds{0, 0, size.width, size.height};
        guarded("Resize", [&] {
            if (controller) {
                controller->view()->setFrame(bounds);
            }
            window->setFrame(bounds);
            scene->setBounds(bounds);
        });
        applyTraits();
        guarded("Resize", [&] { scene->setDisplayCorners(0, bounds); });
    }

    // ---- Input ----

    void sendContact(
        PointerPhase phase,
        int pointer,
        PointerKind kind,
        wayland::Point location,
        uint32_t buttons,
        uint32_t modifiers,
        double time
    ) {
        auto found = std::ranges::find(contacts, pointer, &Contact::pointer);
        if (phase == PointerPhase::Began) {
            if (found != contacts.end()) {
                contacts.erase(found);
            }
            Contact entry;
            entry.pointer = pointer;
            entry.contact.identifier = ++lastIdentifier;
            entry.contact.kind = kind;
            if (kind == PointerKind::Mouse) {
                entry.contact.pathIndex = 0;
            }
            contacts.push_back(entry);
            found = std::prev(contacts.end());
        } else if (found == contacts.end()) {
            return;
        }
        found->contact.phase = phase;
        found->contact.location = toPoint(location);
        TouchesFrame frame;
        frame.timestamp = inputTime(time);
        frame.buttonMask =
            kind == PointerKind::Mouse ? static_cast<EventButtonMask>(buttons) : EventButtonMask::None;
        frame.modifierFlags = static_cast<KeyModifierFlags>(modifiers);
        frame.contacts.reserve(contacts.size());
        for (auto &entry : contacts) {
            if (entry.pointer != pointer) {
                entry.contact.phase = PointerPhase::Moved;
            }
            frame.contacts.push_back(entry.contact);
        }
        if (phase == PointerPhase::Ended || phase == PointerPhase::Cancelled) {
            contacts.erase(found);
        }
        guarded("Touch dispatch", [&] { scene->sendEvent(frame); });
    }

    bool isMouseDown() const {
        return std::ranges::find(contacts, kMousePointer, &Contact::pointer) != contacts.end();
    }

    void hover(const wayland::PointerInput &event, bool exited) {
        pointer = event.location;
        isHovering = !exited;
        HoverFrame frame;
        frame.location = toPoint(event.location);
        frame.exited = exited;
        frame.modifiers = event.modifiers;
        frame.timestamp = inputTime(event.time);
        guarded("Hover dispatch", [&] { scene->dispatchHover(frame); });
    }

    void sendScroll(ScrollFrame frame, InputPhase phase, ipr::Point delta) {
        frame.phase = phase;
        frame.delta = delta;
        guarded("Scroll dispatch", [&] { scene->dispatchScroll(frame); });
    }

    void endScroll() {
        scrollPause.stop();
        if (scroll) {
            scroll->timestamp = inputTime(wayland::monotonicSeconds());
            sendScroll(*std::exchange(scroll, std::nullopt), InputPhase::Ended, {});
            wake();
        }
    }

    // A surface that goes away may not be told that the pointer left it.
    void endHover() {
        if (!isHovering) {
            return;
        }
        wayland::PointerInput event;
        event.location = pointer;
        event.time = wayland::monotonicSeconds();
        hover(event, true);
    }

    void cancelInput() {
        contacts.clear();
        scroll.reset();
        scrollPause.stop();
        guarded("Input cancellation", [&] { scene->cancelAllPointers(); });
    }

    // ---- Text ----

    wayland::TextInputClient *textClient() const {
        return dynamic_cast<wayland::TextInputClient *>(textResponder.get());
    }

    // Follows the first responder; called after everything that can move it or its caret.
    void syncText(bool notifyUnchanged = true) {
        const auto keyWindow = scene->keyWindow();
        auto responder = keyWindow ? keyWindow->firstResponder() : nullptr;
        if (!dynamic_cast<wayland::TextInputClient *>(responder.get())) {
            responder.reset();
        }
        if (responder != textResponder) {
            const auto previous = std::exchange(textResponder, std::move(responder));
            surface->setTextInputClient(textClient());
        } else if (notifyUnchanged && textResponder) {
            surface->textInputStateDidChange();
        }
        syncActiveText();
    }

    void syncActiveText() {
        const auto next = hasKeyboard ? textResponder : nullptr;
        if (next == activeResponder) {
            return;
        }
        const auto previous = std::exchange(activeResponder, next);
        if (auto *client = dynamic_cast<wayland::TextInputClient *>(previous.get())) {
            guarded("Text focus", [&] { client->textInputDidResignActive(); });
        }
        if (auto *client = dynamic_cast<wayland::TextInputClient *>(next.get())) {
            guarded("Text focus", [&] { client->textInputDidBecomeActive(loop); });
        }
    }

    void setHasKeyboard(bool has) {
        hasKeyboard = has;
        syncActiveText();
    }

    static bool subtreeHasTextInput(const View &root) {
        if (dynamic_cast<const wayland::TextInputClient *>(&root) != nullptr) {
            return true;
        }
        const auto client = root.layer();
        const auto outer = root.outermostLayer();
        if (client->sublayers().empty() && (outer == client || outer->sublayers().size() <= 1)) {
            return false;
        }
        for (const auto &child : root.allSubviews()) {
            if (subtreeHasTextInput(*child)) {
                return true;
            }
        }
        return false;
    }

    // The I-beam over text, the arrow elsewhere, unless UiUi draws the pointer itself.
    void updateCursor(wayland::Point location) {
        if (drawsPointer) {
            return;
        }
        if (textInputPresenceDirty) {
            hasTextInputViews = window && subtreeHasTextInput(*window);
            textInputPresenceDirty = false;
        }
        if (!hasTextInputViews) {
            surface->setCursor(wayland::CursorShape::Default);
            return;
        }
        bool overText = false;
        guarded("Hit test", [&] {
            for (auto view = window->hitTest(toPoint(location)); view && !overText; view = view->superview()) {
                overText = dynamic_cast<wayland::TextInputClient *>(view.get()) != nullptr;
            }
        });
        surface->setCursor(overText ? wayland::CursorShape::Text : wayland::CursorShape::Default);
    }

    void inputDidEnd() {
        syncText();
        wake();
    }
};

LinuxHost::LinuxHost() = default;

LinuxHost::~LinuxHost() {
    if (!state_->surface) {
        return; // Its creation threw.
    }
    state_->isClosing = true;
    state_->setHasKeyboard(false);
    state_->surface->setTextInputClient(nullptr);
    // Views learn no more of the pointer: their owner may be half gone.
    state_->isHovering = false;
    // Hides it first, which still calls the delegate.
    state_->surface.reset();
    // The controller goes next, and whoever holds the scene keeps it for longer.
    state_->scene->setDrawnPointerRequestHandler(nullptr);
}

std::unique_ptr<LinuxHost>
LinuxHost::create(std::unique_ptr<wayland::LayerTreeOutput> &output, wayland::WaylandApp &app, bool opaque) {
    BehaviorSettings::setDesktopInteractionEnabled(true);
    auto host = std::unique_ptr<LinuxHost>(new LinuxHost());
    host->state_ = std::make_unique<State>(app.loop());
    auto &state = *host->state_;
    state.renderer = &output->renderer();
    state.vulkanRenderer = dynamic_cast<ipr::vulkan::LayerRenderer *>(state.renderer);
    state.scene->layer()->setBackgroundColor({0, 0, 0, opaque ? 1.0f : 0.0f});
    state.scene->setMediaTimeSource(&wayland::monotonicSeconds);
    // The compositor draws the cursor, which hovers all the same.
    state.scene->setPlatformPointerHovers(true);
    double hz = 60;
    for (const auto &info : app.outputs()) {
        hz = std::max(hz, info.refreshHz);
        state.scale = std::max(state.scale, info.scale);
    }
    state.scene->setMaximumFramesPerSecond(static_cast<int>(std::lround(hz)));
    return host;
}

void LinuxHost::start(const RootViewControllerFactory &makeRootViewController, wayland::Size size) {
    auto &state = *state_;
    state.scene->addWindow(state.window);
    // Until the compositor answers: controllers are built with the traits they most likely get.
    state.applyGeometry({double(size.width), double(size.height)}, state.scale);
    state.scene->setDrawnPointerRequestHandler([&state](bool prefers) {
        state.drawsPointer = prefers;
        state.surface->setCursor(prefers ? wayland::CursorShape::Hidden : wayland::CursorShape::Default);
        state.scene->setDrawsPointer(prefers);
        state.wake();
    });
    state.renderer->setLayer(state.scene->layer());
    state.renderer->setRedrawHandler([&state] { state.wake(); });
    state.scene->layer()->addRenderingObserver(&state, [&state](ipr::Layer &, ipr::LayerChange change) {
        if (change == ipr::LayerChange::Hierarchy || change == ipr::LayerChange::Attachment) {
            state.textInputPresenceDirty = true;
        }
    });
    if (makeRootViewController) {
        state.controller = makeRootViewController();
        if (state.controller) {
            state.window->setRootViewController(state.controller);
            state.controller->view()->setFrame({0, 0, state.size.width, state.size.height});
        }
    }
    state.window->makeKeyAndVisible();
    state.syncText();
}

std::unique_ptr<LinuxHost> LinuxHost::createWindow(
    wayland::WaylandApp &app,
    wayland::ToplevelConfig config,
    std::unique_ptr<wayland::LayerTreeOutput> output,
    const RootViewControllerFactory &makeRootViewController
) {
    auto host = create(output, app, config.opaque);
    const auto size = config.size;
    host->state_->surface =
        wayland::LinuxSurface::createToplevel(app, std::move(config), std::move(output), *host);
    host->start(makeRootViewController, size);
    return host;
}

std::unique_ptr<LinuxHost> LinuxHost::createPanel(
    wayland::WaylandApp &app,
    wayland::LayerConfig config,
    std::unique_ptr<wayland::LayerTreeOutput> output,
    const RootViewControllerFactory &makeRootViewController
) {
    auto host = create(output, app, false);
    auto size = config.size;
    // A stretched panel: its length is the output's.
    for (const auto &info : app.outputs()) {
        if (config.output.empty() || info.name == config.output) {
            size.width = size.width > 0 ? size.width : info.size.width;
            size.height = size.height > 0 ? size.height : info.size.height;
            break;
        }
    }
    host->state_->surface =
        wayland::LinuxSurface::createLayer(app, std::move(config), std::move(output), *host);
    host->start(makeRootViewController, size);
    return host;
}

std::unique_ptr<LinuxHost> LinuxHost::createLockScreen(
    wayland::WaylandApp &app,
    wayland::SessionLock &lock,
    std::string outputName,
    std::unique_ptr<wayland::LayerTreeOutput> output,
    const RootViewControllerFactory &makeRootViewController
) {
    auto host = create(output, app, true);
    host->state_->usesCompositorGlass = false;
    wayland::Size size;
    for (const auto &info : app.outputs()) {
        if (info.name == outputName) {
            size = info.size;
            host->state_->scale = info.scale;
        }
    }
    host->state_->surface = wayland::LinuxSurface::createLockSurface(
        app, lock, std::move(outputName), std::move(output), *host
    );
    host->start(makeRootViewController, size);
    return host;
}

void LinuxHost::show() {
    state_->surface->show();
}

void LinuxHost::hide() {
    state_->surface->hide();
}

bool LinuxHost::isShown() const {
    return state_->surface->isShown();
}

wayland::LinuxSurface &LinuxHost::surface() const {
    return *state_->surface;
}

const std::shared_ptr<WindowScene> &LinuxHost::windowScene() const {
    return state_->scene;
}

const std::shared_ptr<Window> &LinuxHost::contentWindow() const {
    return state_->window;
}

void LinuxHost::setAppearance(UserInterfaceStyle style) {
    if (state_->systemAppearance == style) {
        return;
    }
    state_->systemAppearance = style;
    if (!state_->updateAppearance()) {
        state_->applyTraits(); // The backdrop decides here, but not for views outside of a scene.
    }
}

void LinuxHost::setAdaptiveAppearance(bool enabled) {
    state_->adaptiveAppearance = enabled;
    state_->updateAppearance();
}

bool LinuxHost::adaptiveAppearance() const {
    return state_->adaptiveAppearance;
}

UserInterfaceStyle LinuxHost::effectiveAppearance() const {
    return state_->appearance;
}

void LinuxHost::setEffectiveAppearanceChangedHandler(std::function<void(UserInterfaceStyle)> handler) {
    state_->appearanceHandler = std::move(handler);
}

void LinuxHost::setUsesCompositorGlass(bool uses) {
    state_->usesCompositorGlass = uses;
    state_->wake();
}

void LinuxHost::setGlassProfile(
    const std::shared_ptr<VisualEffectView> &view, wayland::GlassProfile profile
) {
    state_->glass.setProfile(view, profile);
    state_->wake();
}

void LinuxHost::textInputStateDidChange() {
    state_->syncText();
}

void LinuxHost::setCloseHandler(std::function<void()> handler) {
    state_->closeHandler = std::move(handler);
}

void LinuxHost::setClosedHandler(std::function<void()> handler) {
    state_->closedHandler = std::move(handler);
}

void LinuxHost::setKeyHandler(std::function<bool(const wayland::KeyInput &)> handler) {
    state_->keyHandler = std::move(handler);
}

// ---- SurfaceDelegate ----

bool LinuxHost::surfaceUpdate(wayland::LinuxSurface &surface, const wayland::FrameInfo &frame) {
    auto &state = *state_;
    state.lastTarget = std::max(state.lastTarget, frame.timestamp + frame.refreshInterval);
    guarded("Frame", [&] {
        state.scene->update(UpdateInfo{frame.timestamp, state.lastTarget});
        const auto &sublayers = state.scene->layer()->sublayers();
        if (sublayers.size() == 1 && sublayers[0] == state.window->outermostLayer() &&
            state.window->windowScene() == state.scene) {
            state.window->layoutIfNeeded();
        } else {
            for (const auto &window : state.scene->windows()) {
                if (window->windowScene() == state.scene) {
                    window->layoutIfNeeded();
                }
            }
        }
    });
    guarded("Glass update", [&] {
        auto &client = surface.glass();
        const bool available = state.usesCompositorGlass && surface.canUseCompositorGlass() &&
                               client.state() != wayland::LumenGlassClient::State::Unavailable;
        if (available && !surface.isMapped()) {
            client.expectCards(state.glass.collectView(*state.scene, GlassCollector::Include::Invisible));
        }
        if (available) {
            client.setCards(state.glass.collectView(*state.scene));
        } else {
            client.setCards(std::span<const wayland::GlassCard>{});
        }
        state.glass.apply(client);
    });
    state.syncText();
    const bool pending = state.scene->hasPendingUpdates();
    if (state.vulkanRenderer) {
        if (pending) {
            state.idleTrim.stop();
        } else {
            state.idleTrim.start(kIdleTrimDelay);
        }
    }
    return pending;
}

void LinuxHost::surfaceDidResize(wayland::LinuxSurface &surface) {
    const auto size = surface.size();
    state_->applyGeometry({double(size.width), double(size.height)}, surface.scale());
}

void LinuxHost::surfaceCloseRequested(wayland::LinuxSurface &surface) {
    if (state_->closeHandler) {
        state_->closeHandler();
    } else {
        surface.hide();
    }
}

void LinuxHost::surfaceDidClose(wayland::LinuxSurface &) {
    if (state_->closedHandler) {
        state_->closedHandler();
    }
}

void LinuxHost::surfaceBackdropToneDidChange(wayland::LinuxSurface &surface) {
    state_->backdropTone = surface.backdropTone();
    state_->updateAppearance();
}

void LinuxHost::surfaceDidHide(wayland::LinuxSurface &) {
    state_->idleTrim.stop();
    state_->cancelInput();
    state_->endHover();
    state_->setHasKeyboard(false);
    // Whoever draws it the next time is decided before the next first frame.
    // Trim expired entries and transient collector caches while preserving live card IDs/profiles.
    state_->glass.trim();
    // What is behind it the next time is not known yet.
    state_->backdropTone.reset();
    state_->updateAppearance();
}

void LinuxHost::surfacePointer(wayland::LinuxSurface &, const wayland::PointerInput &event) {
    using Kind = wayland::PointerInput::Kind;
    auto &state = *state_;
    const auto send = [&](PointerPhase phase) {
        state.sendContact(
            phase,
            kMousePointer,
            PointerKind::Mouse,
            event.location,
            event.buttons,
            event.modifiers,
            event.time
        );
    };
    const bool wasDown = state.isMouseDown();
    switch (event.kind) {
        case Kind::Press:
            send(wasDown ? PointerPhase::Moved : PointerPhase::Began);
            break;
        case Kind::Release:
            if (event.buttons != 0) {
                send(PointerPhase::Moved);
            } else if (wasDown) {
                send(PointerPhase::Ended);
                state.hover(event, false);
            }
            break;
        case Kind::Enter:
        case Kind::Motion:
            if (wasDown) {
                send(PointerPhase::Moved);
            } else {
                state.hover(event, false);
                state.updateCursor(event.location);
                if (event.kind == Kind::Motion) {
                    state.syncText(false);
                    if (state.scene->hasPendingUpdates()) {
                        state.wake();
                    }
                    return;
                }
            }
            break;
        case Kind::Leave:
            // The compositor keeps a drag on the surface, so a leave with a button down ends it early.
            if (wasDown) {
                send(PointerPhase::Cancelled);
            }
            // The stop of two fingers goes to whatever the pointer is over by then, and without it the scroll
            // would go on here for good. A wheel's has a timer of its own (kScrollPause).
            if (state.scroll && state.scroll->source == ScrollSource::Trackpad) {
                state.endScroll();
            }
            state.hover(event, true);
            break;
    }
    state.inputDidEnd();
}

void LinuxHost::surfaceScroll(wayland::LinuxSurface &, const wayland::ScrollInput &event) {
    using Source = wayland::ScrollInput::Source;
    auto &state = *state_;
    const bool isWheel = event.source == Source::Wheel;
    ScrollFrame frame;
    frame.location = toPoint(event.location);
    frame.timestamp = state.inputTime(event.time);
    frame.source = event.source == Source::Finger ? ScrollSource::Trackpad : ScrollSource::Mouse;
    frame.hasDigitizerSurface = event.source == Source::Finger;
    frame.directionInvertedFromDevice = event.inverted;
    frame.modifiers = event.modifiers;
    // UiUi's delta is how far the content moves.
    const double unit = isWheel ? -kPointsPerWheelUnit : -1;
    const ipr::Point delta{event.delta.x * unit, event.delta.y * unit};
    if (event.stopped) {
        state.endScroll();
        state.inputDidEnd();
        return;
    }
    if (state.scroll && state.scroll->source != frame.source) {
        state.endScroll();
    }
    const bool begins = !state.scroll;
    if (begins && !isWheel) {
        // A continuous Began only places the pan; a wheel's already is its first step.
        state.sendScroll(frame, InputPhase::Began, {});
    }
    state.scroll = frame;
    state.sendScroll(frame, begins && isWheel ? InputPhase::Began : InputPhase::Changed, delta);
    if (event.source != Source::Finger) {
        state.scrollPause.start(kScrollPause);
    }
    state.inputDidEnd();
}

void LinuxHost::surfaceKey(wayland::LinuxSurface &, const wayland::KeyInput &event) {
    auto &state = *state_;
    if (state.keyHandler && state.keyHandler(event)) {
        state.inputDidEnd();
        return;
    }
    if (auto *client = state.textClient()) {
        bool consumed = false;
        guarded("Text key", [&] { consumed = client->handleTextKey(event); });
        if (consumed) {
            state.inputDidEnd();
            return;
        }
    }
    KeyEvent key;
    key.key = keyFor(event.keysym);
    key.pressed = event.pressed;
    key.repeats = event.repeats;
    key.modifiers = event.modifiers;
    key.characters = event.text;
    if (key.key == Key::Escape && key.pressed && !state.contacts.empty()) {
        state.cancelInput();
    }
    bool handled = false;
    guarded("Key dispatch", [&] { handled = state.scene->dispatchKey(key); });
    // Text the input method passed on. A responder that handled the key has done its own insertion.
    constexpr uint32_t shortcut = wayland::ModifierControl | wayland::ModifierAlt | wayland::ModifierLogo;
    if (!handled && event.pressed && !event.text.empty() && !(event.modifiers & shortcut)) {
        state.syncText();
        if (auto *client = state.textClient()) {
            guarded("Text input", [&] { client->commitText(event.text); });
        }
    }
    state.inputDidEnd();
}

void LinuxHost::surfaceTouch(wayland::LinuxSurface &, const wayland::TouchInput &event) {
    using Phase = wayland::TouchInput::Phase;
    const auto phase = event.phase == Phase::Began   ? PointerPhase::Began
                       : event.phase == Phase::Moved ? PointerPhase::Moved
                       : event.phase == Phase::Ended ? PointerPhase::Ended
                                                     : PointerPhase::Cancelled;
    state_->sendContact(phase, event.id, PointerKind::Touch, event.location, 0, event.modifiers, event.time);
    state_->inputDidEnd();
}

void LinuxHost::surfaceKeyboardFocus(wayland::LinuxSurface &, bool focused) {
    state_->setHasKeyboard(focused);
    state_->inputDidEnd();
}

} // namespace uiui
