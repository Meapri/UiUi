// A mouse from a compositor in this process to the controls of a LinuxHost: every click arrives, whatever the
// compositor or the machine did in between.
#include "Check.h"
#include "GlassCompositor.h"
#include "HeadlessOutput.h"
#include "Tests/Support/GestureActions.h"
#include "UiUi/Gestures/LongPressGestureRecognizer/LongPressGestureRecognizer.h"
#include "UiUi/Gestures/TapGestureRecognizer/TapGestureRecognizer.h"
#include "UiUi/Views/Button/Button.h"
#include "UiUi/Views/ScrollView/ScrollView.h"
#include "UiUiLinux/UiUiLinuxHost.h"
#include <linux/input-event-codes.h>
#include <algorithm>
#include <memory>

using namespace uiui;
using namespace uiui::wayland::testing;

namespace {
// The compositor makes every surface 100 points wide and high.
constexpr wayland::Point kFirst{25, 20};
constexpr wayland::Point kSecond{75, 20};
constexpr wayland::Point kRow{50, 70};

uint32_t now() {
    return uint32_t(uint64_t(wayland::monotonicSeconds() * 1000));
}

// What a compositor sends, each in a frame of its own.
struct Mouse {
    wl_resource *pointer;
    wl_resource *surface;
    uint32_t time = now();

    void frame() const {
        if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
            wl_pointer_send_frame(pointer);
        }
    }

    void enter(wayland::Point at) const {
        wl_pointer_send_enter(
            pointer, 1, surface, wl_fixed_from_double(at.x), wl_fixed_from_double(at.y)
        );
        frame();
    }

    void leave() const {
        wl_pointer_send_leave(pointer, 2, surface);
        frame();
    }

    void move(wayland::Point to) const {
        wl_pointer_send_motion(pointer, time, wl_fixed_from_double(to.x), wl_fixed_from_double(to.y));
        frame();
    }

    void press(uint32_t button = BTN_LEFT) const {
        wl_pointer_send_button(pointer, 3, time, button, WL_POINTER_BUTTON_STATE_PRESSED);
        frame();
    }

    void release(uint32_t button = BTN_LEFT) const {
        wl_pointer_send_button(pointer, 4, time, button, WL_POINTER_BUTTON_STATE_RELEASED);
        frame();
    }

    void click(wayland::Point at) const {
        move(at);
        press();
        release();
    }

    void axis(uint32_t source, double value) const {
        wl_pointer_send_axis_source(pointer, source);
        if (source == WL_POINTER_AXIS_SOURCE_WHEEL) {
            wl_pointer_send_axis_value120(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, int32_t(value * 8));
        }
        wl_pointer_send_axis(pointer, time, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(value));
        frame();
    }
};

struct Fixture {
    Compositor &compositor;
    wayland::WaylandApp &app;
    int first = 0;
    int second = 0;
    int row = 0;
    std::shared_ptr<View> firstButton;
    std::shared_ptr<ScrollView> list = std::make_shared<ScrollView>();
    std::unique_ptr<LinuxHost> host;

    static std::shared_ptr<Button> button(ipr::Rect frame, int &count) {
        auto button = std::make_shared<Button>();
        button->setFrame(frame);
        button->addAction([&count](auto) { ++count; }, ControlEvent::TouchUpInside);
        return button;
    }

    Fixture(Compositor &server, wayland::WaylandApp &client) : compositor(server), app(client) {
        host = LinuxHost::createPanel(
            app,
            {.nameSpace = "test", .output = {}, .size = {100, 100}, .margins = {}},
            std::make_unique<HeadlessOutput>(),
            [this] {
                auto content = std::make_shared<View>();
                firstButton = button({0, 0, 50, 40}, first);
                content->addSubview(firstButton);
                content->addSubview(button({50, 0, 50, 40}, second));
                list->setFrame({0, 40, 100, 60});
                list->setContentSize({100, 4000});
                list->addSubview(button({0, 0, 100, 4000}, row));
                content->addSubview(list);
                auto controller = std::make_shared<ViewController>();
                controller->setView(content);
                return controller;
            }
        );
        host->show();
        settle();
        CHECK(host->surface().isMapped());
    }

