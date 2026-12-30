// uiui-probe window|bar|osd|menu   one surface driven by commands on stdin, reporting events on stdout.
//
// Its stdin is watched by the same epoll loop as Wayland, as sd-bus and the other services are.
#include "TestField.h"
#include "ShmOutput.h"
#include "UiUiLinux/LinuxSurface.h"
#include <sys/epoll.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <cstdio>
#include <sstream>

using namespace uiui::wayland;

namespace {
const char *name(LumenGlassClient::State state) {
    constexpr const char *names[] = {"unavailable", "idle", "preparing", "active", "fallback"};
    return names[static_cast<int>(state)];
}

struct Probe final : SurfaceDelegate {
    std::unique_ptr<WaylandApp> app;
    std::unique_ptr<LinuxSurface> surface;
    testing::ShmOutput *output = nullptr;
    testing::TestField field;
    std::vector<GlassCard> cards;
    int framesLeft = 0;
    int silentTicks = 0;
    double fade = 0;
    std::string glassState;
    std::string input;

    bool surfaceUpdate(LinuxSurface &surface, const FrameInfo &frame) override {
        if (framesLeft > 0) {
            --framesLeft;
            output->setNeedsRedraw();
            if (fade != 0 && !cards.empty()) {
                cards.front().opacity = std::clamp(cards.front().opacity + fade, 0.02, 1.0);
            }
            if (frame.resumed) {
                std::printf("animation begins\n");
            }
        } else if (silentTicks > 0) {
            --silentTicks;
        }
        surface.glass().setCards(cards);
        reportGlass();
        return framesLeft > 0 || silentTicks > 0;
    }

    void reportGlass() {
        const auto &glass = surface->glass();
        std::string next = std::string(name(glass.state())) + (glass.isConfirmed() ? " confirmed" : "");
        if (!glass.lastError().empty()) {
            next += " (" + glass.lastError() + ")";
        }
        if (next != glassState) {
            glassState = next;
            std::printf("glass %s\n", glassState.c_str());
        }
    }

    void paint(uint32_t *pixels, int32_t width, int32_t height, double scale) {
        std::fill_n(pixels, size_t(width) * size_t(height), cards.empty() ? 0xFF3060A0u : 0u);
        int client = 0;
        int compositor = 0;
        for (const auto &card : cards) {
            if (surface->glass().isCompositorGlassActive(card.id)) {
                ++compositor;
                continue;
            }
            // The client's own glass: a plain green plate, easy to find in a screenshot.
            ++client;
            for (int y = int(card.y * scale); y < std::min<int>(height, int((card.y + card.height) * scale));
                 ++y) {
                for (int x = int(card.x * scale);
                     x < std::min<int>(width, int((card.x + card.width) * scale));
                     ++x) {
                    pixels[size_t(y) * size_t(width) + size_t(x)] = 0xFF00C000u;
                }
            }
        }
        if (!cards.empty()) {
            std::printf("draw client=%d compositor=%d\n", client, compositor);
        }
    }

    void surfaceDidResize(LinuxSurface &s) override {
        std::printf(
            "size %dx%d scale %.4f pixels %dx%d\n",
            s.size().width,
            s.size().height,
            s.scale(),
            s.pixelSize().width,
            s.pixelSize().height
        );
    }

    void surfaceStateDidChange(LinuxSurface &s) override {
        std::printf(
            "state activated=%d maximized=%d fullscreen=%d\n",
            s.isActivated(),
            s.isMaximized(),
            s.isFullscreen()
        );
    }

    void surfaceCloseRequested(LinuxSurface &s) override {
        std::printf("close requested\n");
        s.hide();
        app->quit(0);
    }

    void surfaceDidClose(LinuxSurface &) override {
        std::printf("closed by the compositor\n");
    }

    void surfaceDidHide(LinuxSurface &) override {
        std::printf("hidden attached=%d bytes=%zu\n", output->isAttached(), output->residentBytes());
    }

    void surfacePointer(LinuxSurface &, const PointerInput &event) override {
        constexpr const char *kinds[] = {"enter", "leave", "motion", "press", "release"};
        const double age = monotonicSeconds() - event.time;
        std::printf(
            "pointer %s %.1f,%.1f button=%#x buttons=%u fresh=%d\n",
            kinds[static_cast<int>(event.kind)],
            event.location.x,
            event.location.y,
            event.button,
            event.buttons,
            age >= 0 && age < 0.5
        );
    }

    void surfaceScroll(LinuxSurface &, const ScrollInput &event) override {
        constexpr const char *sources[] = {"wheel", "finger", "continuous"};
        std::printf(
            "scroll %s delta=%.1f notches=%.2f stopped=%d\n",
            sources[static_cast<int>(event.source)],
            event.delta.y,
            event.notches.y,
            event.stopped
        );
    }

