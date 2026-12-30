// uiui-host window|menu|menu-hidden|agent|controls   a UiUi scene in a LinuxHost, driven like uiui-probe.
//
// Views, top to bottom: a glass platter with a button on it, a text field, and a scroll view. Or for
// `controls`: a glass card with a slider and a segmented control, a scrolling list of glass rows, and one more
// glass card below it.
#include "UiUi/Application/Application.h"
#include "UiUi/Views/Button/Button.h"
#include "UiUi/Gestures/HoverGestureRecognizer/HoverGestureRecognizer.h"
#include "UiUi/Views/LiquidLens/LiquidLensView.h"
#include "UiUi/Views/ScrollView/ScrollView.h"
#include "UiUi/Views/SegmentedControl/SegmentedControl.h"
#include "UiUi/Views/Slider/Slider.h"
#include "UiUi/Views/VisualEffectView/VisualEffectView.h"
#include "UiUiLinux/IprVulkanSurfaceBackend.h"
#include "UiUiLinux/LinuxImages.h"
#include "UiUiLinux/LinuxTextField.h"
#include "UiUiLinux/UiUiLinuxHost.h"
#include "Vulkan/RenderOutput.h"
#include <sys/epoll.h>
#include <unistd.h>
#include <cstdio>
#include <sstream>

using namespace uiui;

namespace {
struct App {
    std::unique_ptr<wayland::WaylandApp> app;
    std::shared_ptr<ipr::vulkan::Device> device;
    std::unique_ptr<LinuxHost> host;
    wayland::IprVulkanSurfaceBackend *backend = nullptr;
    std::shared_ptr<View> root = std::make_shared<View>();
    std::shared_ptr<VisualEffectView> glass;
    std::shared_ptr<View> backdrop;
    std::shared_ptr<Button> button = std::make_shared<Button>();
    std::shared_ptr<LinuxTextField> field = std::make_shared<LinuxTextField>();
    std::shared_ptr<ScrollView> scroll = std::make_shared<ScrollView>();
    std::shared_ptr<Slider> slider = std::make_shared<Slider>();
    std::shared_ptr<SegmentedControl> segments = std::make_shared<SegmentedControl>();
    std::shared_ptr<HoverGestureRecognizer> hover = std::make_shared<HoverGestureRecognizer>();
    // The rows of the list, then the card below it.
    std::vector<std::shared_ptr<VisualEffectView>> cards;
    std::string input;

    void hoverDidChange(GestureRecognizer &sender) {
        if (sender.state() == GestureState::Began) {
            std::printf("hover began\n");
        } else if (sender.state() == GestureState::Ended) {
            std::printf("hover ended\n");
        } else if (sender.state() == GestureState::Cancelled) {
            std::printf("hover cancelled\n");
        }
    }

    std::shared_ptr<VisualEffectView> addGlass(const std::shared_ptr<View> &parent, ipr::Rect frame) {
        auto view =
            std::make_shared<VisualEffectView>(GlassEffect::effectWithStyle(GlassEffectStyle::Regular));
        view->setFrame(frame);
        view->setContinuousCornerRadius(24);
        parent->addSubview(view);
        return view;
    }

    static std::shared_ptr<ViewController> controllerFor(const std::shared_ptr<View> &view) {
        auto controller = std::make_shared<ViewController>();
        controller->setView(view);
        return controller;
    }

    std::shared_ptr<ViewController> makeControls(const std::shared_ptr<App> &self) {
        glass = addGlass(root, {20, 20, 380, 180});
        slider->setFrame({20, 30, 340, 40});
        slider->setValue(0.5f);
        glass->contentView()->addSubview(slider);
        std::vector<Segment> titles(3);
        titles[0].title = "One";
        titles[1].title = "Two";
        titles[2].title = "Three";
        segments->setSegments(std::move(titles));
        segments->setSelectedSegmentIndex(0);
        segments->setFrame({20, 110, 340, 36});
        glass->contentView()->addSubview(segments);
        hover->addTarget(self, &App::hoverDidChange);
        glass->addGestureRecognizer(hover);
        scroll->setFrame({20, 220, 380, 130});
        scroll->setContentSize({380, 600});
        root->addSubview(scroll);
        for (const double top : {5.0, 145.0, 285.0}) {
            cards.push_back(addGlass(scroll, {0, top, 380, 120}));
        }
        cards.push_back(addGlass(root, {20, 360, 380, 140}));
        return controllerFor(root);
    }

