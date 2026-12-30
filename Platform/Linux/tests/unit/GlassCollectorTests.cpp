// GlassCollector without a compositor: which glass of a scene it hands over, and with what opacity.
#include "Check.h"
#include "GlassCollector.h"
#include "UiUi/Application/WindowScene.h"
#include "UiUi/Views/LiquidLens/LiquidLensView.h"
#include "UiUi/Views/ScrollView/ScrollView.h"
#include "UiUi/Views/Slider/Slider.h"
#include "UiUi/Views/Switch/Switch.h"
#include <cmath>

using namespace uiui;

namespace {
struct Fixture {
    std::shared_ptr<WindowScene> scene = std::make_shared<WindowScene>();
    std::shared_ptr<Window> window = std::make_shared<Window>();
    std::shared_ptr<View> root = std::make_shared<View>();
    GlassCollector collector;
    double time = 1;

    Fixture() {
        scene->setMediaTimeSource([this] { return time; });
        scene->setBounds({0, 0, 400, 400});
        scene->addWindow(window);
        window->setFrame({0, 0, 400, 400});
        root->setFrame({0, 0, 400, 400});
        window->addSubview(root);
        window->makeKeyAndVisible();
    }

    static std::shared_ptr<VisualEffectView> glass(const std::shared_ptr<View> &parent, ipr::Rect frame) {
        auto view =
            std::make_shared<VisualEffectView>(GlassEffect::effectWithStyle(GlassEffectStyle::Regular));
        view->setFrame(frame);
        view->setContinuousCornerRadius(12);
        parent->addSubview(view);
        return view;
    }

    std::vector<wayland::GlassCard> cards() {
        window->layoutIfNeeded();
        return collector.collect(*scene);
    }

    // The tops of the cards, which tell them apart.
    std::vector<double> tops() {
        std::vector<double> result;
        for (const auto &card : cards()) {
            result.push_back(card.y);
        }
        return result;
    }

    void run(double seconds) {
        for (const double end = time + seconds; time < end;) {
            time += 1.0 / 60;
            scene->update(time);
            window->layoutIfNeeded();
        }
    }

