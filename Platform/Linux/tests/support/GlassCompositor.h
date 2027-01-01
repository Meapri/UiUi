#pragma once

#include "Check.h"
#include "lumen-glass-v1-server-protocol.h"
#include <sys/socket.h>
#include <wayland-server.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <utility>

// An argument's name in the C header.
#define namespace nameSpace
#include "wlr-layer-shell-unstable-v1-server-protocol.h"
#undef namespace

// A compositor for one surface in this process: it has a layer shell and lumen-glass, and looks into every
// buffer it is given.
namespace uiui::wayland::testing {
using namespace std::chrono_literals;

inline constexpr uint32_t kClientGlass = 0xff00ff00;
inline constexpr uint32_t kNoGlass = 0;

enum class Answer { Accept, Reject, Silence };

// The compositor stops at the next question until this is false again. Otherwise the pass of the client's
// loop that asks may already take the answer.
inline std::atomic<bool> holdsAnswer = false;

// The tone and luminance the next questions are answered with, just before the answer. None below zero.
inline std::atomic<int> toneAhead = -1;
inline std::atomic<int> lumaAhead = 0;

class Compositor {
    public:
    explicit Compositor(Answer answer, uint32_t glassVersion = 1) : answer_(answer) {
        int sockets[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
        display_ = wl_display_create();
        wl_display_init_shm(display_);
        wl_global_create(display_, &wl_compositor_interface, 4, this, &bindCompositor);
        wl_global_create(display_, &zwlr_layer_shell_v1_interface, 4, this, &bindShell);
        glassGlobal_ = wl_global_create(
            display_, &lumen_glass_manager_v1_interface, int(glassVersion), this, &bindGlass
        );
        wl_client_create(display_, sockets[0]);
        setenv("WAYLAND_SOCKET", std::to_string(sockets[1]).c_str(), 1);
        thread_ = std::thread([this] {
            while (!stops_) {
                wl_event_loop_dispatch(wl_display_get_event_loop(display_), 5);
                if (auto *task = task_.load()) {
                    (*task)();
                    task_ = nullptr;
                    task_.notify_one();
                }
                wl_display_flush_clients(display_);
            }
            wl_display_destroy_clients(display_);
            wl_display_destroy(display_);
        });
    }

    // Call it after the client's connection is gone.
    void stop() {
        stops_ = true;
        thread_.join();
    }

    // ---- What the plugin does by itself. The client has it after its next roundtrip. ----

    void sendTone(uint32_t tone, uint32_t luma, int times = 1) {
        perform([&] {
            for (int index = 0; index < times; ++index) {
                lumen_glass_surface_v1_send_backdrop_tone(glass_, tone, luma);
            }
        });
    }

    void sendRevoked() {
        perform([&] {
            lumen_glass_surface_v1_send_revoked(glass_, LUMEN_GLASS_SURFACE_V1_REASON_REVOKED_CONFIG);
        });
    }

    void sendRejected() {
        perform([&] {
            lumen_glass_surface_v1_send_rejected(
                glass_, lastHigh_, lastLow_, LUMEN_GLASS_SURFACE_V1_REASON_OVER_BUDGET
            );
        });
    }

    // The plugin is unloaded.
    void removeGlass() {
        perform([&] { wl_global_remove(glassGlobal_); });
    }

    // ---- A mouse ----

    // The client has the pointer after two roundtrips: the seat, then its capability. `version` of wl_seat.
    void addSeat(uint32_t version = 8) {
        perform([&] { wl_global_create(display_, &wl_seat_interface, int(version), this, &bindSeat); });
    }

    // Runs `events` with the pointer and the surface. The client gets all they send at once.
    void play(const std::function<void(wl_resource *pointer, wl_resource *surface)> &events) {
        perform([&] {
            CHECK(pointer_ && surface_);
            if (pointer_ && surface_) {
                events(pointer_, surface_);
            }
        });
    }

    // The version the client bound, and the last word of the first card it activated.
    uint32_t boundVersion() {
        uint32_t version = 0;
        perform([&] { version = uint32_t(wl_resource_get_version(glass_)); });
        return version;
    }

    uint32_t activeInk() {
        uint32_t ink = 0;
        perform([&] { ink = ink_; });
        return ink;
    }

    // What was sent and shown, in order: P the question, and for each buffer C with the compositor's glass, c
    // with the client's, B with both and - without glass. U is an unmap. Valid after stop.
    std::string log;

    private:
    static Compositor &self(wl_resource *resource) {
        return *static_cast<Compositor *>(wl_resource_get_user_data(resource));
    }

    static wl_resource *make(
        wl_client *client,
        const wl_interface *interface,
        wl_resource *parent,
        uint32_t id,
        const void *requests
    ) {
        auto *resource = wl_resource_create(client, interface, wl_resource_get_version(parent), id);
        wl_resource_set_implementation(resource, requests, wl_resource_get_user_data(parent), nullptr);
        return resource;
    }

    // Runs `body` on the compositor's thread and waits for it.
    void perform(const std::function<void()> &body) {
        task_ = &body;
        task_.wait(&body);
    }

    static void destroy(wl_client *, wl_resource *resource) {
        wl_resource_destroy(resource);
    }

    void commit() {
        const auto glass = std::exchange(replaced_, std::nullopt);
        if (attached_) {
            attached_ = false;
            if (buffer_) {
                if (glass) {
                    owns_ = *glass == LUMEN_GLASS_SURFACE_V1_PHASE_ACTIVATE;
                }
                auto *shm = wl_shm_buffer_get(buffer_);
                const bool client = *static_cast<uint32_t *>(wl_shm_buffer_get_data(shm)) == kClientGlass;
                log += client ? (owns_ ? 'B' : 'c') : (owns_ ? 'C' : '-');
                wl_buffer_send_release(buffer_);
                mapped_ = true;
            } else if (std::exchange(mapped_, false)) {
                log += 'U';
                owns_ = false;
            }
        } else if (glass && mapped_) {
            owns_ = *glass == LUMEN_GLASS_SURFACE_V1_PHASE_ACTIVATE;
        }
        if (!mapped_ && layer_) {
            zwlr_layer_surface_v1_send_configure(layer_, ++serial_, 100, 100);
        }
        if (frame_) {
            wl_callback_send_done(frame_, 0);
            wl_resource_destroy(std::exchange(frame_, nullptr));
        }
    }

    static void bindCompositor(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct wl_region_interface region{
            destroy,
            [](wl_client *, wl_resource *, int32_t, int32_t, int32_t, int32_t) {},
            [](wl_client *, wl_resource *, int32_t, int32_t, int32_t, int32_t) {},
        };
        static constexpr struct wl_surface_interface surface{
            .destroy = destroy,
            .attach =
                [](wl_client *, wl_resource *r, wl_resource *buffer, int32_t, int32_t) {
                    self(r).attached_ = true;
                    self(r).buffer_ = buffer;
                },
            .damage = [](wl_client *, wl_resource *, int32_t, int32_t, int32_t, int32_t) {},
            .frame = [](
                         wl_client *client, wl_resource *r, uint32_t id
                     ) { self(r).frame_ = wl_resource_create(client, &wl_callback_interface, 1, id); },
            .set_opaque_region = [](wl_client *, wl_resource *, wl_resource *) {},
            .set_input_region = [](wl_client *, wl_resource *, wl_resource *) {},
            .commit = [](wl_client *, wl_resource *r) { self(r).commit(); },
            .set_buffer_transform = [](wl_client *, wl_resource *, int32_t) {},
            .set_buffer_scale = [](wl_client *, wl_resource *, int32_t) {},
            .damage_buffer = [](wl_client *, wl_resource *, int32_t, int32_t, int32_t, int32_t) {},
            .offset = [](wl_client *, wl_resource *, int32_t, int32_t) {},
            .get_release = [](wl_client *, wl_resource *, uint32_t) {},
        };
        static constexpr struct wl_compositor_interface compositor{
            .create_surface = [](wl_client *c,
                                 wl_resource *r,
                                 uint32_t id) {
                self(r).surface_ = make(c, &wl_surface_interface, r, id, &surface);
            },
            .create_region = [](wl_client *c,
                                wl_resource *r,
                                uint32_t id) { make(c, &wl_region_interface, r, id, &region); },
            .release = destroy,
        };
        auto *resource = wl_resource_create(client, &wl_compositor_interface, int(version), id);
        wl_resource_set_implementation(resource, &compositor, data, nullptr);
    }

    static void bindShell(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct zwlr_layer_surface_v1_interface layer{
            .set_size = [](wl_client *, wl_resource *, uint32_t, uint32_t) {},
            .set_anchor = [](wl_client *, wl_resource *, uint32_t) {},
            .set_exclusive_zone = [](wl_client *, wl_resource *, int32_t) {},
            .set_margin = [](wl_client *, wl_resource *, int32_t, int32_t, int32_t, int32_t) {},
            .set_keyboard_interactivity = [](wl_client *, wl_resource *, uint32_t) {},
            .get_popup = [](wl_client *, wl_resource *, wl_resource *) {},
            .ack_configure = [](wl_client *, wl_resource *, uint32_t) {},
            .destroy =
                [](wl_client *, wl_resource *r) {
                    self(r).layer_ = nullptr;
                    wl_resource_destroy(r);
                },
            .set_layer = [](wl_client *, wl_resource *, uint32_t) {},
            .set_exclusive_edge = [](wl_client *, wl_resource *, uint32_t) {},
        };
        static constexpr struct zwlr_layer_shell_v1_interface shell{
            .get_layer_surface =
                [](wl_client *c,
                   wl_resource *r,
                   uint32_t id,
                   wl_resource *,
                   wl_resource *,
                   uint32_t,
                   const char *) {
                    self(r).layer_ = make(c, &zwlr_layer_surface_v1_interface, r, id, &layer);
                },
            .destroy = destroy,
        };
        auto *resource = wl_resource_create(client, &zwlr_layer_shell_v1_interface, int(version), id);
        wl_resource_set_implementation(resource, &shell, data, nullptr);
    }

    static void bindSeat(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct wl_pointer_interface pointer{
            .set_cursor = [](wl_client *, wl_resource *, uint32_t, wl_resource *, int32_t, int32_t) {},
            .release =
                [](wl_client *, wl_resource *r) {
                    self(r).pointer_ = nullptr;
                    wl_resource_destroy(r);
                },
        };
        static constexpr struct wl_seat_interface seat{
            .get_pointer = [](wl_client *c, wl_resource *r, uint32_t id) {
                self(r).pointer_ = make(c, &wl_pointer_interface, r, id, &pointer);
            },
            .get_keyboard = [](wl_client *, wl_resource *, uint32_t) {},
            .get_touch = [](wl_client *, wl_resource *, uint32_t) {},
            .release = destroy,
        };
        auto *resource = wl_resource_create(client, &wl_seat_interface, int(version), id);
        wl_resource_set_implementation(resource, &seat, data, nullptr);
        wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER);
    }