    // Whose glass is on screen: c for the compositor's, u for UiUi's.
    void reportControls() {
        std::string owners;
        const auto add = [&](const std::shared_ptr<VisualEffectView> &view) {
            owners += std::shared_ptr<View>(view->allSubviews().front())->isHidden() ? 'c' : 'u';
        };
        add(glass);
        std::ranges::for_each(cards, add);
        size_t pointers = 0;
        for (const auto &view : host->contentWindow()->subviews()) {
            pointers += view->layer()->name() == "DrawnPointerView";
        }
        std::printf(
            "controls glass=%s lift=%.1f value=%.2f segment=%zu pointers=%zu draws=%d offset=%.0f\n",
            owners.c_str(),
            slider->liquidLensView()->liftProgress(),
            slider->value(),
            segments->selectedSegmentIndex().value_or(99),
            pointers,
            host->windowScene()->drawsPointer(),
            scroll->contentOffset().y
        );
    }

    std::shared_ptr<ViewController> makeController() {
        const auto traits = Application::baseFallbackTraitCollection();
        std::printf(
            "built scale=%.2f dark=%d width=%d\n",
            traits.displayScale,
            traits.userInterfaceStyle == UserInterfaceStyle::Dark,
            traits.horizontalSizeClass == UserInterfaceSizeClass::Regular
        );
        glass = std::make_shared<VisualEffectView>(GlassEffect::effectWithStyle(GlassEffectStyle::Regular));
        glass->setFrame({20, 20, 380, 300});
        glass->setContinuousCornerRadius(24);
        root->addSubview(glass);
        button->setTitle("Press");
        button->setFrame({40, 40, 120, 44});
        button->addAction(
            [](const auto &...) { std::printf("button pressed\n"); }, ControlEvent::TouchUpInside
        );
        glass->contentView()->addSubview(button);
        field->setFrame({20, 340, 380, 40});
        field->setBackgroundColor(Color(1, 1, 1, 1));
        field->setPlaceholder("Text");
        field->setOnChange([](LinuxTextField &sender) {
            std::printf("changed [%s]\n", sender.displayText().c_str());
        });
        field->setOnSubmit([](LinuxTextField &sender) {
            std::printf("submitted [%s]\n", sender.text().c_str());
        });
        field->setOnCancel([](LinuxTextField &) { std::printf("cancelled\n"); });
        root->addSubview(field);
        scroll->setFrame({20, 390, 380, 110});
        scroll->setContentSize({380, 2000});
        scroll->setBackgroundColor(Color(0.2f, 0.4f, 0.8f, 1));
        root->addSubview(scroll);
        return controllerFor(root);
    }

    void report() {
        constexpr const char *names[] = {"unavailable", "idle", "preparing", "active", "fallback"};
        const auto &client = host->surface().glass();
        const auto &loop = app->loop().stats();
        const auto &stats = host->surface().stats();
        const auto group = glass->glassGroupViewForTesting();
        std::printf(
            "stats glass=%s client=%d updates=%llu presents=%llu wakeups=%llu scale=%.2f offset=%.1f "
            "images=%zu\n",
            names[static_cast<int>(client.state())],
            group && !std::shared_ptr<View>(glass->allSubviews().front())->isHidden(),
            static_cast<unsigned long long>(stats.updates),
            static_cast<unsigned long long>(stats.presents),
            static_cast<unsigned long long>(loop.wakeups),
            glass->traitCollection().displayScale,
            scroll->contentOffset().y,
            backend->windowOutput().swapchainImageCount()
        );
    }

