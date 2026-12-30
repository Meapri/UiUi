#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

// The process's one epoll loop. Wayland, timers and every external descriptor (sd-bus, Hyprland IPC, the
// agent socket) sleep in the same epoll_wait: no polling, no helper threads, no wakeup without an event.
namespace uiui::wayland {

using Nanoseconds = std::chrono::nanoseconds;

// Seconds on CLOCK_MONOTONIC, the clock of input, frame and media timestamps.
double monotonicSeconds();

struct LoopStats {
    // Times the process left a blocking epoll_wait. It stays constant while the loop is at rest.
    uint64_t wakeups = 0;
    // Passes over the loop that did not block because work was already pending.
    uint64_t busyPasses = 0;
    uint64_t timerFires = 0;
};

// A descriptor whose interest set and deadline change from one sleep to the next, as sd-bus's do: `events`
// and `deadline` are asked before every sleep (sd_bus_get_events, sd_bus_get_timeout), and `dispatch` runs
// when the descriptor is ready or the deadline passed (sd_bus_process until it returns 0).
class LoopSource {
    public:
    virtual ~LoopSource() = default;
    virtual int fd() const = 0;
    // EPOLLIN and friends.
    virtual uint32_t events() = 0;

    // Absolute CLOCK_MONOTONIC time; nullopt sleeps until the descriptor is ready.
    virtual std::optional<Nanoseconds> deadline() {
        return std::nullopt;
    }

    // `ready` holds the epoll events, zero when only the deadline passed.
    virtual void dispatch(uint32_t ready) = 0;
};

class EventLoop {
    public:
    EventLoop();
    ~EventLoop();
    EventLoop(const EventLoop &) = delete;
    EventLoop &operator=(const EventLoop &) = delete;

    // Keeps a registration alive; destroying it (also from inside a handler) removes the descriptor, which
    // stays owned by the caller. A watch must not outlive its loop.
    class Watch {
        public:
        ~Watch();
        Watch(const Watch &) = delete;
        Watch &operator=(const Watch &) = delete;

        private:
        friend class EventLoop;

        Watch(EventLoop &loop, uint64_t id) : loop_(loop), id_(id) {}

        EventLoop &loop_;
        uint64_t id_;
    };

    [[nodiscard]] std::unique_ptr<Watch>
    watch(int fd, uint32_t events, std::function<void(uint32_t ready)> handler);
    [[nodiscard]] std::unique_ptr<Watch> watch(std::shared_ptr<LoopSource> source);

    // Runs `task` on the loop's thread before it sleeps again. Safe from any thread.
    void post(std::function<void()> task);

    // Runs until `quit`. Returns the code given to it.
    int run();
    void quit(int code = 0);

    bool isQuitting() const {
        return quitting_;
    }

    // One pass: posted tasks, then events, sleeping up to `limit` (nullopt: until something happens).
    void iterate(std::optional<Nanoseconds> limit = std::nullopt);

    const LoopStats &stats() const {
        return stats_;
    }

    private:
    friend class WaylandApp;
    friend class Timer;

    // The Wayland connection's part in a pass (WaylandApp).
    class Participant {
        public:
        virtual ~Participant() = default;
        // Called before sleeping; true when work is left and the loop must not block.
        virtual bool prepareToSleep() = 0;
        // Called after epoll_wait and before any other handler, which may issue Wayland requests.
        virtual void didWake(uint32_t ready) = 0;
        virtual int fd() const = 0;
        virtual uint32_t events() const = 0;
    };

    struct Entry {
        int fd = -1;
        uint32_t events = 0;
        std::function<void(uint32_t)> handler;
        std::shared_ptr<LoopSource> source;
    };

    void setParticipant(Participant *participant);
    uint64_t add(Entry entry);
    void remove(uint64_t id);
    bool runPosted();

    int epoll_ = -1;
    int wakeFd_ = -1;
    Participant *participant_ = nullptr;
    uint32_t participantEvents_ = 0;
    uint64_t nextId_ = 2;
    std::map<uint64_t, std::shared_ptr<Entry>> entries_;
    size_t sourceCount_ = 0;
    std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> pendingSources_;
    std::mutex postedMutex_;
    std::vector<std::function<void()>> posted_;
    std::vector<std::function<void()>> runningPosted_;
    std::thread::id thread_;
    bool quitting_ = false;
    int exitCode_ = 0;
    LoopStats stats_;
};

// A timerfd on the loop. Stopped, it costs nothing.
class Timer {
    public:
    Timer(EventLoop &loop, std::function<void()> handler);
    ~Timer();
    Timer(const Timer &) = delete;
    Timer &operator=(const Timer &) = delete;

    // Fires once after `delay`, then every `interval` when it is not zero. Expirations the loop was too busy
    // to see are merged into one call.
    void start(Nanoseconds delay, Nanoseconds interval = {});
    void stop();

    bool isActive() const {
        return active_;
    }

    private:
    int fd_ = -1;
    bool active_ = false;
    bool repeats_ = false;
    std::function<void()> handler_;
    std::unique_ptr<EventLoop::Watch> watch_;
};

} // namespace uiui::wayland
