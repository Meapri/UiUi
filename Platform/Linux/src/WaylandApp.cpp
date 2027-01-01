#include "WaylandAppImpl.h"
#include "LinuxSurfaceState.h"
#include "Seat.h"
#include <poll.h>
#include <sys/epoll.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <utility>

namespace uiui::wayland {
namespace {
template <typename T>
void bind(T *&target, wl_registry *registry, uint32_t name, const wl_interface &interface, uint32_t version) {
    if (!target) {
        target = static_cast<T *>(wl_registry_bind(registry, name, &interface, version));
    }
}

constexpr wl_registry_listener registryListener{
    [](void *data, wl_registry *, uint32_t name, const char *interface, uint32_t version) {
        static_cast<WaylandApp::Impl *>(data)->global(name, interface, version);
    },
    [](void *data, wl_registry *, uint32_t name) {
        static_cast<WaylandApp::Impl *>(data)->globalRemoved(name);
    },
};

constexpr wl_output_listener outputListener{
    [](void *data,
       wl_output *,
       int32_t,
       int32_t,
       int32_t,
       int32_t,
       int32_t,
       const char *,
       const char *,
       int32_t transform) { static_cast<Output *>(data)->turned = transform & WL_OUTPUT_TRANSFORM_90; },
    [](void *data, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
        if (flags & WL_OUTPUT_MODE_CURRENT) {
            auto &info = static_cast<Output *>(data)->info;
            info.pixelSize = {width, height};
            if (refresh > 0) {
                info.refreshHz = refresh / 1000.0;
            }
        }
    },
    [](void *data, wl_output *) {
        auto &output = *static_cast<Output *>(data);
        const auto *app = output.app;
        if (output.logical && output.info.size.width > 0) {
            const auto pixels = output.turned ? output.info.pixelSize.height : output.info.pixelSize.width;
            // The logical size is rounded to whole points; scales are multiples of 1/120.
            output.info.scale = std::round(120.0 * pixels / output.info.size.width) / 120;
        }
        if (app->outputsChanged) {
            app->outputsChanged();
        }
    },
    [](void *data, wl_output *, int32_t factor) {
        if (auto &output = *static_cast<Output *>(data); !output.logical) {
            output.info.scale = factor;
        }
    },
    [](void *data, wl_output *, const char *name) { static_cast<Output *>(data)->info.name = name; },
    [](void *data, wl_output *, const char *text) { static_cast<Output *>(data)->info.description = text; },
};

constexpr zxdg_output_v1_listener logicalListener{
    [](void *data, zxdg_output_v1 *, int32_t x, int32_t y) {
        static_cast<Output *>(data)->info.position = {double(x), double(y)};
    },
    [](void *data, zxdg_output_v1 *, int32_t width, int32_t height) {
        static_cast<Output *>(data)->info.size = {width, height};
    },
    [](void *, zxdg_output_v1 *) {},
    [](void *, zxdg_output_v1 *, const char *) {},
    [](void *, zxdg_output_v1 *, const char *) {},
};

constexpr wl_callback_listener farewellListener{
    [](void *data, wl_callback *, uint32_t) { static_cast<WaylandApp::Impl *>(data)->dropGlass(); },
};

constexpr xdg_wm_base_listener wmBaseListener{
    [](void *, xdg_wm_base *wmBase, uint32_t serial) { xdg_wm_base_pong(wmBase, serial); },
};

void release(const Output &described) {
    if (described.logical) {
        zxdg_output_v1_destroy(described.logical);
    }
    wl_output *output = described.output;
    if (wl_output_get_version(output) >= WL_OUTPUT_RELEASE_SINCE_VERSION) {
        wl_output_release(output);
    } else {
        wl_output_destroy(output);
    }
}
} // namespace

void WaylandApp::Impl::global(uint32_t name, const char *interface, uint32_t version) {
    const auto is = [&](const wl_interface &candidate) {
        return std::strcmp(interface, candidate.name) == 0;
    };
    if (is(wl_compositor_interface)) {
        bind(compositor, registry, name, wl_compositor_interface, std::min(version, 6u));
    } else if (is(wl_seat_interface) && !seat) {
        auto *object = static_cast<wl_seat *>(
            wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 9u))
        );
        seatName = name;
        seat = std::make_unique<Seat>(*this, object);
        seat->bindExtensions();
    } else if (is(wl_output_interface)) {
        auto &output = outputs.emplace_back();
        output.app = this;
        output.globalName = name;
        output.output = static_cast<wl_output *>(
            wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 4u))
        );
        wl_output_add_listener(output.output, &outputListener, &output);
        describe(output);
    } else if (is(zxdg_output_manager_v1_interface)) {
        bind(xdgOutput, registry, name, zxdg_output_manager_v1_interface, std::min(version, 3u));
        for (auto &output : outputs) {
            describe(output);
        }
    } else if (is(wp_viewporter_interface)) {
        bind(viewporter, registry, name, wp_viewporter_interface, 1);
    } else if (is(wp_fractional_scale_manager_v1_interface)) {
        bind(fractionalScale, registry, name, wp_fractional_scale_manager_v1_interface, 1);
    } else if (is(zwlr_layer_shell_v1_interface)) {
        bind(layerShell, registry, name, zwlr_layer_shell_v1_interface, std::min(version, 4u));
    } else if (is(zxdg_decoration_manager_v1_interface)) {
        bind(decorations, registry, name, zxdg_decoration_manager_v1_interface, 1);
    } else if (is(wp_cursor_shape_manager_v1_interface)) {
        bind(cursorShape, registry, name, wp_cursor_shape_manager_v1_interface, 1);
        if (seat) {
            seat->bindExtensions();
        }
    } else if (is(zwp_text_input_manager_v3_interface)) {
        bind(textInput, registry, name, zwp_text_input_manager_v3_interface, 1);
        if (seat) {
            seat->bindExtensions();
        }
    } else if (is(ext_session_lock_manager_v1_interface)) {
        bind(sessionLock, registry, name, ext_session_lock_manager_v1_interface, 1);
    } else if (is(xdg_wm_base_interface)) {
        wmBaseName = name;
        wmBaseVersion = std::min(version, 6u);
    } else if (is(lumen_glass_manager_v1_interface)) {
        // A plugin reload may announce the new global before the old one's removal was seen.
        if (glass) {
            dropGlass();
        }
        glassName = name;
        bind(glass, registry, name, lumen_glass_manager_v1_interface, std::min(version, 2u));
        for (auto *surface : surfaces) {
            surface->attachGlass();
        }
    }
}

