// LinuxHost::setAdaptiveAppearance against a compositor in this process: a real scene, drawn by nobody.
#include "Check.h"
#include "CountAllocations.h"
#include "GlassCompositor.h"
#include "ShmOutput.h"
#include "UiUi/Application/Application.h"
#include "UiUi/Views/VisualEffectView/VisualEffectView.h"
#include "UiUiLinux/UiUiLinuxHost.h"
#include <memory>
#include <tuple>
#include <vector>

using namespace uiui;
using namespace uiui::wayland::testing;
using Style = UserInterfaceStyle;

namespace {
constexpr uint32_t kLight = LUMEN_GLASS_SURFACE_V1_TONE_LIGHT;
constexpr uint32_t kDark = LUMEN_GLASS_SURFACE_V1_TONE_DARK;
// The last word of a card.
constexpr uint32_t kLightInk = 1;
constexpr uint32_t kDarkInk = 2;

class Renderer final : public ipr::LayerRenderer {
    void rootLayerDidChange() override {
        requestRedraw();
    }

    void layerDidChange(ipr::Layer &, ipr::LayerChange) override {
        requestRedraw();
    }

    bool renderFrame() override {
        return true;
    }
};

class Output final : public wayland::LayerTreeOutput {
    public:
    ipr::LayerRenderer &renderer() override {
        return renderer_;
    }

    bool attachWayland(wl_display *display, wl_surface *surface, int32_t width, int32_t height) override {
        return shm_.attachWayland(display, surface, width, height);
    }

    void resizeWayland(int32_t width, int32_t height) override {
        shm_.resizeWayland(width, height);
    }

    void detachWayland() override {
        shm_.detachWayland();
    }

    bool isAttached() const override {
        return shm_.isAttached();
    }

    void setRenderScale(double scale) override {
        shm_.setRenderScale(scale);
    }

    void setNeedsRedraw() override {
        shm_.setNeedsRedraw();
    }

    bool needsRedraw() const override {
        return shm_.needsRedraw() || renderer_.needsRedraw();
    }

    bool renderAndPresent() override {
        renderer_.renderIfNeeded();
        return shm_.renderAndPresent();
    }

    private:
    Renderer renderer_;
    ShmOutput shm_{[](uint32_t *pixels, int32_t, int32_t, double) { *pixels = kNoGlass; }};
};

// Notes every appearance it is told of.
struct Content final : View {
    std::vector<Style> styles;

    void traitCollectionDidChange(const TraitCollection &previous) override {
        View::traitCollectionDidChange(previous);
        if (previous.userInterfaceStyle != traitCollection().userInterfaceStyle) {
            styles.push_back(traitCollection().userInterfaceStyle);
        }
    }
};

struct Fixture {
    Compositor &compositor;
    wayland::WaylandApp &app;
    std::shared_ptr<Content> content = std::make_shared<Content>();
    std::vector<Style> handled;
    std::unique_ptr<LinuxHost> host;

    Fixture(Compositor &server, wayland::WaylandApp &client) : compositor(server), app(client) {
        host = LinuxHost::createPanel(
            app,
            {.nameSpace = "test", .output = {}, .size = {200, 100}, .margins = {}},
            std::make_unique<Output>(),
            [this] {
                auto glass = std::make_shared<VisualEffectView>(
                    GlassEffect::effectWithStyle(GlassEffectStyle::Regular)
                );
                glass->setFrame({10, 10, 180, 80});
                content->addSubview(glass);
                auto controller = std::make_shared<ViewController>();
                controller->setView(content);
                return controller;
            }
        );
        content->styles.clear();
        host->setEffectiveAppearanceChangedHandler([this](Style style) {
            // The scene is already there.
            CHECK(host->effectiveAppearance() == style);
            CHECK(content->traitCollection().userInterfaceStyle == style);
            handled.push_back(style);
        });
    }

