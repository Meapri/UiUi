// Who draws the glass of a panel in each frame that reaches the screen, against a compositor in this process:
// it has a layer shell and lumen-glass, and looks into every buffer it is given.
//
// UiUi's glass has no backdrop on a layer surface. A frame of it between frames of the compositor's is a flash,
// so none may be shown while the compositor is willing.
#include "Check.h"
#include "GlassCompositor.h"
#include "ShmOutput.h"
#include "UiUiLinux/LinuxSurface.h"
#include "UiUiLinux/WaylandApp.h"
#include <memory>
#include <string>
#include <vector>

using namespace uiui::wayland;
using namespace uiui::wayland::testing;
using namespace std::chrono_literals;

namespace {
// ---- Panel ----

GlassCard card(double opacity) {
    return {
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 100,
        .height = 100,
        .cornerRadius = 10,
        .cornerPower = {},
        .profile = GlassProfile::Regular,
        .ink = GlassInk::Dark,
        .opacity = opacity,
    };
}

// Shows one card. A letter of `script` is a shown frame: 1 has the card, 0 has none visible.
struct Panel final : SurfaceDelegate {
    std::string script;
    bool announces = true;
    size_t shown = 0;
    bool drawsGlass = false;
    WaylandApp *app = nullptr;
    std::unique_ptr<LinuxSurface> surface;

    bool surfaceUpdate(LinuxSurface &target, const FrameInfo &) override {
        shown = size_t(target.stats().presents - before);
        const bool visible = shown < script.size() && script[shown] == '1';
        auto &glass = target.glass();
        if (announces && !target.isMapped()) {
            glass.expectCards({card(1)});
        }
        // Every frame moves it.
        glass.setCards(visible ? std::vector{card(1 - 0.01 * double(shown))} : std::vector<GlassCard>{});
        drawsGlass = visible && !glass.isCompositorGlassActive(1);
        target.output().setNeedsRedraw();
        return true;
    }

    void show(std::string frames) {
        script = std::move(frames);
        before = surface->stats().presents;
        surface->show();
        const double limit = monotonicSeconds() + 5;
        while (surface->stats().presents - before < script.size() && monotonicSeconds() < limit) {
            app->loop().iterate(20ms);
        }
        CHECK(surface->stats().presents - before == script.size());
    }

    uint64_t before = 0;
};

std::string run(Answer answer, const std::function<void(Panel &)> &test) {
    Compositor compositor(answer);
    {
        std::string error;
        const auto app = WaylandApp::connect(&error);
        CHECK(app);
        Panel panel;
        panel.app = app.get();
        panel.surface = LinuxSurface::createLayer(
            *app,
            {.nameSpace = "test", .output = {}, .size = {100, 100}, .margins = {}},
            std::make_unique<testing::ShmOutput>([&](uint32_t *pixels, int32_t, int32_t, double) {
                *pixels = panel.drawsGlass ? kClientGlass : kNoGlass;
            }),
            panel
        );
        test(panel);
        panel.surface.reset();
        app->roundtrip();
    }
    compositor.stop();
    return compositor.log;
}

void is(const char *what, const std::string &log, const std::string &expected) {
    if (log != expected) {
        ++failures;
        std::fprintf(stderr, "%s: %s instead of %s\n", what, log.c_str(), expected.c_str());
    }
}
} // namespace

int main() {
    is("a panel appears", run(Answer::Accept, [](Panel &panel) { panel.show("1111"); }), "PCCCCU");
    is("it fades in", run(Answer::Accept, [](Panel &panel) { panel.show("0111"); }), "P-CCCU");
    is("without telling first", run(Answer::Accept, [](Panel &panel) {
           panel.announces = false;
           panel.show("0111");
       }), "-PCCCU");
    is("a card goes and comes back", run(Answer::Accept, [](Panel &panel) { panel.show("110011"); }), "PCC--CCU");
    is("every opening", run(Answer::Accept, [](Panel &panel) {
           for (int opening = 0; opening < 3; ++opening) {
               panel.show("011");
               panel.surface->hide();
           }
       }), "P-CCUP-CCUP-CCU");
    is("closed before the answer", run(Answer::Accept, [](Panel &panel) {
           holdsAnswer = true;
           panel.surface->show();
           for (int pass = 0; pass < 100 && panel.surface->glass().state() != LumenGlassClient::State::Preparing;
                ++pass) {
               panel.app->loop().iterate(1ms);
           }
           CHECK(panel.surface->glass().state() == LumenGlassClient::State::Preparing);
           panel.surface->hide();
           holdsAnswer = false;
           panel.show("111");
       }), "PPCCCU");
    is("refused", run(Answer::Reject, [](Panel &panel) {
           panel.announces = false;
           panel.show("111");
       }), "PcccU");
    is("no answer", run(Answer::Silence, [](Panel &panel) { panel.show("111"); }), "PcccU");
    return failures;
}
