#include "UiUiLinux/EventLoop.h"
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <system_error>
#include <utility>

namespace uiui::wayland {
namespace {
constexpr uint64_t kWakeId = 0;
constexpr uint64_t kParticipantId = 1;

[[noreturn]] void fail(const char *what) {
    throw std::system_error(errno, std::generic_category(), what);
}

Nanoseconds monotonicNow() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return std::chrono::seconds(now.tv_sec) + Nanoseconds(now.tv_nsec);
}

timespec toTimespec(Nanoseconds value) {
    const auto count = std::max<int64_t>(value.count(), 0);
    return {static_cast<time_t>(count / 1'000'000'000), static_cast<long>(count % 1'000'000'000)};
}
} // namespace

double monotonicSeconds() {
    return std::chrono::duration<double>(monotonicNow()).count();
}

EventLoop::EventLoop() : thread_(std::this_thread::get_id()) {
    epoll_ = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_ < 0) {
        fail("epoll_create1");
    }
    wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    epoll_event event{.events = EPOLLIN, .data = {.u64 = kWakeId}};
    if (wakeFd_ < 0 || epoll_ctl(epoll_, EPOLL_CTL_ADD, wakeFd_, &event) < 0) {
        const int error = errno;
        close(wakeFd_);
        close(epoll_);
        errno = error;
        fail("eventfd");
    }
}

EventLoop::~EventLoop() {
    close(wakeFd_);
    close(epoll_);
}

EventLoop::Watch::~Watch() {
    loop_.remove(id_);
}

uint64_t EventLoop::add(Entry entry) {
    const uint64_t id = nextId_++;
    epoll_event event{.events = entry.events, .data = {.u64 = id}};
    if (epoll_ctl(epoll_, EPOLL_CTL_ADD, entry.fd, &event) < 0) {
        fail("epoll_ctl");
    }
    if (entry.source) {
        ++sourceCount_;
    }
    entries_.emplace(id, std::make_shared<Entry>(std::move(entry)));
    return id;
}

void EventLoop::remove(uint64_t id) {
    const auto found = entries_.find(id);
    if (found == entries_.end()) {
        return;
    }
    if (found->second->source) {
        --sourceCount_;
    }
    // The owner may have closed the descriptor already, which removed it from the set. A newer watch then may
    // have got the same number, and the registration is that one's.
    const int fd = found->second->fd;
    if (std::ranges::none_of(entries_, [&](const auto &item) {
            return item.first != id && item.second->fd == fd;
        })) {
        epoll_ctl(epoll_, EPOLL_CTL_DEL, fd, nullptr);
    }
    entries_.erase(found);
}

std::unique_ptr<EventLoop::Watch>
EventLoop::watch(int fd, uint32_t events, std::function<void(uint32_t)> handler) {
    return std::unique_ptr<Watch>(new Watch(*this, add({fd, events, std::move(handler), nullptr})));
}

std::unique_ptr<EventLoop::Watch> EventLoop::watch(std::shared_ptr<LoopSource> source) {
    const int fd = source->fd();
    const uint32_t events = source->events();
    return std::unique_ptr<Watch>(new Watch(*this, add({fd, events, nullptr, std::move(source)})));
}

void EventLoop::setParticipant(Participant *participant) {
    if (participant_) {
        epoll_ctl(epoll_, EPOLL_CTL_DEL, participant_->fd(), nullptr);
    }
    participant_ = participant;
    if (participant_) {
        participantEvents_ = participant_->events();
        epoll_event event{.events = participantEvents_, .data = {.u64 = kParticipantId}};
        if (epoll_ctl(epoll_, EPOLL_CTL_ADD, participant_->fd(), &event) < 0) {
            participant_ = nullptr;
            fail("epoll_ctl");
        }
    }
}

void EventLoop::post(std::function<void()> task) {
    {
        const std::lock_guard lock(postedMutex_);
        posted_.push_back(std::move(task));
    }
    // The loop's own thread looks at the list before it sleeps.
    if (std::this_thread::get_id() != thread_) {
        const uint64_t one = 1;
        [[maybe_unused]] const auto written = write(wakeFd_, &one, sizeof(one));
    }
}

bool EventLoop::runPosted() {
    std::vector<std::function<void()>> tasks;
    tasks.swap(runningPosted_);
    {
        const std::lock_guard lock(postedMutex_);
        if (posted_.empty()) {
            runningPosted_.swap(tasks);
            return false;
        }
        tasks.swap(posted_);
    }
    const bool ran = !tasks.empty();
    for (auto &task : tasks) {
        task();
    }
    tasks.clear();
    if (runningPosted_.empty()) {
        runningPosted_.swap(tasks);
    }
    return ran;
}

void EventLoop::quit(int code) {
    exitCode_ = code;
    quitting_ = true;
}

int EventLoop::run() {
    thread_ = std::this_thread::get_id();
    quitting_ = false;
    while (!quitting_) {
        iterate();
    }
    return exitCode_;
}