    const wayland::LinuxSurface::Stats &stats() const {
        return host->surface().stats();
    }

    // Until nothing moves any more.
    void settle() {
        const double limit = wayland::monotonicSeconds() + 5;
        for (int quiet = 0; quiet < 4 && wayland::monotonicSeconds() < limit; ++quiet) {
            const auto updates = stats().updates;
            app.roundtrip();
            app.loop().iterate(20ms);
            if (stats().updates != updates) {
                quiet = -1;
            }
        }
        CHECK(wayland::monotonicSeconds() < limit);
    }

    void show() {
        host->show();
        settle();
        CHECK(host->surface().glass().state() == wayland::LumenGlassClient::State::Active);
    }

    void tone(uint32_t tone, uint32_t luma, int times = 1) {
        compositor.sendTone(tone, luma, times);
        settle();
    }

    bool is(Style style) const {
        return host->effectiveAppearance() == style && content->traitCollection().userInterfaceStyle == style;
    }

    // Whether that is all the handler and the views heard since the last call.
    bool heard(const std::vector<Style> &expected) {
        const bool result = handled == expected && content->styles == expected;
        handled.clear();
        content->styles.clear();
        return result;
    }
};

void run(uint32_t version, const std::function<void(Fixture &)> &test) {
    Compositor compositor(Answer::Accept, version);
    {
        const auto app = wayland::WaylandApp::connect();
        CHECK(app);
        Fixture fixture(compositor, *app);
        test(fixture);
        // Destroying it says nothing, even with a tone to forget.
        fixture.heard({});
        fixture.host.reset();
        CHECK(fixture.heard({}));
        app->roundtrip();
    }
    compositor.stop();
}

void offByDefault(Fixture &f) {
    CHECK(!f.host->adaptiveAppearance());
    f.show();
    f.tone(kDark, 100);
    CHECK(f.is(Style::Light) && f.heard({}));
    f.host->setAppearance(Style::Dark);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
    f.host->setAppearance(Style::Dark);
    f.tone(kLight, 900);
    CHECK(f.is(Style::Dark) && f.heard({}));

    // Turning it on and off takes effect at once.
    f.host->setAdaptiveAppearance(true);
    CHECK(f.host->adaptiveAppearance());
    CHECK(f.is(Style::Light) && f.heard({Style::Light}));
    f.host->setAdaptiveAppearance(false);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
}

void followsTheBackdrop(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    CHECK(f.is(Style::Light));
    f.show();
    // Before the first tone, the desktop's.
    f.host->setAppearance(Style::Dark);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
    f.host->setAppearance(Style::Light);
    f.settle();
    CHECK(f.is(Style::Light) && f.heard({Style::Light}));
    CHECK(f.compositor.activeInk() == kDarkInk);

    f.tone(kLight, 900);
    CHECK(f.is(Style::Light) && f.heard({}));
    const auto updates = f.stats().updates;
    const auto presents = f.stats().presents;
    f.tone(kDark, 100);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
    CHECK(f.stats().updates > updates && f.stats().presents > presents);
    CHECK(f.compositor.activeInk() == kLightInk); // The compositor's glass changes with the views.
    f.tone(kLight, 900);
    CHECK(f.is(Style::Light) && f.heard({Style::Light}));
    CHECK(f.compositor.activeInk() == kDarkInk);
}

void theDesktopWaitsBehindATone(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    f.tone(kLight, 900);
    f.host->setAppearance(Style::Dark);
    CHECK(f.is(Style::Light) && f.heard({}));
    // Other hosts and views without a scene follow the desktop all the same.
    CHECK(Application::baseFallbackTraitCollection().userInterfaceStyle == Style::Dark);
    f.tone(kDark, 100);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
    f.host->setAppearance(Style::Light);
    CHECK(f.is(Style::Dark) && f.heard({}));
    CHECK(Application::baseFallbackTraitCollection().userInterfaceStyle == Style::Light);
}

void hidingResets(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    f.tone(kDark, 100);
    CHECK(f.heard({Style::Dark}));
    f.compositor.sendTone(kLight, 900);
    f.compositor.sendTone(kDark, 100);
    f.host->hide();
    CHECK(f.is(Style::Light) && f.heard({Style::Light}));
    const auto updates = f.stats().updates;
    f.settle();
    CHECK(f.is(Style::Light) && f.heard({}));
    CHECK(f.stats().updates == updates);
    f.show();
    CHECK(f.is(Style::Light) && f.heard({}));
    f.tone(kDark, 100);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
}

// The compositor looks before it answers, and the first frame is already right.
void theFirstFrameIsRight(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    for (const auto [tone, style, ink] : {std::tuple{kDark, Style::Dark, kLightInk}, std::tuple{kLight, Style::Light, kDarkInk}}) {
        toneAhead = int(tone);
        lumaAhead = tone == kDark ? 50 : 950;
        const auto presents = f.stats().presents;
        f.show();
        CHECK(f.is(style) && f.heard(style == Style::Dark ? std::vector{style} : std::vector<Style>{}));
        CHECK(f.stats().presents == presents + 1); // It was not drawn in another one before.
        CHECK(f.compositor.activeInk() == ink);
        f.host->hide();
        f.settle();
        f.heard({});
    }
    toneAhead = -1;
}

void losingTheGlassResets(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    f.tone(kDark, 100);
    CHECK(f.heard({Style::Dark}));
    f.compositor.sendRevoked();
    f.settle();
    CHECK(f.is(Style::Light) && f.heard({Style::Light}));
}

void losingThePluginResets(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    f.tone(kDark, 100);
    CHECK(f.heard({Style::Dark}));
    f.compositor.removeGlass();
    f.settle();
    CHECK(f.is(Style::Light) && f.heard({Style::Light}));
}

void restsWithoutWakeups(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    f.tone(kDark, 100);
    f.heard({});
    auto &loop = f.app.loop();
    const auto stats = f.stats();
    const auto wakeups = loop.stats().wakeups;
    const auto passes = loop.stats().busyPasses;
    auto before = allocations;
    const double start = wayland::monotonicSeconds();
    loop.iterate(200ms);
    CHECK(wayland::monotonicSeconds() - start > 0.19); // It slept through.
    CHECK(loop.stats().wakeups <= wakeups + 1 && loop.stats().busyPasses == passes);
    CHECK(allocations == before);

    // The luminance moves, the tone does not.
    f.compositor.sendTone(kDark, 140, 100);
    before = allocations;
    f.app.roundtrip();
    loop.iterate(20ms);
    CHECK(allocations == before);
    CHECK(f.host->surface().glass().backdropLuma() == 0.14f);
    CHECK(f.heard({}));
    CHECK(f.stats().updates == stats.updates && f.stats().presents == stats.presents);
    CHECK(f.stats().stateCommits == stats.stateCommits);
}

void olderPluginsKeepTheDesktops(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    CHECK(f.compositor.boundVersion() == 1);
    CHECK(f.is(Style::Light) && f.heard({}));
    f.host->setAppearance(Style::Dark);
    CHECK(f.is(Style::Dark) && f.heard({Style::Dark}));
}

void theDestructorIsSilent(Fixture &f) {
    f.host->setAdaptiveAppearance(true);
    f.show();
    f.tone(kDark, 100);
    CHECK(f.is(Style::Dark));
}
} // namespace

int main() {
    run(2, offByDefault);
    run(2, followsTheBackdrop);
    run(2, theDesktopWaitsBehindATone);
    run(2, hidingResets);
    run(2, theFirstFrameIsRight);
    run(2, losingTheGlassResets);
    run(2, losingThePluginResets);
    run(2, restsWithoutWakeups);
    run(1, olderPluginsKeepTheDesktops);
    run(2, theDestructorIsSilent);
    return failures;
}
