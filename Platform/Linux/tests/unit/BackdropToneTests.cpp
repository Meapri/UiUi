// lumen_glass_surface_v1.backdrop_tone from a compositor in this process to LumenGlassClient and
// LinuxSurface.
#include "Check.h"
#include "CountAllocations.h"
#include "GlassCompositor.h"
#include "ShmOutput.h"
#include "UiUiLinux/LinuxSurface.h"
#include "UiUiLinux/WaylandApp.h"
#include <cmath>
#include <memory>
#include <vector>

using namespace uiui::wayland;
using namespace uiui::wayland::testing;
using Tone = LumenGlassClient::BackdropTone;

namespace {
constexpr uint32_t kLight = LUMEN_GLASS_SURFACE_V1_TONE_LIGHT;
constexpr uint32_t kDark = LUMEN_GLASS_SURFACE_V1_TONE_DARK;

// A panel at rest with one card.
struct Panel final : SurfaceDelegate {
    Compositor &compositor;
    WaylandApp &app;
    std::unique_ptr<LinuxSurface> surface;
    // What each call of the surface's handler said, and the delegate found.
    std::vector<std::pair<Tone, float>> tones;
    std::vector<std::optional<Tone>> changes;

    Panel(Compositor &server, WaylandApp &client) : compositor(server), app(client) {
        surface = LinuxSurface::createLayer(
            app,
            {.nameSpace = "test", .output = {}, .size = {100, 100}, .margins = {}},
            std::make_unique<ShmOutput>([](uint32_t *pixels, int32_t, int32_t, double) {
                *pixels = kNoGlass;
            }),
            *this
        );
        // Before there is anything to attach it to.
        surface->setBackdropToneHandler([this](Tone tone, float luma) { tones.emplace_back(tone, luma); });
    }

    bool surfaceUpdate(LinuxSurface &target, const FrameInfo &) override {
        const GlassCard card{
            .id = 1,
            .x = 0,
            .y = 0,
            .width = 100,
            .height = 100,
            .cornerRadius = 10,
            .cornerPower = {},
            .profile = GlassProfile::Regular,
            .ink = GlassInk::Dark,
            .opacity = 1,
        };
        target.glass().setCards(std::span(&card, 1));
        return false;
    }

    void surfaceBackdropToneDidChange(LinuxSurface &target) override {
        changes.push_back(target.backdropTone());
    }

    LumenGlassClient &glass() const {
        return surface->glass();
    }

    // Everything the compositor sent so far has arrived, and its consequences were drawn.
    void settle() {
        for (int pass = 0; pass < 4; ++pass) {
            app.roundtrip();
            app.loop().iterate(1ms);
        }
    }

    void show() {
        surface->show();
        const double limit = monotonicSeconds() + 5;
        while (glass().state() != LumenGlassClient::State::Active && monotonicSeconds() < limit) {
            app.loop().iterate(20ms);
        }
        settle();
        CHECK(glass().state() == LumenGlassClient::State::Active);
    }

    void tone(uint32_t tone, uint32_t luma, int times = 1) {
        compositor.sendTone(tone, luma, times);
        settle();
    }
};

void run(uint32_t version, const std::function<void(Panel &)> &test) {
    Compositor compositor(Answer::Accept, version);
    {
        const auto app = WaylandApp::connect();
        CHECK(app);
        Panel panel(compositor, *app);
        test(panel);
        panel.surface.reset();
        app->roundtrip();
    }
    compositor.stop();
}

bool near(float value, float expected) {
    return std::abs(value - expected) < 1e-6f;
}

void deliversAndDecodes(Panel &panel) {
    panel.show();
    CHECK(panel.compositor.boundVersion() == 2);
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.tones.empty());

    panel.tone(kLight, 830);
    CHECK(panel.surface->backdropTone() == Tone::Light);
    CHECK(panel.glass().backdropTone() == Tone::Light);
    CHECK(near(panel.glass().backdropLuma(), 0.83f));
    CHECK(
        panel.tones.size() == 1 && panel.tones[0].first == Tone::Light && near(panel.tones[0].second, 0.83f)
    );

    panel.tone(kDark, 125);
    CHECK(panel.surface->backdropTone() == Tone::Dark);
    CHECK(
        panel.tones.size() == 2 && panel.tones[1].first == Tone::Dark && near(panel.tones[1].second, 0.125f)
    );

    // Out of range.
    panel.tone(kLight, 4000000000u);
    CHECK(near(panel.glass().backdropLuma(), 1));
    panel.tone(kDark, 0);
    CHECK(near(panel.glass().backdropLuma(), 0));
    CHECK(panel.tones.size() == 4 && panel.changes.size() == 4);
}

void repeatsAreFree(Panel &panel) {
    panel.show();
    panel.tone(kDark, 200);
    const auto stats = panel.surface->stats();
    panel.compositor.sendTone(kDark, 150, 100);
    const auto before = allocations;
    panel.settle();
    CHECK(allocations == before);
    CHECK(near(panel.glass().backdropLuma(), 0.15f));
    CHECK(panel.tones.size() == 1 && panel.changes.size() == 1);
    CHECK(panel.surface->stats().updates == stats.updates);
    CHECK(panel.surface->stats().stateCommits == stats.stateCommits);
    // Nor does a tone make a frame by itself: its owner may not care.
    panel.tone(kLight, 900);
    CHECK(panel.tones.size() == 2);
    CHECK(panel.surface->stats().updates == stats.updates);
}