    // Only the loop reads the connection here: a roundtrip would read all there is before the first frame.
    void settle() {
        const double limit = wayland::monotonicSeconds() + 5;
        for (int quiet = 0; quiet < 5 && wayland::monotonicSeconds() < limit; ++quiet) {
            const auto updates = host->surface().stats().updates;
            app.loop().iterate(20ms);
            if (host->surface().stats().updates != updates) {
                quiet = -1;
            }
        }
        CHECK(wayland::monotonicSeconds() < limit);
    }

    void send(const std::function<void(const Mouse &)> &events) {
        compositor.play([&](wl_resource *pointer, wl_resource *surface) { events(Mouse{pointer, surface}); });
    }

    void play(const std::function<void(const Mouse &)> &events) {
        send(events);
        settle();
    }

    bool clicked(int expectedFirst, int expectedSecond, int expectedRow) {
        const bool result = first == expectedFirst && second == expectedSecond && row == expectedRow;
        if (!result) {
            std::fprintf(stderr, "clicks: %d, %d, %d\n", first, second, row);
        }
        first = second = row = 0;
        return result;
    }
};

void run(const std::function<void(Fixture &)> &test, uint32_t seatVersion = 8) {
    Compositor compositor(Answer::Accept);
    compositor.addSeat(seatVersion);
    {
        const auto app = wayland::WaylandApp::connect();
        CHECK(app);
        Fixture fixture(compositor, *app);
        test(fixture);
        fixture.host.reset();
        app->roundtrip();
    }
    compositor.stop();
}

void clicks(Fixture &f) {
    // Enter, motion, press and release in one batch, as a slow client finds them.
    f.play([](const Mouse &mouse) {
        mouse.enter(kSecond);
        mouse.click(kFirst);
    });
    CHECK(f.clicked(1, 0, 0));
    f.play([](const Mouse &mouse) {
        for (int index = 0; index < 20; ++index) {
            mouse.click(kFirst);
            mouse.click(kSecond);
            mouse.click(kRow);
        }
    });
    CHECK(f.clicked(20, 20, 20));
    // One by one, with frames in between.
    for (int index = 0; index < 5; ++index) {
        f.play([](const Mouse &mouse) { mouse.move(kFirst); });
        f.play([](const Mouse &mouse) { mouse.press(); });
        f.play([](const Mouse &mouse) { mouse.release(); });
    }
    CHECK(f.clicked(5, 0, 0));
    // The pointer goes away in the batch of the click, as an injected one does.
    f.play([](const Mouse &mouse) {
        mouse.click(kSecond);
        mouse.leave();
        mouse.enter(kFirst);
        mouse.press();
        mouse.release();
        mouse.leave();
    });
    CHECK(f.clicked(1, 1, 0));
}