    void surfaceKey(LinuxSurface &s, const KeyInput &event) override {
        std::printf(
            "key %u text=[%s] pressed=%d repeats=%d modifiers=%u\n",
            event.keycode,
            event.text.c_str(),
            event.pressed,
            event.repeats,
            event.modifiers
        );
        if (!event.pressed || (event.modifiers & (ModifierControl | ModifierAlt | ModifierLogo))) {
            return;
        }
        if (event.keysym == XKB_KEY_BackSpace) {
            field.deleteBackward();
        } else if (!event.text.empty()) {
            field.commitText(event.text);
        } else {
            return;
        }
        s.textInputStateDidChange();
        s.requestFrame();
    }

    void surfaceKeyboardFocus(LinuxSurface &, bool focused) override {
        std::printf("keyboard focus=%d\n", focused);
    }

    void command(const std::string &line) {
        std::istringstream words(line);
        std::string verb;
        words >> verb;
        if (verb == "show") {
            surface->show();
        } else if (verb == "hide") {
            surface->hide();
        } else if (verb == "redraw") {
            output->setNeedsRedraw();
            surface->requestFrame();
        } else if (verb == "animate") {
            words >> framesLeft >> fade;
            surface->requestFrame();
        } else if (verb == "tick") {
            words >> silentTicks;
            surface->requestFrame();
        } else if (verb == "region") {
            std::vector<Rect> rects;
            std::string first;
            words >> first;
            if (first == "all") {
                surface->setInputRegion(std::nullopt);
                return;
            }
            if (first != "none") {
                Rect rect{std::stod(first)};
                words >> rect.y >> rect.width >> rect.height;
                rects.push_back(rect);
            }
            surface->setInputRegion(rects);
        } else if (verb == "card") {
            GlassCard card;
            words >> card.id >> card.x >> card.y >> card.width >> card.height >> card.cornerRadius >>
                card.opacity;
            std::erase_if(cards, [&](const GlassCard &other) { return other.id == card.id; });
            cards.push_back(card);
            output->setNeedsRedraw();
            surface->requestFrame();
        } else if (verb == "no-cards") {
            cards.clear();
            output->setNeedsRedraw();
            surface->requestFrame();
        } else if (verb == "resize") {
            auto config = surface->layerConfig();
            words >> config.size.width >> config.size.height;
            surface->setLayerConfig(config);
        } else if (verb == "maximize") {
            surface->setMaximized(true);
        } else if (verb == "text") {
            surface->setTextInputClient(&field);
        } else if (verb == "no-text") {
            surface->setTextInputClient(nullptr);
        } else if (verb == "cursor") {
            surface->setCursor(CursorShape::Text);
        } else if (verb == "field") {
            std::printf("field text=[%s] preedit=[%s]\n", field.text.c_str(), field.preedit.c_str());
        } else if (verb == "stats") {
            const auto &loop = app->loop().stats();
            const auto &stats = surface->stats();
            reportGlass();
            std::printf(
                "stats wakeups=%llu timers=%llu updates=%llu presents=%llu callbacks=%llu commits=%llu\n",
                static_cast<unsigned long long>(loop.wakeups),
                static_cast<unsigned long long>(loop.timerFires),
                static_cast<unsigned long long>(stats.updates),
                static_cast<unsigned long long>(stats.presents),
                static_cast<unsigned long long>(stats.frameCallbacks),
                static_cast<unsigned long long>(stats.stateCommits)
            );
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
    Probe probe;
    std::string error;
    probe.app = WaylandApp::connect(&error);
    if (!probe.app) {
        std::printf("no connection: %s\n", error.c_str());
        return 1;
    }
    const auto has = probe.app->capabilities();
    std::printf(
        "capabilities layer=%d fractional=%d cursor=%d text=%d decorations=%d glass=%d\n",
        has.layerShell,
        has.fractionalScale,
        has.cursorShape,
        has.textInput,
        has.serverDecorations,
        has.lumenGlass
    );
    auto output = std::make_unique<testing::ShmOutput>(
        [&](uint32_t *pixels, int32_t width, int32_t height, double scale) {
            probe.paint(pixels, width, height, scale);
        }
    );
    probe.output = output.get();
    const std::string kind = argc > 1 ? argv[1] : "window";
    if (kind == "window") {
        probe.surface = LinuxSurface::createToplevel(
            *probe.app,
            {.title = "프로브 Probe",
             .appId = "uiui-probe",
             .size = {600, 400},
             .minimumSize = {},
             .maximumSize = {}},
            std::move(output),
            probe
        );
    } else {
        auto config = kind == "bar"   ? panels::bar(40)
                      : kind == "osd" ? panels::osd({280, 64})
                                      : panels::startMenu({420, 520});
        probe.surface = LinuxSurface::createLayer(*probe.app, config, std::move(output), probe);
    }
    probe.surface->show();
    const auto commands =
        probe.app->loop().watch(STDIN_FILENO, EPOLLIN, [&](uint32_t) { probe.readCommands(); });
    const int code = probe.app->run();
    if (!probe.app->connectionError().empty()) {
        std::printf("connection lost: %s\n", probe.app->connectionError().c_str());
    }
    probe.surface.reset();
    std::printf("exit %d\n", code);
    return code;
}