    void send(PointerPhase phase, ipr::Point location) {
        TouchesFrame frame;
        frame.timestamp = time += 1.0 / 60;
        frame.buttonMask =
            phase == PointerPhase::Ended ? EventButtonMask::None : EventButtonMask::Primary;
        TouchContact touch;
        touch.identifier = 1;
        touch.phase = phase;
        touch.kind = PointerKind::Mouse;
        touch.pathIndex = 0;
        touch.location = location;
        frame.contacts.push_back(touch);
        scene->sendEvent(frame);
    }
};

using Tops = std::vector<double>;

bool are(const Tops &tops, const Tops &expected) {
    if (tops != expected) {
        for (const double top : tops) {
            std::fprintf(stderr, "card at %g\n", top);
        }
    }
    return tops == expected;
}

bool near(double a, double b) {
    return std::abs(a - b) < 1e-6;
}

void opacityIsTheProductOfAllAlphas() {
    Fixture test;
    const auto card = test.glass(test.root, {20, 20, 200, 100});
    CHECK(test.cards().size() == 1 && near(test.cards().front().opacity, 1));
    card->setAlpha(0.5);
    CHECK(test.cards().size() == 1 && near(test.cards().front().opacity, 0.5));
    test.root->setAlpha(0.5);
    CHECK(test.cards().size() == 1 && near(test.cards().front().opacity, 0.25));
    test.window->setAlpha(0.5);
    CHECK(test.cards().size() == 1 && near(test.cards().front().opacity, 0.125));
    test.window->setAlpha(1);

    // Faded out it is gone, by itself or together with what is around it.
    test.root->setAlpha(0.1);
    card->setAlpha(0.09);
    CHECK(test.cards().empty());
    test.root->setAlpha(1);
    card->setAlpha(0);
    CHECK(test.cards().empty());
    // And lies under nothing.
    test.glass(test.root, {20, 60, 200, 100});
    CHECK(are(test.tops(), Tops{60}));
    card->setAlpha(0.01);
    CHECK(are(test.tops(), Tops{60}));

    // A fade hands over every step.
    card->removeFromSuperview();
    const auto fading = test.glass(test.root, {20, 200, 200, 100});
    View::animate(0.2, [&] { fading->setAlpha(0); });
    test.run(0.1);
    const auto during = test.cards();
    CHECK(during.size() == 2 && during.back().opacity > 0.05 && during.back().opacity < 0.95);
    test.run(0.2);
    CHECK(are(test.tops(), Tops{60}));
}

void clippedViewsLieUnderNothing() {
    Fixture test;
    const auto list = std::make_shared<ScrollView>();
    list->setFrame({0, 0, 400, 200});
    list->setContentSize({400, 1000});
    test.root->addSubview(list);
    test.glass(list, {20, 20, 360, 80});
    test.glass(list, {20, 120, 360, 60});
    // Scrolled out, in the place of the card below the list.
    test.glass(list, {20, 220, 360, 80});
    const auto plate = std::make_shared<View>();
    plate->setFrame({20, 310, 360, 80});
    plate->setBackgroundColor(Color(1, 0, 0, 1));
    list->addSubview(plate);
    test.glass(test.root, {20, 210, 360, 180});
    CHECK(are(test.tops(), Tops{20, 120, 210}));

    // The first is cut at the top and the third at the bottom: UiUi draws those.
    list->setContentOffset({0, 90});
    CHECK(are(test.tops(), Tops{30, 210}));
    list->setContentOffset({0, 130});
    CHECK(are(test.tops(), Tops{90, 210}));

    // Without the clipping both are really there.
    list->setClipsToBounds(false);
    list->setContentOffset({0, 0});
    CHECK(are(test.tops(), Tops{20, 120, 220}));
}

void theSurfaceCutsNoCard() {
    Fixture test;
    // Wholly outside there is nothing to show, and what lies there covers nothing.
    test.glass(test.root, {20, 500, 200, 100});
    const auto sliding = test.glass(test.root, {-200, 20, 200, 100});
    CHECK(test.cards().empty());
    // On its way in it keeps its real place: the compositor's glass has no edge there. UiUi's would be drawn
    // without a backdrop, and change hands in the middle of the movement.
    sliding->setFrame({-100, 20, 200, 100});
    const auto halfway = test.cards();
    CHECK(halfway.size() == 1 && near(halfway.front().x, -100) && near(halfway.front().width, 200));
    sliding->setFrame({0, 20, 200, 100});
    CHECK(are(test.tops(), Tops{20}));
}

// How the shell's panels appear: the glass has the size of the surface, and the spring goes past it.
void aSpringKeepsTheCard() {
    Fixture test;
    const auto panel = std::make_shared<View>();
    panel->setFrame({0, 0, 400, 400});
    test.root->addSubview(panel);
    test.glass(panel, {0, 0, 400, 400});
    panel->setTransform(ipr::Transform3D::scale(0.965, 0.965));
    View::animateSpring(0.3, 0.12, 0, 0, {}, [&] { panel->setTransform(ipr::Transform3D::identity); });
    double widest = 0;
    for (int frame = 0; frame < 60; ++frame) {
        test.run(1.0 / 60);
        const auto cards = test.cards();
        CHECK(cards.size() == 1);
        widest = std::max(widest, cards.empty() ? 0 : cards.front().width);
    }
    CHECK(widest > 400.02); // Past the surface, by next to nothing.
}

// And the bar: from below its surface, which ends at the edge of the screen.
void aSlideKeepsTheCard() {
    Fixture test;
    const auto bar = test.glass(test.root, {8, 344, 384, 48});
    bar->setCenter({200, 368 + 62});
    CHECK(test.cards().empty());
    View::animateSpring(0.3, 0.12, 0, 0, {}, [&] { bar->setCenter({200, 368}); });
    bool appeared = false;
    for (int frame = 0; frame < 60; ++frame) {
        test.run(1.0 / 60);
        const auto cards = test.cards();
        CHECK(cards.size() == 1 || !appeared);
        appeared |= !cards.empty();
        CHECK(cards.empty() || near(cards.front().height, 48));
    }
    CHECK(appeared);
}

void invisibleCardsCanBeAskedFor() {
    using Include = GlassCollector::Include;
    Fixture test;
    const auto fading = test.glass(test.root, {20, 20, 200, 100});
    fading->setAlpha(0);
    test.glass(test.root, {20, 500, 200, 100});
    test.glass(test.root, {20, 200, 200, 100})->setHidden(true);
    CHECK(test.cards().empty());
    const auto all = test.collector.collect(*test.scene, Include::Invisible);
    CHECK(all.size() == 2 && near(all.front().opacity, 1) && near(all.back().y, 500));
}

void maskedContentStillCovers() {
    Fixture test;
    const auto masked = std::make_shared<View>();
    masked->setFrame({0, 0, 400, 200});
    masked->setBackgroundColor(Color(1, 1, 1, 1));
    const auto mask = std::make_shared<View>();
    mask->setFrame({0, 0, 400, 100});
    mask->setBackgroundColor(Color(1, 1, 1, 1));
    test.root->addSubview(masked);
    masked->setMask(mask);
    const auto plate = std::make_shared<View>();
    plate->setFrame({0, 0, 400, 100});
    plate->setBackgroundColor(Color(1, 0, 0, 1));
    masked->setBackgroundColor(Color(0, 0, 0, 0));
    masked->addSubview(plate);
    test.glass(masked, {20, 220, 200, 50});
    test.glass(test.root, {20, 20, 200, 50});
    CHECK(test.cards().empty());
}

template <typename Body>
void liftKeepsTheCards(const std::shared_ptr<Control> &control, ipr::Point handle, Body lens) {
    Fixture test;
    const auto card = test.glass(test.root, {20, 20, 360, 100});
    test.glass(test.root, {20, 140, 360, 100});
    card->contentView()->addSubview(control);
    test.run(0.1);
    CHECK(are(test.tops(), Tops{20, 140}));
    const auto layers = test.window->layer()->sublayers().size();
    test.send(PointerPhase::Began, handle);
    for (int step = 1; step <= 12; ++step) {
        test.send(PointerPhase::Moved, {handle.x + step, handle.y});
        test.run(0.02);
        CHECK(are(test.tops(), Tops{20, 140}));
    }
    // The droplet really was on top of the window.
    CHECK(lens()->liftProgress() > 0.5 && test.window->layer()->sublayers().size() == layers + 1);
    test.send(PointerPhase::Ended, {handle.x + 12, handle.y});
    test.run(1.5);
    CHECK(lens()->liftProgress() < 0.01 && test.window->layer()->sublayers().size() == layers);
    CHECK(are(test.tops(), Tops{20, 140}));
}

void liftedControlsKeepTheCards() {
    const auto slider = std::make_shared<Slider>();
    slider->setFrame({20, 30, 320, 40});
    slider->setValue(0.5f);
    liftKeepsTheCards(slider, {200, 70}, [&] { return slider->liquidLensView(); });

    const auto toggle = std::make_shared<Switch>();
    toggle->setFrame({20, 30, 63, 28});
    liftKeepsTheCards(toggle, {55, 64}, [&] { return toggle->liquidLensView(); });
}

void contentBelowStillTakesTheGlass() {
    Fixture test;
    const auto plate = std::make_shared<View>();
    plate->setFrame({100, 100, 50, 50});
    plate->setBackgroundColor(Color(1, 0, 0, 1));
    test.root->addSubview(plate);
    test.glass(test.root, {20, 20, 200, 100});
    CHECK(test.cards().empty());
    // A layer without a view too, but only below.
    plate->removeFromSuperview();
    const auto layer = std::make_shared<ipr::Layer>();
    layer->setFrame({0, 0, 400, 400});
    layer->setBackgroundColor({1, 0, 0, 1});
    test.root->layer()->insertSublayer(layer, 0);
    CHECK(test.cards().empty());
    layer->removeFromSuperlayer();
    test.root->layer()->addSublayer(layer);
    CHECK(are(test.tops(), Tops{20}));
}
} // namespace

int main() {
    opacityIsTheProductOfAllAlphas();
    clippedViewsLieUnderNothing();
    theSurfaceCutsNoCard();
    aSpringKeepsTheCard();
    aSlideKeepsTheCard();
    invisibleCardsCanBeAskedFor();
    maskedContentStillCovers();
    liftedControlsKeepTheCards();
    contentBelowStillTakesTheGlass();
    std::printf("%d failures\n", failures);
    return failures;
}