void hidingForgets(Panel &panel) {
    panel.show();
    panel.tone(kDark, 100);
    // On its way while the surface hides, and read after that.
    panel.compositor.sendTone(kLight, 900);
    panel.surface->hide();
    CHECK(!panel.surface->backdropTone() && panel.glass().backdropLuma() == 0);
    panel.settle();
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.tones.size() == 1 && panel.changes.size() == 1);

    // Hidden and shown at once: the old tone arrives while the new glass is being prepared.
    panel.show();
    CHECK(!panel.surface->backdropTone());
    panel.tone(kDark, 100);
    CHECK(panel.tones.size() == 2); // The same tone, but the first of this opening.
    panel.compositor.sendTone(kLight, 900);
    panel.surface->hide();
    panel.show();
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.tones.size() == 2);
    panel.tone(kLight, 900);
    CHECK(panel.tones.size() == 3 && panel.surface->backdropTone() == Tone::Light);
}

void theAnswerBringsATone(Panel &panel) {
    toneAhead = kDark;
    lumaAhead = 70;
    panel.show();
    CHECK(panel.surface->backdropTone() == Tone::Dark && near(panel.glass().backdropLuma(), 0.07f));
    CHECK(panel.tones.size() == 1 && panel.changes.size() == 1);
    CHECK(panel.surface->stats().presents == 1);

    // An old one is still on its way when the next question is asked: only the answer's own counts.
    panel.compositor.sendTone(kDark, 100);
    panel.surface->hide();
    toneAhead = kLight;
    lumaAhead = 940;
    panel.show();
    CHECK(panel.surface->backdropTone() == Tone::Light && near(panel.glass().backdropLuma(), 0.94f));
    CHECK(panel.tones.size() == 2 && panel.changes.size() == 2);

    // The same without one.
    panel.compositor.sendTone(kDark, 100);
    panel.surface->hide();
    toneAhead = -1;
    panel.show();
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.tones.size() == 2);

    // Hidden before the answer: nothing of it stays.
    panel.surface->hide();
    panel.settle();
    toneAhead = kDark;
    holdsAnswer = true;
    panel.surface->show();
    for (int pass = 0; pass < 10; ++pass) {
        panel.app.loop().iterate(2ms);
    }
    CHECK(panel.glass().state() == LumenGlassClient::State::Preparing);
    panel.surface->hide();
    holdsAnswer = false;
    panel.settle();
    CHECK(!panel.surface->backdropTone() && panel.tones.size() == 2);
    toneAhead = -1;
}

void aRefusedAnswerForgets() {
    Compositor compositor(Answer::Reject, 2);
    toneAhead = kDark;
    {
        const auto app = WaylandApp::connect();
        CHECK(app);
        Panel panel(compositor, *app);
        panel.surface->show();
        panel.settle();
        CHECK(panel.glass().state() == LumenGlassClient::State::Fallback);
        CHECK(!panel.surface->backdropTone());
        CHECK(panel.changes.empty() || !panel.changes.back());
        panel.surface.reset();
        app->roundtrip();
    }
    compositor.stop();
    toneAhead = -1;
}

void revocationForgets(Panel &panel) {
    panel.show();
    panel.tone(kDark, 100);
    panel.compositor.sendRevoked();
    panel.settle();
    CHECK(panel.glass().state() == LumenGlassClient::State::Fallback);
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.tones.size() == 1);
    CHECK(panel.changes.size() == 2 && !panel.changes.back());
    panel.tone(kLight, 900);
    CHECK(!panel.surface->backdropTone());
}

void refusalForgets(Panel &panel) {
    panel.show();
    panel.tone(kDark, 100);
    panel.compositor.sendRejected();
    panel.settle();
    CHECK(panel.glass().state() == LumenGlassClient::State::Fallback);
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.changes.size() == 2 && !panel.changes.back());
}

void detachingForgets(Panel &panel) {
    panel.show();
    panel.tone(kDark, 100);
    panel.compositor.removeGlass();
    panel.settle();
    CHECK(panel.glass().state() == LumenGlassClient::State::Unavailable);
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.changes.size() == 2 && !panel.changes.back());
}

void movingToALowerLayerForgets(Panel &panel) {
    panel.show();
    panel.tone(kDark, 100);
    auto config = panel.surface->layerConfig();
    config.layer = Layer::Bottom;
    panel.surface->setLayerConfig(config);
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.changes.size() == 2 && !panel.changes.back());
}

void olderPluginsWork(Panel &panel) {
    panel.show();
    CHECK(panel.compositor.boundVersion() == 1);
    CHECK(panel.glass().state() == LumenGlassClient::State::Active);
    CHECK(!panel.surface->backdropTone());
    panel.surface->hide();
    panel.show();
    CHECK(!panel.surface->backdropTone());
    CHECK(panel.tones.empty() && panel.changes.empty());
}
} // namespace

int main() {
    run(2, deliversAndDecodes);
    run(2, repeatsAreFree);
    run(2, hidingForgets);
    run(2, theAnswerBringsATone);
    aRefusedAnswerForgets();
    run(2, revocationForgets);
    run(2, refusalForgets);
    run(2, detachingForgets);
    run(2, movingToALowerLayerForgets);
    run(1, olderPluginsWork);
    return failures;
}
