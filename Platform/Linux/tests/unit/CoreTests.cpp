// The parts that need no compositor: the glass wire format and the event loop.
#include "Check.h"
#include "UiUiLinux/EventLoop.h"
#include "UiUiLinux/LumenGlassWire.h"
#include <sys/epoll.h>
#include <unistd.h>
#include <limits>
#include <thread>

using namespace uiui::wayland;
using namespace std::chrono_literals;

namespace {
void glassCards() {
    const GlassCard card{
        .id = 7,
        .x = 20,
        .y = -1.5,
        .width = 380,
        .height = 300,
        .cornerRadius = 24,
        .cornerPower = {},
        .profile = GlassProfile::Regular,
        .ink = GlassInk::Dark,
        .opacity = 0.5,
    };
    const auto words = glasswire::encode(card);
    CHECK(words);
    CHECK((*words == glasswire::Words{7, 5120, uint32_t(-384), 97280, 76800, 6144, 1024, 0x8002}));
    uint8_t bytes[glasswire::cardBytes];
    glasswire::store(*words, bytes);
    CHECK(bytes[0] == 7 && bytes[4] == 0x00 && bytes[5] == 0x14 && bytes[28] == 2 && bytes[29] == 0x80);

    CHECK(glasswire::styleWord(GlassInk::Neutral, 1) == 0);
    CHECK(glasswire::styleWord(GlassInk::Light, 2) == 1);
    CHECK(glasswire::styleWord(GlassInk::Neutral, 0) == 254u << 8); // 255 is not a valid value.

    const auto with = [&](auto change) {
        auto other = card;
        change(other);
        return glasswire::encode(other);
    };
    CHECK((*with([](auto &c) { c.cornerRadius = 1000; }))[5] == 38400); // half the height
    CHECK((*with([](auto &c) { c.profile = GlassProfile::Clear; }))[6] == 512);
    CHECK((*with([](auto &c) { c.cornerPower = 3.25; }))[6] == 832);
    CHECK(!with([](auto &c) { c.cornerPower = 9; }));
    CHECK(!with([](auto &c) { c.id = 0; }));
    CHECK(!with([](auto &c) { c.opacity = 0.01; }));
    CHECK(!with([](auto &c) { c.width = 0; }));
    CHECK(!with([](auto &c) { c.x = std::numeric_limits<double>::quiet_NaN(); }));
    CHECK(!with([](auto &c) { c.height = 40'000; }));
}

// As sd-bus: the events and the deadline change from pass to pass.
struct Source final : LoopSource {
    int pipe[2];
    int read = 0;
    int deadlines = 0;
    std::optional<Nanoseconds> due;
    std::function<void()> after;

    Source() {
        CHECK(::pipe(pipe) == 0);
    }

    ~Source() override {
        close(pipe[0]);
        close(pipe[1]);
    }

    int fd() const override {
        return pipe[0];
    }

    uint32_t events() override {
        return EPOLLIN;
    }

    std::optional<Nanoseconds> deadline() override {
        return due;
    }

    void dispatch(uint32_t ready) override {
        if (ready & EPOLLIN) {
            char byte;
            read += int(::read(pipe[0], &byte, 1));
        } else {
            ++deadlines;
            due.reset();
        }
        if (after) {
            after();
        }
    }
};

void loop() {
    EventLoop loop;
    const auto source = std::make_shared<Source>();
    auto watch = loop.watch(source);

    // Nothing to do: it sleeps for the whole limit.
    const auto before = loop.stats().wakeups;
    const double start = monotonicSeconds();
    loop.iterate(50ms);
    CHECK(monotonicSeconds() - start >= 0.049);
    CHECK(source->read == 0 && source->deadlines == 0);
    CHECK(loop.stats().wakeups - before <= 1);

    CHECK(write(source->pipe[1], "x", 1) == 1);
    loop.iterate(1s);
    CHECK(source->read == 1);

    source->due = std::chrono::steady_clock::now().time_since_epoch() + 20ms;
    loop.iterate(1s);
    CHECK(source->deadlines == 1);

    // From another thread, while the loop sleeps without a limit.
    std::thread other([&] {
        std::this_thread::sleep_for(20ms);
        loop.post([&] { loop.quit(3); });
    });
    CHECK(loop.run() == 3);
    other.join();

    // A handler may remove its own watch.
    source->after = [&] { watch.reset(); };
    CHECK(write(source->pipe[1], "xx", 2) == 2);
    loop.iterate(100ms);
    loop.iterate(10ms);
    CHECK(source->read == 2);
}

// A descriptor closed before its watch goes: a new one with the same number keeps its own registration.
void reusedDescriptors() {
    EventLoop loop;
    int ends[2];
    CHECK(pipe(ends) == 0);
    auto watch = loop.watch(ends[0], EPOLLIN, [](uint32_t) { CHECK(false); });
    const int number = ends[0];
    close(ends[0]);
    close(ends[1]);
    CHECK(pipe(ends) == 0);
    CHECK(ends[0] == number);
    int reads = 0;
    // As `connection_ = connect(); watch_ = loop.watch(...)` does: the old watch goes last.
    watch = loop.watch(ends[0], EPOLLIN, [&](uint32_t) {
        char byte;
        reads += int(read(ends[0], &byte, 1));
    });
    CHECK(write(ends[1], "x", 1) == 1);
    loop.iterate(200ms);
    CHECK(reads == 1);
    watch.reset();
    CHECK(write(ends[1], "x", 1) == 1);
    loop.iterate(10ms);
    CHECK(reads == 1);
    close(ends[0]);
    close(ends[1]);
}

void timers() {
    EventLoop loop;
    int once = 0;
    int often = 0;
    Timer single(loop, [&] { ++once; });
    Timer repeating(loop, [&] {
        if (++often == 5) {
            loop.quit();
        }
    });
    single.start(1ms);
    repeating.start(2ms, 2ms);
    loop.run();
    CHECK(once == 1 && !single.isActive());
    CHECK(often == 5 && repeating.isActive());
    repeating.stop();
    loop.iterate(10ms);
    CHECK(often == 5);
}
} // namespace

int main() {
    glassCards();
    loop();
    reusedDescriptors();
    timers();
    return failures;
}