void WaylandApp::Impl::describe(Output &output) {
    if (xdgOutput && !output.logical) {
        output.logical = zxdg_output_manager_v1_get_xdg_output(xdgOutput, output.output);
        zxdg_output_v1_add_listener(output.logical, &logicalListener, &output);
    }
}

double WaylandApp::Impl::expectedScale(const std::string &outputName) const {
    if (outputs.empty()) {
        return 1;
    }
    const auto found =
        std::ranges::find_if(outputs, [&](const Output &o) { return o.info.name == outputName; });
    return (found != outputs.end() ? *found : outputs.front()).info.scale;
}

void WaylandApp::Impl::dropGlass() {
    glassFarewell.reset();
    for (auto *surface : surfaces) {
        surface->glass.detach();
    }
    if (glass) {
        lumen_glass_manager_v1_destroy(std::exchange(glass, nullptr));
    }
}

void WaylandApp::Impl::globalRemoved(uint32_t name) {
    if (glass && name == glassName) {
        glassFarewell.reset(wl_display_sync(display));
        wl_callback_add_listener(glassFarewell.get(), &farewellListener, this);
        return;
    }
    if (seat && name == seatName) {
        seat.reset();
        return;
    }
    const auto found = std::ranges::find(outputs, name, &Output::globalName);
    if (found != outputs.end()) {
        for (auto *surface : surfaces) {
            if (surface->currentOutput == found->output) {
                surface->currentOutput = nullptr;
            }
        }
        // A lock surface belongs to its output.
        const auto current = surfaces;
        for (auto *surface : current) {
            if (std::ranges::find(surfaces, surface) != surfaces.end() && surface->lockSurface &&
                surface->lockOutput == found->info.name) {
                surface->didClose();
            }
        }
        release(*found);
        outputs.erase(found);
        if (outputsChanged) {
            outputsChanged();
        }
    }
}

