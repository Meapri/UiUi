#include "SessionLockImpl.h"
#include "LinuxSurfaceState.h"
#include <algorithm>
#include <utility>

namespace uiui::wayland {
namespace {
constexpr ext_session_lock_v1_listener lockListener{
    .locked =
        [](void *data, ext_session_lock_v1 *) {
            auto &impl = *static_cast<SessionLock::Impl *>(data);
            impl.locked = true;
            impl.tell();
        },
    .finished =
        [](void *data, ext_session_lock_v1 *) {
            auto &impl = *static_cast<SessionLock::Impl *>(data);
            impl.finished = true;
            impl.hideSurfaces();
            if (!impl.locked) {
                ext_session_lock_v1_destroy(std::exchange(impl.lock, nullptr));
            }
            impl.tell();
        },
};
} // namespace

SessionLock::Impl::Impl(WaylandApp::Impl &appValue) : app(appValue) {
    // A refusal comes at once, and has to be known before the first lock surface: Hyprland ignores surfaces
    // of a refused lock, and their next request then ends the connection. The queue of its own keeps every
    // other event out of the caller.
    auto *queue = wl_display_create_queue(app.display);
    auto *manager = static_cast<ext_session_lock_manager_v1 *>(wl_proxy_create_wrapper(app.sessionLock));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(manager), queue);
    lock = ext_session_lock_manager_v1_lock(manager);
    wl_proxy_wrapper_destroy(manager);
    ext_session_lock_v1_add_listener(lock, &lockListener, this);
    if (wl_display_roundtrip_queue(app.display, queue) < 0) {
        app.connectionLost();
    }
    if (lock) {
        wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(lock), nullptr);
    }
    wl_event_queue_destroy(queue);
}

SessionLock::Impl::~Impl() {
    if (lock) {
        // Never unlock_and_destroy: whatever ends the lock early must leave the session locked. While it is
        // locked the protocol calls this request an error, which ends the connection and not the lock;
        // Hyprland accepts it and stays locked.
        ext_session_lock_v1_destroy(std::exchange(lock, nullptr));
    }
    hideSurfaces();
    for (auto *surface : surfaces) {
        surface->lock = nullptr;
    }
}

bool SessionLock::Impl::accepts(const LinuxSurface::State &surface) const {
    // Two on one output are a protocol error, which would leave the session locked without a client.
    return lock && !finished && app.outputNamed(surface.lockOutput) &&
           std::ranges::none_of(surfaces, [&](const LinuxSurface::State *other) {
               return other != &surface && other->shown && other->lockOutput == surface.lockOutput;
           });
}

void SessionLock::Impl::hideSurfaces() {
    // Hiding calls the delegates, which may destroy other surfaces.
    const auto current = surfaces;
    for (auto *surface : current) {
        if (std::ranges::find(surfaces, surface) != surfaces.end()) {
            surface->hide();
        }
    }
}

void SessionLock::Impl::tell() {
    const std::weak_ptr<int> alive = life;
    if (locked && lockedHandler && !std::exchange(toldLocked, true)) {
        const auto handler = lockedHandler;
        handler();
    }
    if (!alive.expired() && finished && finishedHandler && !std::exchange(toldFinished, true)) {
        const auto handler = finishedHandler;
        handler();
    }
}

void SessionLock::Impl::tellLater() {
    if ((locked && !toldLocked) || (finished && !toldFinished)) {
        app.loop.post([this, alive = std::weak_ptr<int>(life)] {
            if (!alive.expired()) {
                tell();
            }
        });
    }
}

void SessionLock::Impl::unlock() {
    if (!lock || !locked) {
        return;
    }
    locked = false;
    // Before the surfaces go: without them the locked compositor would show a blank output for a moment.
    ext_session_lock_v1_unlock_and_destroy(std::exchange(lock, nullptr));
    hideSurfaces();
    // Waits on a queue of its own, so that no other event is dispatched inside the caller's handler.
    auto *queue = wl_display_create_queue(app.display);
    if (wl_display_roundtrip_queue(app.display, queue) < 0) {
        app.connectionLost();
    }
    wl_event_queue_destroy(queue);
}

// ---- SessionLock ----

SessionLock::SessionLock(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

SessionLock::~SessionLock() = default;

std::unique_ptr<SessionLock> SessionLock::acquire(WaylandApp &app) {
    if (!app.hasSessionLock()) {
        return nullptr;
    }
    return std::unique_ptr<SessionLock>(new SessionLock(std::make_unique<Impl>(*app.impl_)));
}

bool SessionLock::isLocked() const {
    return impl_->locked;
}

bool SessionLock::isFinished() const {
    return impl_->finished;
}

void SessionLock::setLockedHandler(std::function<void()> handler) {
    impl_->lockedHandler = std::move(handler);
    impl_->tellLater();
}

void SessionLock::setFinishedHandler(std::function<void()> handler) {
    impl_->finishedHandler = std::move(handler);
    impl_->tellLater();
}

void SessionLock::unlock() {
    impl_->unlock();
}

} // namespace uiui::wayland
