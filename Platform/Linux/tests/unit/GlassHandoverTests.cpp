// Who draws the glass of a panel in each frame that reaches the screen, against a compositor in this process:
// it has a layer shell and lumen-glass, and looks into every buffer it is given.
//
// UiUi's glass has no backdrop on a layer surface. A frame of it between frames of the compositor's is a flash,
// so none may be shown while the compositor is willing.
#include "Check.h"
#include "ShmOutput.h"
#include "UiUiLinux/LinuxSurface.h"
#include "UiUiLinux/WaylandApp.h"
#include "lumen-glass-v1-server-protocol.h"
#include <sys/socket.h>
#include <wayland-server.h>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// An argument's name in the C header.
#define namespace nameSpace
#include "wlr-layer-shell-unstable-v1-server-protocol.h"
#undef namespace

using namespace uiui::wayland;
using namespace std::chrono_literals;

namespace {
constexpr uint32_t kClientGlass = 0xff00ff00;
constexpr uint32_t kNoGlass = 0;

enum class Answer { Accept, Reject, Silence };

// The compositor stops at the next question until this is false again. Otherwise the pass of the client's loop
// that asks may already take the answer.
std::atomic<bool> holdsAnswer = false;

// ---- Compositor ----

class Compositor {
    public:
    explicit Compositor(Answer answer) : answer_(answer) {
        int sockets[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
        display_ = wl_display_create();
        wl_display_init_shm(display_);
        wl_global_create(display_, &wl_compositor_interface, 4, this, &bindCompositor);
        wl_global_create(display_, &zwlr_layer_shell_v1_interface, 4, this, &bindShell);
        wl_global_create(display_, &lumen_glass_manager_v1_interface, 1, this, &bindGlass);
        wl_client_create(display_, sockets[0]);
        setenv("WAYLAND_SOCKET", std::to_string(sockets[1]).c_str(), 1);
        thread_ = std::thread([this] {
            while (!stops_) {
                wl_event_loop_dispatch(wl_display_get_event_loop(display_), 5);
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

    // What was sent and shown, in order: P the question, and for each buffer C with the compositor's glass, c with
    // the client's, B with both and - without glass. U is an unmap. Valid after stop.
    std::string log;

    private:
    static Compositor &self(wl_resource *resource) {
        return *static_cast<Compositor *>(wl_resource_get_user_data(resource));
    }

    static wl_resource *
    make(wl_client *client, const wl_interface *interface, wl_resource *parent, uint32_t id, const void *requests) {
        auto *resource = wl_resource_create(client, interface, wl_resource_get_version(parent), id);
        wl_resource_set_implementation(resource, requests, wl_resource_get_user_data(parent), nullptr);
        return resource;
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
            .frame =
                [](wl_client *client, wl_resource *r, uint32_t id) {
                    self(r).frame_ = wl_resource_create(client, &wl_callback_interface, 1, id);
                },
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
            .create_surface = [](wl_client *c, wl_resource *r,
                                 uint32_t id) { make(c, &wl_surface_interface, r, id, &surface); },
            .create_region = [](wl_client *c, wl_resource *r,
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
                [](wl_client *c, wl_resource *r, uint32_t id, wl_resource *, wl_resource *, uint32_t, const char *) {
                    self(r).layer_ = make(c, &zwlr_layer_surface_v1_interface, r, id, &layer);
                },
            .destroy = destroy,
        };
        auto *resource = wl_resource_create(client, &zwlr_layer_shell_v1_interface, int(version), id);
        wl_resource_set_implementation(resource, &shell, data, nullptr);
    }

    static void bindGlass(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct lumen_glass_surface_v1_interface glass{
            .destroy = destroy,
            .set_profile = [](wl_client *, wl_resource *, uint32_t, uint32_t, const char *) {},
            .replace =
                [](wl_client *, wl_resource *r, uint32_t high, uint32_t low, uint32_t phase, int32_t, int32_t,
                   wl_array *cards) {
                    auto &state = self(r);
                    if (phase != LUMEN_GLASS_SURFACE_V1_PHASE_PREPARE) {
                        state.replaced_ = phase;
                        return;
                    }
                    CHECK(cards->size > 0);
                    state.log += 'P';
                    while (holdsAnswer) {
                        std::this_thread::sleep_for(1ms);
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
            .get_surface = [](wl_client *c, wl_resource *r, uint32_t id,
                              wl_resource *) { make(c, &lumen_glass_surface_v1_interface, r, id, &glass); },
        };
        auto *resource = wl_resource_create(client, &lumen_glass_manager_v1_interface, int(version), id);
        wl_resource_set_implementation(resource, &manager, data, nullptr);
    }

    Answer answer_;
    wl_display *display_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stops_ = false;
    // Of the only surface.
    wl_resource *layer_ = nullptr;
    wl_resource *buffer_ = nullptr;
    wl_resource *frame_ = nullptr;
    bool attached_ = false;
    bool mapped_ = false;
    bool owns_ = false;
    std::optional<uint32_t> replaced_;
    uint32_t serial_ = 0;
};

// ---- Panel ----

GlassCard card(double opacity) {
    return {
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 100,
        .height = 100,
        .cornerRadius = 10,
        .cornerPower = {},
        .profile = GlassProfile::Regular,
        .ink = GlassInk::Dark,
        .opacity = opacity,
    };
}

// Shows one card. A letter of `script` is a shown frame: 1 has the card, 0 has none visible.
struct Panel final : SurfaceDelegate {
    std::string script;
    bool announces = true;
    size_t shown = 0;
    bool drawsGlass = false;
    WaylandApp *app = nullptr;
    std::unique_ptr<LinuxSurface> surface;

    bool surfaceUpdate(LinuxSurface &target, const FrameInfo &) override {
        shown = size_t(target.stats().presents - before);
        const bool visible = shown < script.size() && script[shown] == '1';
        auto &glass = target.glass();
        if (announces && !target.isMapped()) {
            glass.expectCards({card(1)});
        }
        // Every frame moves it.
        glass.setCards(visible ? std::vector{card(1 - 0.01 * double(shown))} : std::vector<GlassCard>{});
        drawsGlass = visible && !glass.isCompositorGlassActive(1);
        target.output().setNeedsRedraw();
        return true;
    }

    void show(std::string frames) {
        script = std::move(frames);
        before = surface->stats().presents;
        surface->show();
        const double limit = monotonicSeconds() + 5;
        while (surface->stats().presents - before < script.size() && monotonicSeconds() < limit) {
            app->loop().iterate(20ms);
        }
        CHECK(surface->stats().presents - before == script.size());
    }

    uint64_t before = 0;
};

std::string run(Answer answer, const std::function<void(Panel &)> &test) {
    Compositor compositor(answer);
    {
        std::string error;
        const auto app = WaylandApp::connect(&error);
        CHECK(app);
        Panel panel;
        panel.app = app.get();
        panel.surface = LinuxSurface::createLayer(
            *app,
            {.nameSpace = "test", .output = {}, .size = {100, 100}, .margins = {}},
            std::make_unique<testing::ShmOutput>([&](uint32_t *pixels, int32_t, int32_t, double) {
                *pixels = panel.drawsGlass ? kClientGlass : kNoGlass;
            }),
            panel
        );
        test(panel);
        panel.surface.reset();
        app->roundtrip();
    }
    compositor.stop();
    return compositor.log;
}

void is(const char *what, const std::string &log, const std::string &expected) {
    if (log != expected) {
        ++failures;
        std::fprintf(stderr, "%s: %s instead of %s\n", what, log.c_str(), expected.c_str());
    }
}
} // namespace

int main() {
    is("a panel appears", run(Answer::Accept, [](Panel &panel) { panel.show("1111"); }), "PCCCCU");
    is("it fades in", run(Answer::Accept, [](Panel &panel) { panel.show("0111"); }), "P-CCCU");
    is("without telling first", run(Answer::Accept, [](Panel &panel) {
           panel.announces = false;
           panel.show("0111");
       }), "-PCCCU");
    is("a card goes and comes back", run(Answer::Accept, [](Panel &panel) { panel.show("110011"); }), "PCC--CCU");
    is("every opening", run(Answer::Accept, [](Panel &panel) {
           for (int opening = 0; opening < 3; ++opening) {
               panel.show("011");
               panel.surface->hide();
           }
       }), "P-CCUP-CCUP-CCU");
    is("closed before the answer", run(Answer::Accept, [](Panel &panel) {
           holdsAnswer = true;
           panel.surface->show();
           for (int pass = 0; pass < 100 && panel.surface->glass().state() != LumenGlassClient::State::Preparing;
                ++pass) {
               panel.app->loop().iterate(1ms);
           }
           CHECK(panel.surface->glass().state() == LumenGlassClient::State::Preparing);
           panel.surface->hide();
           holdsAnswer = false;
           panel.show("111");
       }), "PPCCCU");
    is("refused", run(Answer::Reject, [](Panel &panel) {
           panel.announces = false;
           panel.show("111");
       }), "PcccU");
    is("no answer", run(Answer::Silence, [](Panel &panel) { panel.show("111"); }), "PcccU");
    return failures;
}
