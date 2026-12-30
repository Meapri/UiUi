#include "LinuxSurfaceState.h"
#include "Seat.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace uiui::wayland {
namespace {
constexpr auto kGPUPollInterval = std::chrono::milliseconds(4);

LinuxSurface::State &self(void *data) {
    return *static_cast<LinuxSurface::State *>(data);
}

constexpr wl_surface_listener surfaceListener{
    .enter = [](void *data, wl_surface *, wl_output *output) { self(data).currentOutput = output; },
    .leave =
        [](void *data, wl_surface *, wl_output *output) {
            if (self(data).currentOutput == output) {
                self(data).currentOutput = nullptr;
            }
        },
    .preferred_buffer_scale =
        [](void *data, wl_surface *, int32_t factor) {
            if (!self(data).fractional) {
                self(data).setPreferredScale(factor);
            }
        },
    .preferred_buffer_transform = [](void *, wl_surface *, uint32_t) {},
};

constexpr wp_fractional_scale_v1_listener fractionalListener{
    [](void *data, wp_fractional_scale_v1 *, uint32_t scale) { self(data).setPreferredScale(scale / 120.0); },
};

constexpr zwlr_layer_surface_v1_listener layerListener{
    [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t width, uint32_t height) {
        auto &state = self(data);
        state.configuredSize = {static_cast<int32_t>(width), static_cast<int32_t>(height)};
        state.didConfigure(serial);
    },
    [](void *data, zwlr_layer_surface_v1 *) { self(data).didClose(); },
};

constexpr ext_session_lock_surface_v1_listener lockListener{
    [](void *data, ext_session_lock_surface_v1 *, uint32_t serial, uint32_t width, uint32_t height) {
        auto &state = self(data);
        state.configuredSize = {static_cast<int32_t>(width), static_cast<int32_t>(height)};
        state.didConfigure(serial);
    },
};

constexpr xdg_surface_listener xdgSurfaceListener{
    [](void *data, xdg_surface *, uint32_t serial) { self(data).didConfigure(serial); },
};

constexpr xdg_toplevel_listener toplevelListener{
    .configure =
        [](void *data, xdg_toplevel *, int32_t width, int32_t height, wl_array *states) {
            auto &state = self(data);
            state.configuredSize = {width, height};
            state.pendingActivated = state.pendingMaximized = state.pendingFullscreen = false;
            const auto *values = static_cast<const uint32_t *>(states->data);
            for (size_t index = 0; index < states->size / sizeof(uint32_t); ++index) {
                state.pendingActivated |= values[index] == XDG_TOPLEVEL_STATE_ACTIVATED;
                state.pendingMaximized |= values[index] == XDG_TOPLEVEL_STATE_MAXIMIZED;
                state.pendingFullscreen |= values[index] == XDG_TOPLEVEL_STATE_FULLSCREEN;
            }
        },
    .close = [](void *data, xdg_toplevel *) { self(data).delegate.surfaceCloseRequested(*self(data).owner); },
    .configure_bounds = [](void *, xdg_toplevel *, int32_t, int32_t) {},
    .wm_capabilities = [](void *, xdg_toplevel *, wl_array *) {},
};

constexpr wl_callback_listener frameListener{
    [](void *data, wl_callback *, uint32_t) {
        auto &state = self(data);
        state.frameCallback.reset();
        state.nextFrameTime = 0;
        ++state.stats.frameCallbacks;
    },
};

constexpr wl_callback_listener glassAnswerListener{
    [](void *data, wl_callback *, uint32_t) {
        self(data).glassAnswer.reset();
        self(data).requestFrame();
    },
};

void validate(const LayerConfig &config) {
    const auto both = [&](uint32_t edges) { return (config.anchors & edges) == edges; };
    if (config.size.width < 0 || config.size.height < 0) {
        throw std::invalid_argument("a layer surface cannot have a negative size");
    }
    if (config.size.width == 0 && !both(AnchorLeft | AnchorRight)) {
        throw std::invalid_argument("a layer surface without a width must be anchored left and right");
    }
    if (config.size.height == 0 && !both(AnchorTop | AnchorBottom)) {
        throw std::invalid_argument("a layer surface without a height must be anchored top and bottom");
    }
}
} // namespace