void motionAndButtonInOneFrame(Fixture &f) {
    f.play([](const Mouse &mouse) {
        mouse.enter(kFirst);
        wl_pointer_send_motion(mouse.pointer, mouse.time, wl_fixed_from_int(75), wl_fixed_from_int(20));
        wl_pointer_send_button(mouse.pointer, 3, mouse.time, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
        wl_pointer_send_button(mouse.pointer, 4, mouse.time, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
        mouse.frame();
    });
    CHECK(f.clicked(0, 1, 0));
}

// A compositor that takes the pointer for an interactive move, or a grab, keeps the release to itself.
void lostRelease(Fixture &f) {
    f.play([](const Mouse &mouse) {
        mouse.enter(kFirst);
        mouse.press();
    });
    f.play([](const Mouse &mouse) { mouse.click(kSecond); });
    CHECK(f.clicked(0, 1, 0));
    f.play([](const Mouse &mouse) { mouse.click(kFirst); });
    CHECK(f.clicked(1, 0, 0));
    // A second button is no lost release: the press goes on.
    f.play([](const Mouse &mouse) {
        mouse.press();
        mouse.press(BTN_RIGHT);
        mouse.release(BTN_RIGHT);
        mouse.release();
    });
    CHECK(f.clicked(1, 0, 0));
}

// A wheel's scrolling goes on for a moment (it has no end of its own), and holds no click back.
void clickAfterWheel(Fixture &f) {
    f.play([](const Mouse &mouse) { mouse.enter(kRow); });
    f.play([](const Mouse &mouse) {
        mouse.axis(WL_POINTER_AXIS_SOURCE_WHEEL, 15);
        mouse.click(kRow);
    });
    CHECK(f.list->contentOffset().y > 0);
    CHECK(f.clicked(0, 0, 1));
    f.play([](const Mouse &mouse) {
        mouse.axis(WL_POINTER_AXIS_SOURCE_WHEEL, 15);
        mouse.axis(WL_POINTER_AXIS_SOURCE_WHEEL, 15);
        mouse.click(kFirst);
    });
    CHECK(f.clicked(1, 0, 0));
}

// The fingers leave the surface, which then hears nothing of their stop.
void leaveWhileScrolling(Fixture &f) {
    f.play([](const Mouse &mouse) { mouse.enter(kRow); });
    f.play([](const Mouse &mouse) {
        mouse.axis(WL_POINTER_AXIS_SOURCE_FINGER, 2);
        mouse.axis(WL_POINTER_AXIS_SOURCE_FINGER, 2);
        mouse.leave();
    });
    CHECK(!f.host->windowScene()->hasPendingGestures());
    CHECK(!f.list->isDragging());
    f.play([](const Mouse &mouse) {
        mouse.enter(kRow);
        mouse.click(kRow);
    });
    CHECK(f.clicked(0, 0, 1));
}

// The client is busy between a press and its release. It still learns how long the button was down, before a
// frame tells the recognizers how late it is.
void lateRelease(Fixture &f) {
    int taps = 0;
    int longPresses = 0;
    const auto tap = std::make_shared<TapGestureRecognizer>();
    const auto tapTarget = uiui::testing::addAction(tap, [&](auto) { ++taps; });
    const auto hold = std::make_shared<LongPressGestureRecognizer>();
    const auto holdTarget = uiui::testing::addAction(hold, [&](auto) { ++longPresses; });
    const auto view = std::make_shared<View>();
    view->setFrame({0, 0, 50, 40});
    view->addGestureRecognizer(tap);
    view->addGestureRecognizer(hold);
    f.firstButton->superview()->addSubview(view);
    f.play([](const Mouse &mouse) { mouse.enter(kFirst); });
    for (const auto stall : {700ms, 2500ms}) {
        const auto start = now();
        f.send([&](const Mouse &mouse) { Mouse{mouse.pointer, mouse.surface, start}.press(); });
        f.app.roundtrip(); // Dispatched, and the stall begins in its handler.
        f.send([&](const Mouse &mouse) { Mouse{mouse.pointer, mouse.surface, start + 80}.release(); });
        std::this_thread::sleep_for(stall);
        f.settle();
        CHECK(taps == 1 && longPresses == 0);
        taps = longPresses = 0;
    }
    // A button that stays down is a long press.
    f.send([](const Mouse &mouse) { mouse.press(); });
    const double end = wayland::monotonicSeconds() + 3;
    while (longPresses == 0 && wayland::monotonicSeconds() < end) {
        f.app.loop().iterate(20ms);
    }
    CHECK(taps == 0 && longPresses == 1);
    f.play([](const Mouse &mouse) { mouse.release(); });
    CHECK(taps == 0);
}

// Hidden while a button is down: the next press is a new one.
void hiddenWhilePressed(Fixture &f) {
    f.play([](const Mouse &mouse) {
        mouse.enter(kFirst);
        mouse.press();
    });
    f.host->hide();
    f.settle();
    CHECK(!f.host->windowScene()->hasPendingGestures());
    f.play([](const Mouse &mouse) { mouse.leave(); });
    f.host->show();
    f.settle();
    f.play([](const Mouse &mouse) {
        mouse.enter(kSecond);
        mouse.click(kSecond);
    });
    CHECK(f.clicked(0, 1, 0));
}

// A controller that gives the pointer back as it goes does so after the surface went.
void sceneOutlivesHost(Fixture &f) {
    const auto scene = f.host->windowScene();
    f.host.reset();
    scene->setPrefersDrawnPointer(true);
    CHECK(scene->prefersDrawnPointer());
}
} // namespace

int main() {
    run(clicks);
    run(clicks, 4); // Without wl_pointer.frame.
    run(motionAndButtonInOneFrame);
    run(lostRelease);
    run(clickAfterWheel);
    run(leaveWhileScrolling);
    run(lateRelease);
    run(hiddenWhilePressed);
    run(sceneOutlivesHost);
    if (failures == 0) {
        std::puts("pointer input: ok");
    }
    return failures;
}