    void command(const std::string &line) {
        std::istringstream words(line);
        std::string verb;
        words >> verb;
        if (verb == "show") {
            host->show();
        } else if (verb == "hide") {
            host->hide();
        } else if (verb == "stats") {
            report();
        } else if (verb == "dark") {
            host->setAppearance(UserInterfaceStyle::Dark);
        } else if (verb == "fade") {
            double alpha = 1;
            words >> alpha;
            View::animate(0.3, [this, alpha] { glass->setAlpha(alpha); });
        } else if (verb == "move") {
            double x = 20;
            words >> x;
            View::animate(0.3, [this, x] { glass->setFrame({x, 20, 380, 300}); });
        } else if (verb == "backdrop") {
            // Content under the glass: the compositor's glass would lie below it.
            backdrop = std::make_shared<View>();
            backdrop->setFrame({100, 100, 50, 50});
            backdrop->setBackgroundColor(Color(1, 0, 0, 1));
            root->insertSubview(backdrop, 0);
        } else if (verb == "no-backdrop") {
            backdrop->removeFromSuperview();
        } else if (verb == "field") {
            std::printf(
                "field text=[%s] preedit=[%s] selection=%zu-%zu active=%d blinks=%d\n",
                field->text().c_str(),
                field->preedit().c_str(),
                field->anchor(),
                field->caret(),
                field->isActive(),
                field->isCaretBlinking()
            );
        } else if (verb == "controls") {
            reportControls();
        } else if (verb == "offset") {
            double y = 0;
            words >> y;
            scroll->setContentOffset({0, y});
        } else if (verb == "focus") {
            field->becomeFirstResponder();
            host->textInputStateDidChange();
        } else if (verb == "clear") {
            field->setText("");
        } else if (verb == "quit") {
            app->quit(0);
        } else {
            std::printf("unknown command %s\n", line.c_str());
        }
    }

    void readCommands() {
        char buffer[512];
        const ssize_t size = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (size <= 0) {
            app->quit(0);
            return;
        }
        input.append(buffer, static_cast<size_t>(size));
        for (size_t end; (end = input.find('\n')) != std::string::npos; input.erase(0, end + 1)) {
            command(input.substr(0, end));
        }
    }
};
} // namespace

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const auto self = std::make_shared<App>();
    App &test = *self;
    std::string error;
    test.app = wayland::WaylandApp::connect(&error);
    test.device = wayland::IprVulkanSurfaceBackend::createDevice();
    if (!test.app || !test.device) {
        std::printf("no %s: %s\n", test.app ? "Vulkan device" : "connection", error.c_str());
        return 1;
    }
    auto backend = std::make_unique<wayland::IprVulkanSurfaceBackend>(test.device);
    test.backend = backend.get();
    const std::string_view kind = argc > 1 ? argv[1] : "menu";
    const auto make = [&] { return kind == "controls" ? test.makeControls(self) : test.makeController(); };
    if (kind == "window") {
        test.host = LinuxHost::createWindow(
            *test.app,
            {.title = "UiUi host",
             .appId = "uiui-host",
             .size = {600, 520},
             .minimumSize = {},
             .maximumSize = {}},
            std::move(backend),
            make
        );
        test.host->setCloseHandler([&] {
            std::printf("close requested\n");
            test.app->quit(0);
        });
    } else {
        // The quick agent takes the keyboard exclusively, the menu on demand.
        const bool exclusive = kind == "agent";
        const wayland::Size size{420, 520};
        test.host = LinuxHost::createPanel(
            *test.app,
            exclusive ? wayland::panels::quickAgent(size) : wayland::panels::startMenu(size),
            std::move(backend),
            make
        );
    }
    if (kind != "menu-hidden") {
        test.host->show();
    }
    const auto commands =
        test.app->loop().watch(STDIN_FILENO, EPOLLIN, [&](uint32_t) { test.readCommands(); });
    const int code = test.app->run();
    test.host.reset();
    std::printf("exit %d\n", code);
    return code;
}