// ---- Role ----

LinuxSurface::State::State(
    WaylandApp::Impl &appValue,
    std::unique_ptr<VulkanSurfaceOutput> outputValue,
    SurfaceDelegate &delegateValue
)
    : app(appValue), output(std::move(outputValue)), delegate(delegateValue),
      glass([this] { requestFrame(); }),
      // A tick without a drawing: pump finds nextFrameTime in the past.
      paceTimer(app.loop, [] {}), pollTimer(app.loop, [this] {
          output->pollCompletedWork();
          if (output->needsRedraw()) {
              requestFrame();
          }
          // One-shot timer: already disarmed by the kernel; only re-arm if work is still pending.
          if (output->hasPendingWork()) {
              pollTimer.start(kGPUPollInterval);
          }
      }) {
    glass.backdropToneDidChange_ = [this] { delegate.surfaceBackdropToneDidChange(*owner); };
    app.surfaces.push_back(this);
}

LinuxSurface::State::~State() {
    destroyRole();
    std::erase(app.surfaces, this);
    if (lock) {
        std::erase(lock->surfaces, this);
    }
}

void LinuxSurface::State::createRole() {
    surface.reset(wl_compositor_create_surface(app.compositor));
    wl_surface_add_listener(surface.get(), &surfaceListener, this);
    if (app.viewporter && app.fractionalScale) {
        viewport.reset(wp_viewporter_get_viewport(app.viewporter, surface.get()));
        fractional.reset(
            wp_fractional_scale_manager_v1_get_fractional_scale(app.fractionalScale, surface.get())
        );
        wp_fractional_scale_v1_add_listener(fractional.get(), &fractionalListener, this);
    }
    // Mostly right, and then the first buffer is already the final one.
    if (preferredScale == 0) {
        const double expected = app.expectedScale(isLayer ? layer.output : lockOutput);
        preferredScale = fractional ? expected : std::ceil(expected);
    }
    if (isLayer) {
        layerSurface.reset(zwlr_layer_shell_v1_get_layer_surface(
            app.layerShell,
            surface.get(),
            layer.output.empty() ? nullptr : app.outputNamed(layer.output),
            static_cast<uint32_t>(layer.layer),
            layer.nameSpace.c_str()
        ));
        zwlr_layer_surface_v1_add_listener(layerSurface.get(), &layerListener, this);
    } else if (isLock) {
        lockSurface.reset(
            ext_session_lock_v1_get_lock_surface(lock->lock, surface.get(), app.outputNamed(lockOutput))
        );
        ext_session_lock_surface_v1_add_listener(lockSurface.get(), &lockListener, this);
    } else {
        xdgSurface.reset(xdg_wm_base_get_xdg_surface(app.windowManager(), surface.get()));
        xdg_surface_add_listener(xdgSurface.get(), &xdgSurfaceListener, this);
        xdgToplevel.reset(xdg_surface_get_toplevel(xdgSurface.get()));
        xdg_toplevel_add_listener(xdgToplevel.get(), &toplevelListener, this);
        if (app.decorations) {
            decoration.reset(
                zxdg_decoration_manager_v1_get_toplevel_decoration(app.decorations, xdgToplevel.get())
            );
        }
    }
    inputRegionDirty = inputRegion.has_value();
    attachGlass();
}

void LinuxSurface::State::destroyRole() {
    hide();
    if (!surface) {
        return;
    }
    if (app.seat) {
        app.seat->forget(*this);
    }
    glass.detach();
    decoration.reset();
    xdgToplevel.reset();
    xdgSurface.reset();
    layerSurface.reset();
    lockSurface.reset();
    fractional.reset();
    viewport.reset();
    surface.reset();
    currentOutput = nullptr;
}

void LinuxSurface::State::attachGlass() {
    // The plugin refuses windows and the layers below them.
    if (app.glass && surface && isLayer && layer.layer >= Layer::Top) {
        glass.attach(app.glass, surface.get());
    }
}