    static void bindGlass(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct lumen_glass_surface_v1_interface glass{
            .destroy = destroy,
            .set_profile = [](wl_client *, wl_resource *, uint32_t, uint32_t, const char *) {},
            .replace =
                [](wl_client *,
                   wl_resource *r,
                   uint32_t high,
                   uint32_t low,
                   uint32_t phase,
                   int32_t,
                   int32_t,
                   wl_array *cards) {
                    auto &state = self(r);
                    state.lastHigh_ = high;
                    state.lastLow_ = low;
                    if (phase == LUMEN_GLASS_SURFACE_V1_PHASE_ACTIVATE && cards->size >= 32) {
                        state.ink_ = static_cast<const uint32_t *>(cards->data)[7];
                    }
                    if (phase != LUMEN_GLASS_SURFACE_V1_PHASE_PREPARE) {
                        state.replaced_ = phase;
                        return;
                    }
                    CHECK(cards->size > 0);
                    state.log += 'P';
                    while (holdsAnswer) {
                        std::this_thread::sleep_for(1ms);
                    }
                    if (toneAhead >= 0 && wl_resource_get_version(r) >= 2) {
                        lumen_glass_surface_v1_send_backdrop_tone(r, uint32_t(toneAhead), uint32_t(lumaAhead));
                    }
                    if (state.answer_ == Answer::Accept) {
                        lumen_glass_surface_v1_send_prepared(r, high, low);
                    } else if (state.answer_ == Answer::Reject) {
                        lumen_glass_surface_v1_send_rejected(
                            r, high, low, LUMEN_GLASS_SURFACE_V1_REASON_OVER_BUDGET
                        );
                    }
                },
        };
        static constexpr struct lumen_glass_manager_v1_interface manager{
            .destroy = destroy,
            .get_surface = [](wl_client *c, wl_resource *r, uint32_t id, wl_resource *) {
                self(r).glass_ = make(c, &lumen_glass_surface_v1_interface, r, id, &glass);
            },
        };
        auto *resource = wl_resource_create(client, &lumen_glass_manager_v1_interface, int(version), id);
        wl_resource_set_implementation(resource, &manager, data, nullptr);
    }

    Answer answer_;
    wl_display *display_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stops_ = false;
    std::atomic<const std::function<void()> *> task_ = nullptr;
    wl_global *glassGlobal_ = nullptr;
    // Of the only surface.
    wl_resource *glass_ = nullptr;
    wl_resource *surface_ = nullptr;
    wl_resource *pointer_ = nullptr;
    wl_resource *layer_ = nullptr;
    wl_resource *buffer_ = nullptr;
    wl_resource *frame_ = nullptr;
    bool attached_ = false;
    bool mapped_ = false;
    bool owns_ = false;
    std::optional<uint32_t> replaced_;
    uint32_t serial_ = 0;
    uint32_t lastHigh_ = 0;
    uint32_t lastLow_ = 0;
    uint32_t ink_ = 0;
};

} // namespace uiui::wayland::testing
