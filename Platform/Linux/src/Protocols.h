#pragma once

#include "cursor-shape-v1-client-protocol.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "lumen-glass-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
// The generated header names an argument `namespace`.
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include <wayland-client.h>
#include <memory>

namespace uiui::wayland {

// Sends the destructor request.
struct ProxyDeleter {
    void operator()(wl_surface *proxy) const {
        wl_surface_destroy(proxy);
    }

    void operator()(wl_callback *proxy) const {
        wl_callback_destroy(proxy);
    }

    void operator()(wp_viewport *proxy) const {
        wp_viewport_destroy(proxy);
    }

    void operator()(wp_fractional_scale_v1 *proxy) const {
        wp_fractional_scale_v1_destroy(proxy);
    }

    void operator()(zwlr_layer_surface_v1 *proxy) const {
        zwlr_layer_surface_v1_destroy(proxy);
    }

    void operator()(ext_session_lock_surface_v1 *proxy) const {
        ext_session_lock_surface_v1_destroy(proxy);
    }

    void operator()(xdg_surface *proxy) const {
        xdg_surface_destroy(proxy);
    }

    void operator()(xdg_toplevel *proxy) const {
        xdg_toplevel_destroy(proxy);
    }

    void operator()(zxdg_toplevel_decoration_v1 *proxy) const {
        zxdg_toplevel_decoration_v1_destroy(proxy);
    }
};

template <typename T> using Proxy = std::unique_ptr<T, ProxyDeleter>;

} // namespace uiui::wayland
