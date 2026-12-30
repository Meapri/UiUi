#pragma once

#include "UiUiLinux/WaylandApp.h"
#include <functional>
#include <memory>

namespace uiui::wayland {

// The session's lock (ext-session-lock-v1). Acquire it, then show a lock surface on every output at once
// (LinuxHost::createLockScreen) and on each one that is plugged in later
// (WaylandApp::setOutputsChangedHandler). From then on only `unlock` opens the session: when this object, the
// process or the connection goes away without it, the compositor keeps the session locked.
//
// Destroy it before the app. Its lock surfaces may go before or after it.
class SessionLock {
    public:
    // Asks for the lock, and waits until the compositor has seen the request: a refusal is known on return.
    // nullptr when it has no ext-session-lock-v1.
    static std::unique_ptr<SessionLock> acquire(WaylandApp &app);
    // Does not unlock.
    ~SessionLock();
    SessionLock(const SessionLock &) = delete;
    SessionLock &operator=(const SessionLock &) = delete;

    // The compositor confirmed that nothing of the session is visible any more. False again after `unlock`.
    bool isLocked() const;
    // The compositor refused the lock (another client has it), or ended it. The lock surfaces are then
    // hidden.
    bool isFinished() const;

    // Called from the loop, also for what happened before the handler was set. Either may destroy this
    // object.
    void setLockedHandler(std::function<void()> handler);
    void setFinishedHandler(std::function<void()> handler);

    // Call ONLY after authenticating the user. Opens the session, hides the lock surfaces, and returns when
    // the compositor has done it, so the process may exit right after. Does nothing unless `isLocked`. May be
    // called from any handler; no other event is delivered meanwhile.
    void unlock();

    struct Impl;

    private:
    friend class LinuxSurface;
    explicit SessionLock(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace uiui::wayland