void EventLoop::iterate(std::optional<Nanoseconds> limit) {
    runPosted();
    // A task may have called quit; sleeping now would wait for an unrelated event.
    if (quitting_) {
        limit = Nanoseconds::zero();
    }

    std::optional<Nanoseconds> deadline;
    if (limit) {
        deadline = monotonicNow() + *limit;
    }
    if (sourceCount_ > 0) {
        for (auto &[id, entry] : entries_) {
            if (!entry->source) {
                continue;
            }
            if (const uint32_t events = entry->source->events(); events != entry->events) {
                epoll_event event{.events = events, .data = {.u64 = id}};
                epoll_ctl(epoll_, EPOLL_CTL_MOD, entry->fd, &event);
                entry->events = events;
            }
            if (const auto wanted = entry->source->deadline();
                wanted && (!deadline || *wanted < *deadline)) {
                deadline = wanted;
            }
        }
    }

    // Last, because it leaves the Wayland connection prepared for reading until didWake.
    bool busy = participant_ && participant_->prepareToSleep();
    if (participant_ && participant_->events() != participantEvents_) {
        participantEvents_ = participant_->events();
        epoll_event event{.events = participantEvents_, .data = {.u64 = kParticipantId}};
        epoll_ctl(epoll_, EPOLL_CTL_MOD, participant_->fd(), &event);
    }
    {
        const std::lock_guard lock(postedMutex_);
        busy = busy || !posted_.empty();
    }
    busy = busy || quitting_;

    timespec timeout{};
    const timespec *wait = &timeout;
    if (!busy) {
        if (deadline) {
            timeout = toTimespec(*deadline - monotonicNow());
        } else {
            wait = nullptr;
        }
    }
    const bool blocks = !wait || timeout.tv_sec > 0 || timeout.tv_nsec > 0;
    std::array<epoll_event, 16> ready;
    const int count = epoll_pwait2(epoll_, ready.data(), static_cast<int>(ready.size()), wait, nullptr);
    const int error = errno;
    ++(blocks ? stats_.wakeups : stats_.busyPasses);

    // The connection first: it holds a read intent that no other handler may run under.
    if (participant_) {
        uint32_t events = 0;
        for (int index = 0; index < count; ++index) {
            if (ready[static_cast<size_t>(index)].data.u64 == kParticipantId) {
                events = ready[static_cast<size_t>(index)].events;
            }
        }
        participant_->didWake(events);
    }
    if (count < 0) {
        if (error == EINTR) {
            return;
        }
        errno = error;
        fail("epoll_pwait2");
    }

    std::array<uint64_t, 16> dispatched;
    size_t dispatchedCount = 0;
    for (int index = 0; index < count; ++index) {
        const auto &event = ready[static_cast<size_t>(index)];
        if (event.data.u64 == kWakeId) {
            uint64_t value = 0;
            [[maybe_unused]] const auto size = read(wakeFd_, &value, sizeof(value));
            continue;
        }
        const auto found = entries_.find(event.data.u64);
        if (found == entries_.end()) {
            continue; // The connection's, or removed by an earlier handler.
        }
        const auto entry = found->second;
        dispatched[dispatchedCount++] = event.data.u64;
        if (entry->source) {
            entry->source->dispatch(event.events);
        } else {
            entry->handler(event.events);
        }
    }

    // Sources whose deadline passed without an event.
    if (sourceCount_ > 0) {
        std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> sources;
        sources.swap(pendingSources_);
        sources.clear();
        const auto dispatchedEnd = dispatched.begin() + static_cast<std::ptrdiff_t>(dispatchedCount);
        for (const auto &item : entries_) {
            if (item.second->source && std::find(dispatched.begin(), dispatchedEnd, item.first) == dispatchedEnd) {
                sources.push_back(item);
            }
        }
        for (const auto &[id, entry] : sources) {
            if (!entries_.contains(id)) {
                continue;
            }
            if (const auto wanted = entry->source->deadline(); wanted && *wanted <= monotonicNow()) {
                entry->source->dispatch(0);
            }
        }
        sources.clear();
        if (pendingSources_.empty()) {
            pendingSources_.swap(sources);
        }
    }
}

Timer::Timer(EventLoop &loop, std::function<void()> handler) : handler_(std::move(handler)) {
    fd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd_ < 0) {
        fail("timerfd_create");
    }
    const auto fired = [this, &loop](uint32_t) {
        uint64_t expirations = 0;
        if (read(fd_, &expirations, sizeof(expirations)) != sizeof(expirations) || !active_) {
            return; // Stopped or restarted by a handler of the same pass.
        }
        ++loop.stats_.timerFires;
        active_ = repeats_;
        const auto handler = handler_; // The handler may destroy the timer.
        handler();
    };
    try {
        watch_ = loop.watch(fd_, EPOLLIN, fired);
    } catch (...) {
        close(fd_);
        throw;
    }
}

Timer::~Timer() {
    watch_.reset();
    close(fd_);
}

void Timer::start(Nanoseconds delay, Nanoseconds interval) {
    // A zero it_value would disarm the timer.
    const itimerspec spec{
        .it_interval = toTimespec(interval), .it_value = toTimespec(std::max(delay, Nanoseconds(1)))
    };
    timerfd_settime(fd_, 0, &spec, nullptr);
    active_ = true;
    repeats_ = interval.count() > 0;
}

void Timer::stop() {
    if (!active_) {
        return;
    }
    const itimerspec spec{};
    timerfd_settime(fd_, 0, &spec, nullptr);
    active_ = false;
}

} // namespace uiui::wayland