xdg_wm_base *WaylandApp::Impl::windowManager() {
    if (!wmBase && wmBaseName != 0) {
        bind(wmBase, registry, wmBaseName, xdg_wm_base_interface, wmBaseVersion);
        xdg_wm_base_add_listener(wmBase, &wmBaseListener, nullptr);
    }
    return wmBase;
}

wl_output *WaylandApp::Impl::outputNamed(const std::string &name) const {
    const auto found = std::ranges::find_if(outputs, [&](const Output &o) { return o.info.name == name; });
    return found != outputs.end() ? found->output : nullptr;
}

double WaylandApp::Impl::refreshInterval(wl_output *output) const {
    double hz = 0;
    for (const auto &candidate : outputs) {
        // Before the surface enters an output, the fastest one: drawing early is better than late.
        if (candidate.output == output) {
            return 1 / candidate.info.refreshHz;
        }
        hz = std::max(hz, candidate.info.refreshHz);
    }
    return 1 / (hz > 0 ? hz : 60);
}

// ---- The connection's part of a loop pass ----

void WaylandApp::Impl::connectionLost() {
    if (!error.empty()) {
        return;
    }
    const wl_interface *interface = nullptr;
    uint32_t object = 0;
    const int code = wl_display_get_error(display);
    if (code == EPROTO) {
        const uint32_t protocolCode = wl_display_get_protocol_error(display, &interface, &object);
        error = "protocol error " + std::to_string(protocolCode) + " on " +
                (interface ? interface->name : "unknown") + '#' + std::to_string(object);
    } else {
        error = std::strerror(code != 0 ? code : EPIPE);
    }
    loop.quit(1);
}

void WaylandApp::Impl::pump() {
    if (surfaces.empty()) {
        return;
    }
    if (surfaces.size() == 1) {
        surfaces[0]->pump();
        return;
    }
    // Drawing may show, hide or create other surfaces. Reuse scratch storage across passes.
    std::vector<LinuxSurface::State *> current;
    current.swap(pumpScratch);
    current.assign(surfaces.begin(), surfaces.end());
    for (auto *surface : current) {
        if (std::ranges::find(surfaces, surface) != surfaces.end()) {
            surface->pump();
        }
    }
    current.clear();
    if (pumpScratch.empty()) {
        pumpScratch.swap(current);
    }
}

bool WaylandApp::Impl::dispatchArrived() {
    while (wl_display_prepare_read(display) != 0) {
        if (wl_display_dispatch_pending(display) < 0) {
            return false;
        }
    }
    pollfd connection{.fd = fd(), .events = POLLIN, .revents = 0};
    if (poll(&connection, 1, 0) <= 0) {
        wl_display_cancel_read(display);
        return true;
    }
    return wl_display_read_events(display) >= 0 && wl_display_dispatch_pending(display) >= 0;
}

bool WaylandApp::Impl::prepareToSleep() {
    if (!error.empty()) {
        return true;
    }
    // Input before frames. Any handler or frame of the last pass may have taken long, and a frame advances the
    // gestures to the present: it would make a long press of a click whose release is already here.
    if (!dispatchArrived()) {
        connectionLost();
        return true;
    }
    // Drawing first: a Vulkan driver reads the connection inside present, which would wait forever for a read
    // intent held by this thread.
    do {
        if (wl_display_dispatch_pending(display) < 0) {
            connectionLost();
            return true;
        }
        pump();
    } while (wl_display_prepare_read(display) != 0);
    writable = wl_display_flush(display) >= 0 || errno != EAGAIN;
    return false;
}

void WaylandApp::Impl::didWake(uint32_t ready) {
    if (!error.empty()) {
        return;
    }
    if (ready & (EPOLLIN | EPOLLERR | EPOLLHUP)) {
        if (wl_display_read_events(display) < 0) {
            connectionLost();
            return;
        }
    } else {
        wl_display_cancel_read(display);
    }
    if (wl_display_dispatch_pending(display) < 0) {
        connectionLost();
    }
}

int WaylandApp::Impl::fd() const {
    return wl_display_get_fd(display);
}

uint32_t WaylandApp::Impl::events() const {
    return EPOLLIN | (writable ? 0u : uint32_t(EPOLLOUT));
}

