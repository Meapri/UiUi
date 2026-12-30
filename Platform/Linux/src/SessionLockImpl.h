#pragma once

#include "UiUiLinux/SessionLock.h"
#include "WaylandAppImpl.h"
#include <vector>

namespace uiui::wayland {

struct SessionLock::Impl {
    WaylandApp::Impl &app;
    // Null once it was unlocked or refused.
    ext_session_lock_v1 *lock = nullptr;
    bool locked = false;
    bool finished = false;
    std::function<void()> lockedHandler;
    std::function<void()> finishedHandler;
    // The handler heard of it.
    bool toldLocked = false;
    bool toldFinished = false;
    // Expires with this object, for what is posted to the loop.
    std::shared_ptr<int> life = std::make_shared<int>();
    // Every lock surface made for this lock, shown or not.
    std::vector<LinuxSurface::State *> surfaces;

    explicit Impl(WaylandApp::Impl &app);
    ~Impl();

    // Whether `surface` can be shown: the lock is still wanted, and its output is there and has no other one.
    bool accepts(const LinuxSurface::State &surface) const;
    void hideSurfaces();
    // Calls the handlers for what happened and was not told yet. They may destroy this object.
    void tell();
    void tellLater();
    void unlock();
};

} // namespace uiui::wayland
