// uiui-kitgallery [--dark | --light] [--stats]
//
// --stats prints when the first frame was presented, and answers "stats", "field" and "quit" on stdin.
#include "GalleryView.h"
#include "UiUiLinux/IprVulkanSurfaceBackend.h"
#include "UiUiLinux/UiUiLinuxHost.h"
#include <sys/epoll.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string_view>

using namespace uiui;

namespace {
// The desktop's setting.
bool prefersDark() {
    const char *home = std::getenv("HOME");
    std::string theme;
    std::ifstream(std::string(home ? home : "") + "/.local/state/system-theme") >> theme;
    return theme == "dark";
}

long long now() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

// Commands for the tests (Platform/Linux/tests/e2e/gallery.sh).
class Console {
    public:
    Console(wayland::WaylandApp &app, LinuxHost &host, std::shared_ptr<LinuxTextField> field)
        : app_(app), host_(host), field_(std::move(field)),
          firstFrame_(app.loop(), [this] { reportFirstFrame(); }),
          input_(app.loop().watch(STDIN_FILENO, EPOLLIN, [this](uint32_t) { read(); })) {
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        std::printf("started %lld\n", now());
        firstFrame_.start(std::chrono::microseconds(500), std::chrono::microseconds(500));
    }

    private:
    void reportFirstFrame() {
        if (host_.surface().stats().presents > 0) {
            std::printf("presented %lld\n", now());
            firstFrame_.stop();
        }
    }

    void read() {
        char buffer[256];
        const ssize_t size = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        const std::string_view command(buffer, size > 0 ? size_t(size) : 0);
        if (command.starts_with("stats")) {
            const auto &stats = host_.surface().stats();
            std::printf(
                "stats updates=%llu presents=%llu wakeups=%llu\n",
                static_cast<unsigned long long>(stats.updates),
                static_cast<unsigned long long>(stats.presents),
                static_cast<unsigned long long>(app_.loop().stats().wakeups)
            );
        } else if (command.starts_with("field")) {
            std::printf("field text=[%s] preedit=[%s]\n", field_->text().c_str(), field_->preedit().c_str());
        } else {
            app_.quit();
        }
    }

    wayland::WaylandApp &app_;
    LinuxHost &host_;
    std::shared_ptr<LinuxTextField> field_;
    wayland::Timer firstFrame_;
    std::unique_ptr<wayland::EventLoop::Watch> input_;
};
} // namespace

int main(int argc, char **argv) {
    bool dark = prefersDark();
    bool stats = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--dark" || argument == "--light") {
            dark = argument == "--dark";
        } else if (argument == "--stats") {
            stats = true;
        } else {
            std::fprintf(stderr, "usage: uiui-kitgallery [--dark | --light] [--stats]\n");
            return 2;
        }
    }
    std::string error;
    const auto app = wayland::WaylandApp::connect(&error);
    if (!app) {
        std::fprintf(stderr, "uiui-kitgallery: %s\n", error.c_str());
        return 1;
    }
    const auto device = wayland::IprVulkanSurfaceBackend::createDevice();
    if (!device) {
        std::fprintf(stderr, "uiui-kitgallery: no Vulkan device can present to Wayland\n");
        return 1;
    }
    constexpr wayland::Size size{int32_t(GalleryView::preferredSize.width), int32_t(GalleryView::preferredSize.height)};
    std::shared_ptr<GalleryView> gallery;
    // Declared after the device: the host goes first.
    std::unique_ptr<LinuxHost> host;
    host = LinuxHost::createWindow(
        *app,
        {.title = "UiUi KitGallery",
         .appId = "uiui-kitgallery",
         .size = size,
         // A window of one size floats in a tiling compositor.
         .minimumSize = size,
         .maximumSize = size},
        std::make_unique<wayland::IprVulkanSurfaceBackend>(device),
        [&] {
            gallery = GalleryView::create(dark, [&host](bool isDark) {
                host->setAppearance(isDark ? UserInterfaceStyle::Dark : UserInterfaceStyle::Light);
            });
            auto controller = std::make_shared<ViewController>();
            controller->setView(gallery);
            return controller;
        }
    );
    host->setAppearance(dark ? UserInterfaceStyle::Dark : UserInterfaceStyle::Light);
    host->setCloseHandler([&] { app->quit(); });
    host->show();
    std::unique_ptr<Console> console;
    if (stats) {
        console = std::make_unique<Console>(*app, *host, gallery->textField());
    }
    const int code = app->run();
    console.reset();
    gallery.reset();
    host.reset();
    if (!app->connectionError().empty()) {
        std::fprintf(stderr, "uiui-kitgallery: %s\n", app->connectionError().c_str());
    }
    return code;
}