WaylandApp::Impl::~Impl() {
    if (!display) {
        return;
    }
    loop.setParticipant(nullptr);
    seat.reset();
    for (auto &output : outputs) {
        release(output);
    }
    const auto destroy = [](auto *object, auto function) {
        if (object) {
            function(object);
        }
    };
    glassFarewell.reset();
    destroy(xdgOutput, zxdg_output_manager_v1_destroy);
    destroy(sessionLock, ext_session_lock_manager_v1_destroy);
    destroy(glass, lumen_glass_manager_v1_destroy);
    destroy(textInput, zwp_text_input_manager_v3_destroy);
    destroy(cursorShape, wp_cursor_shape_manager_v1_destroy);
    destroy(decorations, zxdg_decoration_manager_v1_destroy);
    destroy(wmBase, xdg_wm_base_destroy);
    if (layerShell) {
        if (zwlr_layer_shell_v1_get_version(layerShell) >= ZWLR_LAYER_SHELL_V1_DESTROY_SINCE_VERSION) {
            zwlr_layer_shell_v1_destroy(layerShell);
        } else {
            wl_proxy_destroy(reinterpret_cast<wl_proxy *>(layerShell));
        }
    }
    destroy(fractionalScale, wp_fractional_scale_manager_v1_destroy);
    destroy(viewporter, wp_viewporter_destroy);
    destroy(compositor, wl_compositor_destroy);
    destroy(registry, wl_registry_destroy);
    wl_display_disconnect(display);
}

// ---- WaylandApp ----

WaylandApp::WaylandApp() : impl_(std::make_unique<Impl>()) {}

WaylandApp::~WaylandApp() = default;

std::unique_ptr<WaylandApp> WaylandApp::connect(std::string *error, const char *name) {
    const auto fail = [&](std::string text) {
        if (error) {
            *error = std::move(text);
        }
        return nullptr;
    };
    auto app = std::unique_ptr<WaylandApp>(new WaylandApp());
    auto &impl = *app->impl_;
    impl.display = wl_display_connect(name);
    if (!impl.display) {
        return fail(std::string("cannot connect to a Wayland compositor: ") + std::strerror(errno));
    }
    impl.registry = wl_display_get_registry(impl.display);
    wl_registry_add_listener(impl.registry, &registryListener, &impl);
    // Globals, then the outputs' and the seat's first events.
    if (wl_display_roundtrip(impl.display) < 0 || wl_display_roundtrip(impl.display) < 0) {
        impl.connectionLost();
        return fail(impl.error);
    }
    if (!impl.compositor) {
        return fail("the compositor has no wl_compositor");
    }
    impl.loop.setParticipant(&impl);
    return app;
}

EventLoop &WaylandApp::loop() {
    return impl_->loop;
}

wl_display *WaylandApp::display() const {
    return impl_->display;
}

int WaylandApp::run() {
    return impl_->error.empty() ? impl_->loop.run() : 1;
}

void WaylandApp::quit(int code) {
    impl_->loop.quit(code);
}

const std::string &WaylandApp::connectionError() const {
    return impl_->error;
}

bool WaylandApp::roundtrip() {
    if (wl_display_roundtrip(impl_->display) < 0) {
        impl_->connectionLost();
        return false;
    }
    return true;
}

std::vector<OutputInfo> WaylandApp::outputs() const {
    std::vector<OutputInfo> result;
    for (const auto &output : impl_->outputs) {
        result.push_back(output.info);
    }
    return result;
}

void WaylandApp::setOutputsChangedHandler(std::function<void()> handler) {
    impl_->outputsChanged = std::move(handler);
}

WaylandApp::Capabilities WaylandApp::capabilities() const {
    return {
        .layerShell = impl_->layerShell != nullptr,
        .fractionalScale = impl_->fractionalScale && impl_->viewporter,
        .cursorShape = impl_->cursorShape != nullptr,
        .textInput = impl_->textInput != nullptr,
        .serverDecorations = impl_->decorations != nullptr,
        .lumenGlass = impl_->glass != nullptr,
    };
}

bool WaylandApp::hasSessionLock() const {
    return impl_->sessionLock != nullptr;
}

} // namespace uiui::wayland
