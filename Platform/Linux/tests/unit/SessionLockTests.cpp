// What a session lock and its surfaces send, in order, against a compositor in this process.
//
// A mistake here either opens a locked session or ends the connection of the only client that can unlock it, so
// the compositor also notes every request ext-session-lock-v1 calls an error.
#include "Check.h"
#include "ShmOutput.h"
#include "UiUiLinux/LinuxSurface.h"
#include "UiUiLinux/SessionLock.h"
#include "ext-session-lock-v1-server-protocol.h"
#include <sys/socket.h>
#include <wayland-server.h>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace uiui::wayland;
using namespace std::chrono_literals;

namespace {
enum class Policy { Grant, Deny };

// ---- Compositor ----

// One output "A" of 100x80 points.
class Compositor {
    public:
    explicit Compositor(Policy policy) : policy_(policy) {
        int sockets[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
        display_ = wl_display_create();
        wl_display_init_shm(display_);
        wl_global_create(display_, &wl_compositor_interface, 4, this, &bindCompositor);
        wl_global_create(display_, &ext_session_lock_manager_v1_interface, 1, this, &bindManager);
        output_ = wl_global_create(display_, &wl_output_interface, 4, this, &bindOutput);
        wl_client_create(display_, sockets[0]);
        setenv("WAYLAND_SOCKET", std::to_string(sockets[1]).c_str(), 1);
        thread_ = std::thread([this] {
            while (!stops_) {
                if (const bool wants = hasOutput; wants != (output_ != nullptr)) {
                    if (wants) {
                        output_ = wl_global_create(display_, &wl_output_interface, 4, this, &bindOutput);
                    } else {
                        wl_global_destroy(std::exchange(output_, nullptr));
                    }
                }
                if (lock_ && revokes.exchange(false)) {
                    ext_session_lock_v1_send_finished(lock_);
                }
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

    // In order: L lock, S a lock surface, A ack, B a buffer, s the lock surface destroyed, U unlock and destroy,
    // D destroy, ! a protocol error. Valid after stop.
    std::string log;
    std::atomic<bool> hasOutput = true;
    // Ends the lock from the compositor's side.
    std::atomic<bool> revokes = false;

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
        if (!acknowledged_ || !buffer_) {
            log += '!';
            return;
        }
        if (std::exchange(attached_, false)) {
            log += 'B';
            wl_buffer_send_release(buffer_);
            if (lock_ && !std::exchange(locked_, true)) {
                ext_session_lock_v1_send_locked(lock_);
            }
        }
    }

    static void bindOutput(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct wl_output_interface output{.release = destroy};
        auto *resource = wl_resource_create(client, &wl_output_interface, int(version), id);
        wl_resource_set_implementation(resource, &output, data, nullptr);
        wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT, 100, 80, 60000);
        wl_output_send_name(resource, "A");
        wl_output_send_done(resource);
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
                [](wl_client *client, wl_resource *, uint32_t id) {
                    auto *callback = wl_resource_create(client, &wl_callback_interface, 1, id);
                    wl_callback_send_done(callback, 0);
                    wl_resource_destroy(callback);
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

    static void bindManager(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static constexpr struct ext_session_lock_surface_v1_interface surface{
            .destroy =
                [](wl_client *, wl_resource *r) {
                    self(r).log += 's';
                    self(r).covered_ = false;
                    wl_resource_destroy(r);
                },
            .ack_configure =
                [](wl_client *, wl_resource *r, uint32_t) {
                    self(r).log += 'A';
                    self(r).acknowledged_ = true;
                },
        };
        static constexpr struct ext_session_lock_v1_interface lock{
            .destroy =
                [](wl_client *, wl_resource *r) {
                    self(r).log += 'D';
                    self(r).lock_ = nullptr;
                    wl_resource_destroy(r);
                },
            .get_lock_surface =
                [](wl_client *c, wl_resource *r, uint32_t id, wl_resource *, wl_resource *) {
                    auto &state = self(r);
                    state.log += std::exchange(state.covered_, true) ? "S!" : "S";
                    state.acknowledged_ = state.attached_ = false;
                    state.buffer_ = nullptr;
                    auto *role = make(c, &ext_session_lock_surface_v1_interface, r, id, &surface);
                    ext_session_lock_surface_v1_send_configure(role, 1, 100, 80);
                },
            .unlock_and_destroy =
                [](wl_client *, wl_resource *r) {
                    self(r).log += self(r).locked_ ? "U" : "U!";
                    self(r).lock_ = nullptr;
                    wl_resource_destroy(r);
                },
        };
        static constexpr struct ext_session_lock_manager_v1_interface manager{
            .destroy = destroy,
            .lock =
                [](wl_client *c, wl_resource *r, uint32_t id) {
                    auto &state = self(r);
                    state.log += 'L';
                    auto *created = make(c, &ext_session_lock_v1_interface, r, id, &lock);
                    if (state.policy_ == Policy::Deny) {
                        ext_session_lock_v1_send_finished(created);
                    } else {
                        state.lock_ = created;
                    }
                },
        };
        auto *resource = wl_resource_create(client, &ext_session_lock_manager_v1_interface, int(version), id);
        wl_resource_set_implementation(resource, &manager, data, nullptr);
    }

    Policy policy_;
    wl_display *display_ = nullptr;
    wl_global *output_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stops_ = false;
    wl_resource *lock_ = nullptr;
    bool locked_ = false;
    // Of the only surface.
    wl_resource *buffer_ = nullptr;
    bool covered_ = false;
    bool acknowledged_ = false;
    bool attached_ = false;
};

// ---- Client ----

// Fails to present the first `failures` frames, as a swapchain that is out of date does.
class FlakyOutput final : public VulkanSurfaceOutput {
    public:
    explicit FlakyOutput(int failures) : failures_(failures) {}

    bool attachWayland(wl_display *display, wl_surface *surface, int32_t width, int32_t height) override {
        return output_.attachWayland(display, surface, width, height);
    }

    void resizeWayland(int32_t width, int32_t height) override {
        output_.resizeWayland(width, height);
    }

    void detachWayland() override {
        output_.detachWayland();
    }

    bool isAttached() const override {
        return output_.isAttached();
    }

    void setRenderScale(double scale) override {
        output_.setRenderScale(scale);
    }

    void setNeedsRedraw() override {
        output_.setNeedsRedraw();
    }

    bool needsRedraw() const override {
        return output_.needsRedraw();
    }

    bool renderAndPresent() override {
        return failures_-- > 0 ? false : output_.renderAndPresent();
    }

    private:
    int failures_;
    testing::ShmOutput output_{[](uint32_t *pixels, int32_t, int32_t, double) { *pixels = 0xff000000; }};
};

struct Client final : SurfaceDelegate {
    Compositor &compositor;
    WaylandApp &app;
    std::unique_ptr<SessionLock> lock;
    int locks = 0;
    int ends = 0;
    int closes = 0;

    Client(Compositor &c, WaylandApp &a) : compositor(c), app(a), lock(SessionLock::acquire(a)) {
        CHECK(lock);
        lock->setLockedHandler([this] { ++locks; });
        lock->setFinishedHandler([this] { ++ends; });
    }

    bool surfaceUpdate(LinuxSurface &, const FrameInfo &) override {
        return false;
    }

    void surfaceDidClose(LinuxSurface &) override {
        ++closes;
    }

    std::unique_ptr<LinuxSurface> makeSurface(int failures = 0) {
        return LinuxSurface::createLockSurface(app, *lock, "A", std::make_unique<FlakyOutput>(failures), *this);
    }

    template <typename Condition> void until(Condition condition) {
        const double limit = monotonicSeconds() + 5;
        while (!condition() && monotonicSeconds() < limit) {
            app.loop().iterate(5ms);
        }
        CHECK(condition());
    }
};

std::string run(Policy policy, const std::function<void(Client &)> &test) {
    Compositor compositor(policy);
    {
        const auto app = WaylandApp::connect();
        CHECK(app && app->hasSessionLock());
        Client client(compositor, *app);
        test(client);
        client.lock.reset();
        // Still connected: nothing was an error to libwayland either.
        CHECK(app->roundtrip());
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
    is("locked and unlocked", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface();
           surface->show();
           CHECK(!client.lock->isLocked());
           client.until([&] { return client.locks == 1; });
           CHECK(client.lock->isLocked() && surface->isMapped());
           client.lock->unlock();
           CHECK(!client.lock->isLocked() && !surface->isShown());
           client.lock->unlock();
           surface->show();
           CHECK(!surface->isShown());
       }), "LSABUs");
    is("unlocked by the locked handler", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface();
           bool done = false;
           client.lock->setLockedHandler([&] {
               client.lock->unlock();
               client.lock.reset();
               done = true;
           });
           surface->show();
           client.until([&] { return done; });
       }), "LSABUs");
    is("given up before it was locked", run(Policy::Grant, [](Client &client) {
           client.lock->unlock();
           CHECK(!client.lock->isLocked());
       }), "LD");
    is("given up while locked", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface();
           surface->show();
           client.until([&] { return client.locks == 1; });
           client.lock.reset();
           CHECK(!surface->isShown());
           surface->show();
           CHECK(!surface->isShown());
       }), "LSABDs");
    is("the surface goes first", run(Policy::Grant, [](Client &client) {
           auto surface = client.makeSurface();
           surface->show();
           client.until([&] { return client.locks == 1; });
           surface.reset();
           client.lock->unlock();
       }), "LSABsU");
    is("refused", run(Policy::Deny, [](Client &client) {
           const auto surface = client.makeSurface();
           // Hyprland knows no surface of a refused lock.
           surface->show();
           CHECK(client.lock->isFinished() && !surface->isShown() && client.ends == 0);
           client.until([&] { return client.ends == 1; });
           client.lock->unlock();
           CHECK(!client.lock->isLocked());
       }), "LD");
    is("ended by the compositor", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface();
           surface->show();
           client.until([&] { return client.locks == 1; });
           client.compositor.revokes = true;
           client.until([&] { return client.ends == 1; });
           CHECK(!surface->isShown() && client.locks == 1);
           surface->show();
           CHECK(!surface->isShown());
       }), "LSABsD");
    is("frames that fail", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface(3);
           surface->setInputRegion(std::vector<Rect>{{0, 0, 10, 10}});
           surface->show();
           client.until([&] { return client.locks == 1; });
           client.lock->unlock();
       }), "LSABUs");
    is("hidden and shown", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface();
           surface->show();
           client.until([&] { return client.locks == 1; });
           surface->hide();
           surface->show();
           client.until([&] { return surface->isMapped(); });
           client.lock->unlock();
       }), "LSABsSABUs");
    is("two for one output", run(Policy::Grant, [](Client &client) {
           const auto first = client.makeSurface();
           const auto second = client.makeSurface();
           first->show();
           second->show();
           CHECK(first->isShown() && !second->isShown());
           client.until([&] { return client.locks == 1; });
           client.lock->unlock();
       }), "LSABUs");
    is("the output goes and comes back", run(Policy::Grant, [](Client &client) {
           const auto surface = client.makeSurface();
           client.app.setOutputsChangedHandler([&] { surface->show(); });
           surface->show();
           client.until([&] { return client.locks == 1; });
           client.compositor.hasOutput = false;
           client.until([&] { return client.closes == 1; });
           CHECK(!surface->isShown() && client.lock->isLocked());
           bool threw = false;
           try {
               client.makeSurface();
           } catch (const std::invalid_argument &) {
               threw = true;
           }
           CHECK(threw);
           client.compositor.hasOutput = true;
           client.until([&] { return surface->isMapped(); });
           client.app.setOutputsChangedHandler(nullptr);
           client.lock->unlock();
       }), "LSABsSABUs");
    return failures;
}