void LinuxSurface::State::sendLayerState() {
    auto *role = layerSurface.get();
    zwlr_layer_surface_v1_set_size(
        role, static_cast<uint32_t>(layer.size.width), static_cast<uint32_t>(layer.size.height)
    );
    zwlr_layer_surface_v1_set_anchor(role, layer.anchors);
    zwlr_layer_surface_v1_set_exclusive_zone(role, layer.exclusiveZone);
    zwlr_layer_surface_v1_set_margin(
        role, layer.margins.top, layer.margins.right, layer.margins.bottom, layer.margins.left
    );
    const auto version = zwlr_layer_surface_v1_get_version(role);
    auto keyboard = layer.keyboard;
    if (keyboard == KeyboardInteractivity::OnDemand &&
        version < ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND_SINCE_VERSION) {
        keyboard = KeyboardInteractivity::Exclusive;
    }
    zwlr_layer_surface_v1_set_keyboard_interactivity(role, static_cast<uint32_t>(keyboard));
    if (version >= ZWLR_LAYER_SURFACE_V1_SET_LAYER_SINCE_VERSION) {
        zwlr_layer_surface_v1_set_layer(role, static_cast<uint32_t>(layer.layer));
    }
}

// Everything, on every map: unmapping resets a toplevel.
void LinuxSurface::State::sendToplevelState() {
    auto *role = xdgToplevel.get();
    xdg_toplevel_set_title(role, toplevel.title.c_str());
    if (!toplevel.appId.empty()) {
        xdg_toplevel_set_app_id(role, toplevel.appId.c_str());
    }
    xdg_toplevel_set_min_size(role, toplevel.minimumSize.width, toplevel.minimumSize.height);
    xdg_toplevel_set_max_size(role, toplevel.maximumSize.width, toplevel.maximumSize.height);
    if (decoration) {
        zxdg_toplevel_decoration_v1_set_mode(decoration.get(), ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
}

// ---- Mapping ----

void LinuxSurface::State::show() {
    if (shown || (isLock && !(lock && lock->accepts(*this)))) {
        return;
    }
    if (!surface) {
        createRole();
    }
    shown = true;
    configured = false;
    sizeDirty = true;
    frameWanted = true;
    moving = false;
    nextFrameTime = 0;
    if (isLock) {
        return; // Its role already asked for the first configure.
    }
    if (isLayer) {
        sendLayerState();
    } else {
        sendToplevelState();
    }
    // Without a buffer: asks for the first configure.
    commitState();
}

void LinuxSurface::State::hide() {
    if (!shown) {
        return;
    }
    shown = false;
    frameCallback.reset();
    glassAnswer.reset();
    paceTimer.stop();
    pollTimer.stop();
    if (app.seat) {
        app.seat->surfaceWillUnmap(*this);
    }
    glass.sendClearForHide(); // Also forgets a question that was not answered yet.
    if (isLock) {
        // Unmaps it. A commit without a buffer would be a protocol error.
        lockSurface.reset();
    } else if (mapped) {
        wl_surface_attach(surface.get(), nullptr, 0, 0);
    }
    if (!isLock && (configured || mapped)) {
        // Also takes back an initial commit that was answered but never drawn.
        commitState();
    }
    // The buffer is off the screen before its memory goes away.
    wl_display_flush(app.display);
    mapped = false;
    configured = false;
    configureSerial.reset();
    activated = maximized = fullscreen = false;
    if (output->isAttached()) {
        output->detachWayland();
    }
    if (isLock) {
        // The next lock surface needs a wl_surface that never had a buffer.
        destroyRole();
    }
    delegate.surfaceDidHide(*owner);
}

void LinuxSurface::State::didClose() {
    destroyRole();
    delegate.surfaceDidClose(*owner);
}

void LinuxSurface::State::didConfigure(uint32_t serial) {
    if (!shown) {
        return; // Of a mapping that hide already ended.
    }
    configured = true;
    configureSerial = serial;
}

void LinuxSurface::State::setPreferredScale(double value) {
    if (value > 0 && value != preferredScale) {
        preferredScale = value;
        sizeDirty = true;
        requestFrame();
    }
}

// ---- Frames ----

void LinuxSurface::State::requestFrame() {
    if (!inFrame) {
        frameWanted = true;
    }
}

void LinuxSurface::State::pump() {
    if (!shown || !configured || glassAnswer) {
        return;
    }
    const bool mayDraw = configureSerial.has_value() || (frameWanted && !frameCallback);
    if (!mayDraw) {
        if (stateDirty) {
            applyRegions();
            commitState();
        }
        return;
    }
    const double now = monotonicSeconds();
    // A configure is answered at once, even while the surface is covered and gets no frame events.
    if (configureSerial || now >= nextFrameTime) {
        drawFrame(now);
        if (!shown) {
            return;
        }
    } else if (stateDirty) {
        applyRegions();
        commitState();
    }
    // The next frame has no event to wait for.
    if (frameWanted && !frameCallback && !paceTimer.isActive()) {
        const double wait = std::max(nextFrameTime - monotonicSeconds(), 0.0);
        paceTimer.start(Nanoseconds(std::max<long long>(std::llround(wait * 1e9), 1)));
    }
}

void LinuxSurface::State::applyConfigure() {
    if (configureSerial) {
        if (isLayer) {
            zwlr_layer_surface_v1_ack_configure(layerSurface.get(), *configureSerial);
        } else if (isLock) {
            ext_session_lock_surface_v1_ack_configure(lockSurface.get(), *configureSerial);
        } else {
            xdg_surface_ack_configure(xdgSurface.get(), *configureSerial);
        }
        configureSerial.reset();
        const Size fallback = isLayer ? layer.size : (size.width > 0 ? size : toplevel.size);
        const Size next{
            configuredSize.width > 0 ? configuredSize.width : std::max(fallback.width, 1),
            configuredSize.height > 0 ? configuredSize.height : std::max(fallback.height, 1),
        };
        sizeDirty |= next != size;
        size = next;
        if (activated != pendingActivated || maximized != pendingMaximized ||
            fullscreen != pendingFullscreen) {
            activated = pendingActivated;
            maximized = pendingMaximized;
            fullscreen = pendingFullscreen;
            delegate.surfaceStateDidChange(*owner);
        }
    }
    if (!sizeDirty) {
        return;
    }
    sizeDirty = false;
    scale = preferredScale;
    // fractional-scale-v1: round half away from zero.
    pixelSize = {
        static_cast<int32_t>(std::lround(size.width * scale)),
        static_cast<int32_t>(std::lround(size.height * scale)),
    };
    if (viewport) {
        wp_viewport_set_destination(viewport.get(), size.width, size.height);
    } else {
        wl_surface_set_buffer_scale(surface.get(), static_cast<int32_t>(scale));
    }
    if (isLock || (!isLayer && toplevel.opaque)) {
        wl_region *region = wl_compositor_create_region(app.compositor);
        wl_region_add(region, 0, 0, size.width, size.height);
        wl_surface_set_opaque_region(surface.get(), region);
        wl_region_destroy(region);
    }
    if (!output->isAttached()) {
        output->attachWayland(app.display, surface.get(), pixelSize.width, pixelSize.height);
    } else {
        output->resizeWayland(pixelSize.width, pixelSize.height);
    }
    output->setRenderScale(scale);
    output->setNeedsRedraw();
    delegate.surfaceDidResize(*owner);
}

void LinuxSurface::State::applyRegions() {
    if (!inputRegionDirty) {
        return;
    }
    inputRegionDirty = false;
    if (!inputRegion) {
        wl_surface_set_input_region(surface.get(), nullptr);
        return;
    }
    wl_region *region = wl_compositor_create_region(app.compositor);
    for (const auto &rect : *inputRegion) {
        const auto left = static_cast<int32_t>(std::floor(rect.x));
        const auto top = static_cast<int32_t>(std::floor(rect.y));
        const auto right = static_cast<int32_t>(std::ceil(rect.x + rect.width));
        const auto bottom = static_cast<int32_t>(std::ceil(rect.y + rect.height));
        if (right > left && bottom > top) {
            wl_region_add(region, left, top, right - left, bottom - top);
        }
    }
    wl_surface_set_input_region(surface.get(), region);
    wl_region_destroy(region);
}

void LinuxSurface::State::commitState() {
    if (isLock && !mapped) {
        return; // A protocol error without a buffer: the state waits for the first one.
    }
    wl_surface_commit(surface.get());
    stateDirty = false;
    ++stats.stateCommits;
}

void LinuxSurface::State::drawFrame(double now) {
    paceTimer.stop();
    const double interval = app.refreshInterval(currentOutput);
    const bool acknowledges = configureSerial.has_value();

    // Whatever asks for a frame up to here is part of this one.
    inFrame = true;
    applyConfigure();
    const bool more = delegate.surfaceUpdate(*owner, {now, interval, !moving});
    inFrame = false;
    if (!shown) {
        return; // The delegate hid the surface.
    }
    if (glass.sendPrepare(size.width, size.height)) {
        // Drawn now, the frame would show the client's glass for a moment. The answer is a round trip away, and
        // the sync comes back even without one. Everything else this frame would commit waits with it.
        glassAnswer.reset(wl_display_sync(app.display));
        wl_callback_add_listener(glassAnswer.get(), &glassAnswerListener, this);
        frameWanted = true;
        stateDirty |= acknowledges;
        return;
    }
    frameWanted = false;
    moving = more;
    nextFrameTime = now + interval;
    ++stats.updates;

    // The glass changed hands: the client's own has to go or come back in this very frame.
    const bool compositorGlass = glass.state() == LumenGlassClient::State::Active;
    if (std::exchange(drewWithCompositorGlass, compositorGlass) != compositorGlass) {
        output->setNeedsRedraw();
    }
    const bool draws = output->isAttached() && output->needsRedraw();
    const bool sendsGlass = mapped || draws ? glass.isDue(size.width, size.height) : false;
    if (draws || sendsGlass || stateDirty || acknowledges) {
        // Only something that moves needs to know when the frame was shown. The callback also marks the
        // commit a glass request belongs to.
        frameCallback.reset();
        if (draws && (more || sendsGlass)) {
            frameCallback.reset(wl_surface_frame(surface.get()));
            wl_callback_add_listener(frameCallback.get(), &frameListener, this);
        }
        applyRegions();
        if (sendsGlass) {
            glass.sendBeforeCommit(size.width, size.height);
        }
        inFrame = true;
        const bool presented = draws && output->renderAndPresent();
        inFrame = false;
        if (presented) {
            stateDirty = false;
            ++stats.presents;
            if (!std::exchange(mapped, true) && app.seat) {
                app.seat->surfaceDidMap(*this);
            }
        } else {
            // Its callback would wait for a frame that may never be shown.
            frameCallback.reset();
            commitState();
            if (!mapped) {
                glass.commitWasLost();
            }
        }
        frameWanted |= output->isAttached() && output->needsRedraw();
    }
    // Moving without a drawing (a pending long press) keeps ticking on the timer.
    frameWanted |= more;
    if (output->hasPendingWork()) {
        if (!pollTimer.isActive()) {
            pollTimer.start(kGPUPollInterval);
        }
    } else if (pollTimer.isActive()) {
        pollTimer.stop();
    }
}

// ---- LinuxSurface ----

void SurfaceDelegate::surfaceCloseRequested(LinuxSurface &surface) {
    surface.hide();
}

LinuxSurface::LinuxSurface(std::unique_ptr<State> state) : state_(std::move(state)) {
    state_->owner = this;
}

LinuxSurface::~LinuxSurface() = default;

std::unique_ptr<LinuxSurface> LinuxSurface::createToplevel(
    WaylandApp &app,
    ToplevelConfig config,
    std::unique_ptr<VulkanSurfaceOutput> output,
    SurfaceDelegate &delegate
) {
    if (!app.impl_->windowManager()) {
        throw std::runtime_error("the compositor has no xdg_wm_base");
    }
    auto state = std::make_unique<State>(*app.impl_, std::move(output), delegate);
    state->toplevel = std::move(config);
    return std::unique_ptr<LinuxSurface>(new LinuxSurface(std::move(state)));
}

std::unique_ptr<LinuxSurface> LinuxSurface::createLayer(
    WaylandApp &app,
    LayerConfig config,
    std::unique_ptr<VulkanSurfaceOutput> output,
    SurfaceDelegate &delegate
) {
    validate(config);
    if (!app.impl_->layerShell) {
        throw std::runtime_error("the compositor has no zwlr_layer_shell_v1");
    }
    auto state = std::make_unique<State>(*app.impl_, std::move(output), delegate);
    state->isLayer = true;
    state->layer = std::move(config);
    return std::unique_ptr<LinuxSurface>(new LinuxSurface(std::move(state)));
}

std::unique_ptr<LinuxSurface> LinuxSurface::createLockSurface(
    WaylandApp &app,
    SessionLock &lock,
    std::string outputName,
    std::unique_ptr<VulkanSurfaceOutput> output,
    SurfaceDelegate &delegate
) {
    if (!app.impl_->outputNamed(outputName)) {
        throw std::invalid_argument("no output is named \"" + outputName + '"');
    }
    auto state = std::make_unique<State>(*app.impl_, std::move(output), delegate);
    state->isLock = true;
    state->lockOutput = std::move(outputName);
    state->lock = lock.impl_.get();
    state->lock->surfaces.push_back(state.get());
    return std::unique_ptr<LinuxSurface>(new LinuxSurface(std::move(state)));
}

void LinuxSurface::show() {
    state_->show();
}

void LinuxSurface::hide() {
    state_->hide();
}

bool LinuxSurface::isShown() const {
    return state_->shown;
}

bool LinuxSurface::isMapped() const {
    return state_->mapped;
}

void LinuxSurface::requestFrame() {
    state_->requestFrame();
}

Size LinuxSurface::size() const {
    return state_->size;
}

double LinuxSurface::scale() const {
    return state_->scale;
}

Size LinuxSurface::pixelSize() const {
    return state_->pixelSize;
}

VulkanSurfaceOutput &LinuxSurface::output() const {
    return *state_->output;
}

LumenGlassClient &LinuxSurface::glass() const {
    return state_->glass;
}

bool LinuxSurface::canUseCompositorGlass() const {
    return state_->isLayer && state_->layer.layer >= Layer::Top;
}

void LinuxSurface::setBackdropToneHandler(LumenGlassClient::BackdropToneHandler handler) {
    state_->glass.setBackdropToneHandler(std::move(handler));
}

std::optional<LumenGlassClient::BackdropTone> LinuxSurface::backdropTone() const {
    return state_->glass.backdropTone();
}

void LinuxSurface::setInputRegion(std::optional<std::vector<Rect>> region) {
    if (region == state_->inputRegion) {
        return;
    }
    state_->inputRegion = std::move(region);
    state_->inputRegionDirty = true;
    state_->stateDirty = true;
}

void LinuxSurface::setCursor(CursorShape shape) {
    if (state_->cursor != shape) {
        state_->cursor = shape;
        if (state_->app.seat) {
            state_->app.seat->cursorDidChange(*state_);
        }
    }
}

void LinuxSurface::setTextInputClient(TextInputClient *client) {
    if (state_->isLock) {
        return; // No input method ever sees a password: the text input stays disabled.
    }
    if (state_->textInput != client) {
        state_->textInput = client;
        if (state_->app.seat) {
            state_->app.seat->textClientDidChange(*state_);
        }
    }
}

void LinuxSurface::textInputStateDidChange() {
    if (state_->app.seat) {
        state_->app.seat->textStateDidChange(*state_);
    }
}

void LinuxSurface::setTitle(std::string title) {
    state_->toplevel.title = std::move(title);
    if (state_->xdgToplevel) {
        xdg_toplevel_set_title(state_->xdgToplevel.get(), state_->toplevel.title.c_str());
    }
}

void LinuxSurface::setMaximized(bool maximized) {
    if (auto *role = state_->xdgToplevel.get()) {
        maximized ? xdg_toplevel_set_maximized(role) : xdg_toplevel_unset_maximized(role);
    }
}

void LinuxSurface::setFullscreen(bool fullscreen) {
    if (auto *role = state_->xdgToplevel.get()) {
        fullscreen ? xdg_toplevel_set_fullscreen(role, nullptr) : xdg_toplevel_unset_fullscreen(role);
    }
}

void LinuxSurface::minimize() {
    if (state_->xdgToplevel) {
        xdg_toplevel_set_minimized(state_->xdgToplevel.get());
    }
}

void LinuxSurface::startMove() {
    if (const auto &seat = state_->app.seat; seat && state_->xdgToplevel) {
        xdg_toplevel_move(state_->xdgToplevel.get(), seat->seat(), seat->pressSerial());
    }
}

void LinuxSurface::startResize(uint32_t edges) {
    // xdg_toplevel.resize_edge has the values of zwlr_layer_surface_v1.anchor.
    if (const auto &seat = state_->app.seat; seat && state_->xdgToplevel) {
        xdg_toplevel_resize(state_->xdgToplevel.get(), seat->seat(), seat->pressSerial(), edges);
    }
}

bool LinuxSurface::isActivated() const {
    return state_->activated;
}

bool LinuxSurface::isMaximized() const {
    return state_->maximized;
}

bool LinuxSurface::isFullscreen() const {
    return state_->fullscreen;
}

void LinuxSurface::setLayerConfig(LayerConfig config) {
    validate(config);
    if (!state_->isLayer) {
        throw std::invalid_argument("not a layer surface");
    }
    auto &state = *state_;
    if (config == state.layer) {
        return;
    }
    const bool glassChanges = (config.layer >= Layer::Top) != (state.layer.layer >= Layer::Top);
    const bool recreates = config.nameSpace != state.layer.nameSpace || config.output != state.layer.output;
    const bool shown = state.shown;
    if (recreates) {
        state.destroyRole();
    }
    state.layer = std::move(config);
    if (recreates) {
        if (shown) {
            state.show();
        }
        return;
    }
    if (glassChanges) {
        state.glass.detach();
        state.attachGlass();
    }
    if (shown) {
        // A new size comes back as a configure.
        state.sendLayerState();
        state.stateDirty = true;
    }
}

const LayerConfig &LinuxSurface::layerConfig() const {
    return state_->layer;
}

const LinuxSurface::Stats &LinuxSurface::stats() const {
    return state_->stats;
}

// ---- Panels ----

namespace panels {
namespace {
constexpr int32_t kEdge = 8;
}

LayerConfig bar(int32_t height) {
    return {
        .nameSpace = "os-bar",
        .output = {},
        .layer = Layer::Top,
        .anchors = AnchorTop | AnchorLeft | AnchorRight,
        .size = {0, height},
        .exclusiveZone = height,
        .margins = {},
        .keyboard = KeyboardInteractivity::None,
    };
}

static LayerConfig panel(
    const char *name,
    Layer layer,
    uint32_t anchors,
    Size size,
    Margins margins,
    KeyboardInteractivity keyboard
) {
    return {
        .nameSpace = name,
        .output = {},
        .layer = layer,
        .anchors = anchors,
        .size = size,
        .exclusiveZone = 0,
        .margins = margins,
        .keyboard = keyboard,
    };
}

LayerConfig startMenu(Size size) {
    return panel(
        "os-start-menu",
        Layer::Top,
        AnchorTop | AnchorLeft,
        size,
        {kEdge, 0, 0, kEdge},
        KeyboardInteractivity::OnDemand
    );
}

LayerConfig controlCenter(Size size) {
    return panel(
        "os-control-center",
        Layer::Top,
        AnchorTop | AnchorRight,
        size,
        {kEdge, kEdge, 0, 0},
        KeyboardInteractivity::OnDemand
    );
}

LayerConfig osd(Size size) {
    return panel("os-osd", Layer::Overlay, AnchorBottom, size, {0, 0, 96, 0}, KeyboardInteractivity::None);
}

LayerConfig notifications(Size size) {
    return panel(
        "os-notifications",
        Layer::Overlay,
        AnchorTop | AnchorRight,
        size,
        {kEdge, kEdge, 0, 0},
        KeyboardInteractivity::None
    );
}

LayerConfig bubbles(Size size) {
    return panel("os-bubbles", Layer::Overlay, AnchorRight, size, {}, KeyboardInteractivity::None);
}

LayerConfig windowControls(Size size) {
    return panel(
        "os-window-controls", Layer::Overlay, AnchorTop | AnchorLeft, size, {}, KeyboardInteractivity::None
    );
}

LayerConfig quickAgent(Size size) {
    return panel(
        "os-quick-agent", Layer::Overlay, AnchorTop, size, {160, 0, 0, 0}, KeyboardInteractivity::Exclusive
    );
}

LayerConfig agentHub(Size size) {
    return panel("os-agent-hub", Layer::Overlay, AnchorNone, size, {}, KeyboardInteractivity::OnDemand);
}
} // namespace panels

} // namespace uiui::wayland
