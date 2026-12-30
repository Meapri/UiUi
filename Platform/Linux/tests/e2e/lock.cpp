// uiui-lock   locks the session with a UiUi scene on every output, driven by lines on stdin.
//
// Each scene is a striped wallpaper under a glass card with a text field on it. The field is the first
// responder and a TextInputClient, so anything that wanted to attach an input method would.
#include "UiUi/Views/VisualEffectView/VisualEffectView.h"
#include "UiUiLinux/IprVulkanSurfaceBackend.h"
#include "UiUiLinux/LinuxTextField.h"
#include "UiUiLinux/UiUiLinuxHost.h"
#include <sys/epoll.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <cstdio>
#include <map>
#include <string>

using namespace uiui;

namespace {
struct Screen {
    std::shared_ptr<View> root = std::make_shared<View>();
    std::shared_ptr<VisualEffectView> glass =
        std::make_shared<VisualEffectView>(GlassEffect::effectWithStyle(GlassEffectStyle::Regular));
    std::shared_ptr<LinuxTextField> field = std::make_shared<LinuxTextField>();
    std::unique_ptr<LinuxHost> host;

    std::shared_ptr<ViewController> makeController() {
        for (int stripe = 0; stripe < 16; ++stripe) {
            auto view = std::make_shared<View>();
            view->setFrame({stripe * 80.0, 0, 80, 1600});
            view->setBackgroundColor(stripe % 2 ? Color(0.9f, 0.3f, 0.1f, 1) : Color(0.1f, 0.3f, 0.9f, 1));
            root->addSubview(view);
        }
        glass->setFrame({440, 250, 400, 300});
        glass->setContinuousCornerRadius(40);
        root->addSubview(glass);
        field->setFrame({40, 200, 320, 40});
        field->setPlaceholder("Password");
        glass->contentView()->addSubview(field);
        auto controller = std::make_shared<ViewController>();
        controller->setView(root);
        return controller;
    }
};

struct App {
    std::unique_ptr<wayland::WaylandApp> app;
    std::shared_ptr<ipr::vulkan::Device> device;
    std::unique_ptr<wayland::SessionLock> lock;
    std::map<std::string, Screen> screens;
    // Return unlocks and exits, inside the key handler.
    bool isArmed = false;
    std::string input;

    void coverOutputs() {
        for (const auto &info : app->outputs()) {
            if (info.name.empty()) {
                continue;
            }
            auto &screen = screens[info.name];
            if (!screen.host) {
                screen.host = LinuxHost::createLockScreen(
                    *app, *lock, info.name, std::make_unique<wayland::IprVulkanSurfaceBackend>(device), [&] {
                        return screen.makeController();
                    }
                );
                screen.host->setKeyHandler([this](const auto &event) { return key(event); });
                screen.host->setClosedHandler([name = info.name] {
                    std::printf("closed %s\n", name.c_str());
                });
            }
            screen.host->show();
        }
    }

    bool key(const wayland::KeyInput &event) {
        if (!event.pressed) {
            return false;
        }
        std::printf(
            "key sym=%x text=[%s] caps=%d\n",
            event.keysym,
            event.text.c_str(),
            (event.modifiers & wayland::ModifierCapsLock) != 0
        );
        if (event.keysym == XKB_KEY_Return && isArmed) {
            lock->unlock();
            std::printf("unlocked by Return locked=%d\n", lock->isLocked());
            app->quit(0);
            return true;
        }
        return false;
    }

    void acquire() {
        lock = wayland::SessionLock::acquire(*app);
        std::printf("acquired %d\n", lock != nullptr);
        if (!lock) {
            return;
        }
        const double start = wayland::monotonicSeconds();
        lock->setLockedHandler([start] {
            std::printf("locked after %.0f ms\n", (wayland::monotonicSeconds() - start) * 1000);
        });
        lock->setFinishedHandler([this] { std::printf("finished locked=%d\n", lock->isLocked()); });
        coverOutputs();
        app->setOutputsChangedHandler([this] {
            if (lock) {
                coverOutputs();
            }
        });
    }

    void report() {
        for (auto &[name, screen] : screens) {
            const auto &surface = screen.host->surface();
            const auto size = surface.size();
            const auto pixels = surface.pixelSize();
            std::printf(
                "stats output=%s shown=%d mapped=%d size=%dx%d pixels=%dx%d scale=%.2f client=%d active=%d "
                "presents=%llu\n",
                name.c_str(),
                surface.isShown(),
                surface.isMapped(),
                size.width,
                size.height,
                pixels.width,
                pixels.height,
                surface.scale(),
                screen.glass->glassGroupViewForTesting() &&
                    !std::shared_ptr<View>(screen.glass->allSubviews().front())->isHidden(),
                screen.field->isActive(),
                static_cast<unsigned long long>(surface.stats().presents)
            );
        }
    }

    void command(const std::string &line) {
        if (line == "lock") {
            acquire();
        } else if (line == "unlock") {
            lock->unlock();
            std::printf("unlock returned locked=%d\n", lock->isLocked());
        } else if (line == "abandon") {
            lock.reset();
            std::printf("abandoned\n");
        } else if (line == "arm") {
            isArmed = true;
        } else if (line == "focus" || line == "unfocus") {
            for (auto &[name, screen] : screens) {
                line == "focus" ? screen.field->becomeFirstResponder() : screen.field->resignFirstResponder();
                screen.host->textInputStateDidChange();
            }
        } else if (line == "field") {
            for (auto &[name, screen] : screens) {
                std::printf(
                    "field output=%s text=[%s] preedit=[%s]\n",
                    name.c_str(),
                    screen.field->text().c_str(),
                    screen.field->preedit().c_str()
                );
            }
        } else if (line == "stats") {
            report();
        } else if (line == "quit") {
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

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    App test;
    std::string error;
    test.app = wayland::WaylandApp::connect(&error);
    test.device = wayland::IprVulkanSurfaceBackend::createDevice();
    if (!test.app || !test.device) {
        std::printf("no %s: %s\n", test.app ? "Vulkan device" : "connection", error.c_str());
        return 1;
    }
    std::printf("ready session-lock=%d\n", test.app->hasSessionLock());
    const auto commands =
        test.app->loop().watch(STDIN_FILENO, EPOLLIN, [&](uint32_t) { test.readCommands(); });
    const int code = test.app->run();
    if (!test.app->connectionError().empty()) {
        std::printf("connection error: %s\n", test.app->connectionError().c_str());
    }
    test.screens.clear();
    test.lock.reset();
    std::printf("exit %d\n", code);
    return code;
}
