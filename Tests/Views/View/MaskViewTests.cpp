//
//  Created by ktiays on 2026/11/14.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "UiUi/Application/Window.h"
#include "UiUi/Application/WindowScene.h"
#include "UiUi/Views/Label/Label.h"
#include "UiUi/Views/View/LayoutStatistics.h"
#include "UiUi/Views/View/View.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Function> void requireThrows(Function &&function, const char *message) {
    try {
        function();
    } catch (const std::exception &) {
        return;
    }
    throw std::runtime_error(message);
}

bool near(ipr::Point point, double x, double y) {
    return std::abs(point.x - x) < 1e-9 && std::abs(point.y - y) < 1e-9;
}

std::shared_ptr<uiui::View> makeView(ipr::Rect frame) {
    auto view = std::make_shared<uiui::View>();
    view->setFrame(frame);
    return view;
}

// The mask view's layer becomes the masked layer's mask; the mask view's superview is the masked view,
// but it is not among the subviews, and the mask configures its traits.
void installation() {
    const auto view = makeView({0, 0, 100, 100});
    const auto mask = makeView({10, 20, 30, 40});
    view->setMask(mask);
    require(view->mask() == mask, "the mask view is returned");
    require(view->layer()->mask() == mask->layer(), "the mask view's layer is the layer's mask");
    require(mask->layer()->maskedLayer() == view->layer().get(), "the mask layer masks the view's layer");
    require(mask->superview() == view, "the mask view's superview is the masked view");
    require(view->subviews().empty(), "the mask view is not a subview");
    require(view->allSubviews().empty(), "the mask view is not among all subviews");
    require(view->layer()->sublayers().empty(), "the mask layer is not a sublayer");
    require(mask->isDescendantOfView(view), "the mask view descends from the masked view");
    require(
        mask->traitOverrides().vibrancy == uiui::UserInterfaceVibrancy::None,
        "a mask view does not draw vibrant"
    );
    require(
        mask->traitOverrides().userInterfaceRenderingMode == uiui::UserInterfaceRenderingMode::Standard,
        "a mask view does not render materials"
    );
    require(!mask->shouldAdaptToMaterials(), "a mask view does not adapt to materials");
    // The mask view's frame lands as the mask layer's frame in the masked layer's space.
    require(near(mask->layer()->position(), 25, 40), "the mask frame is in the masked view's bounds");
    // The mask view takes no touches and does not limit the masked view's.
    require(view->hitTest({20, 30}) == view, "the mask view is not hit-tested");
    require(view->hitTest({90, 90}) == view, "the mask does not limit hit testing");

    view->setMask(mask);
    require(view->layer()->mask() == mask->layer(), "setting the same mask changes nothing");

    // Adding the mask view as a subview of the view it masks throws.
    requireThrows([&] { view->addSubview(mask); }, "the mask view cannot be added as a subview");
    requireThrows([&] { view->setMask(view); }, "a view cannot mask itself");
    const auto parent = makeView({0, 0, 200, 200});
    parent->addSubview(view);
    requireThrows([&] { view->setMask(parent); }, "a view cannot be masked by an ancestor");
    require(view->mask() == mask, "a failed mask leaves the mask");
}

// A new mask view replaces the previous one, which leaves the masked view; nullptr removes the mask.
void replacementAndRemoval() {
    const auto view = makeView({0, 0, 100, 100});
    const auto first = makeView({0, 0, 50, 50});
    const auto second = makeView({0, 0, 60, 60});
    view->setMask(first);
    view->setMask(second);
    require(view->mask() == second, "the new mask view is returned");
    require(view->layer()->mask() == second->layer(), "the new mask layer is installed");
    require(!first->superview(), "the previous mask view leaves the masked view");
    require(!first->layer()->superlayer(), "the previous mask layer is detached");
    require(
        first->traitOverrides().vibrancy == uiui::UserInterfaceVibrancy::Unspecified &&
            first->traitOverrides().userInterfaceRenderingMode ==
                uiui::UserInterfaceRenderingMode::Unspecified,
        "the previous mask view's overrides are removed"
    );
    require(first->shouldAdaptToMaterials(), "the previous mask view adapts to materials again");

    view->setMask(nullptr);
    require(!view->mask(), "the mask is removed");
    require(!view->layer()->mask(), "the mask layer is removed");
    require(!second->superview(), "the removed mask view has no superview");
    require(!second->layer()->superlayer(), "the removed mask layer is detached");
}

// A mask view that is a subview elsewhere, or another view's mask, is taken from there.
void moving() {
    const auto parent = makeView({0, 0, 200, 200});
    const auto mask = makeView({0, 0, 50, 50});
    parent->addSubview(mask);
    const auto first = makeView({0, 0, 100, 100});
    first->setMask(mask);
    require(parent->subviews().empty(), "the mask view leaves its superview");
    require(parent->layer()->sublayers().empty(), "the mask layer leaves its superlayer");
    require(mask->superview() == first, "the mask view's superview is the masked view");

    const auto second = makeView({0, 0, 100, 100});
    second->setMask(mask);
    require(second->layer()->mask() == mask->layer(), "the mask moves to the second view");
    require(!first->layer()->mask(), "the first view's layer loses its mask");
    require(mask->superview() == second, "the mask view's superview is the second view");
    // The first view's weak reference is not cleared when the mask moves, and clearing it leaves
    // the mask view where it is now.
    require(first->mask() == mask, "the first view still returns the mask view");
    first->setMask(nullptr);
    require(second->layer()->mask() == mask->layer(), "clearing a stale mask leaves the moved mask view");
    require(mask->superview() == second, "the moved mask view keeps its superview");

    // Added as a subview elsewhere, the mask view leaves the mask.
    parent->addSubview(mask);
    require(!second->layer()->mask(), "adding the mask view elsewhere removes the mask");
    require(mask->superview() == parent, "the mask view is a subview elsewhere");
    require(parent->subviews().size() == 1, "the mask view is listed as a subview");
    require(second->mask() == mask, "the masked view still returns the mask view");
    second->setMask(nullptr);
    require(mask->superview() == parent, "clearing a stale mask leaves the subview");

    // Removed from its superview, the mask view leaves the mask.
    const auto third = makeView({0, 0, 100, 100});
    third->setMask(mask);
    mask->removeFromSuperview();
    require(!third->layer()->mask(), "removing the mask view removes the mask");
    require(!mask->superview(), "the removed mask view has no superview");
}

// The masked view retains its mask view while the mask view is in it; the mask view does not retain
// the masked view.
void ownership() {
    auto view = makeView({0, 0, 100, 100});
    std::weak_ptr<uiui::View> weakMask;
    {
        const auto mask = makeView({0, 0, 50, 50});
        weakMask = mask;
        view->setMask(mask);
    }
    require(!weakMask.expired(), "the masked view retains its mask view");
    std::weak_ptr<uiui::View> weakView = view;
    view.reset();
    require(weakView.expired(), "the mask view does not retain the masked view");
    require(weakMask.expired(), "the masked view's destruction releases the mask view");

    const auto held = makeView({0, 0, 50, 50});
    {
        const auto masked = makeView({0, 0, 100, 100});
        masked->setMask(held);
    }
    require(!held->superview(), "a mask view outlives the masked view without a superview");
    require(!held->layer()->superlayer(), "the mask layer is detached from the destroyed view's layer");
    require(
        held->traitOverrides().vibrancy == uiui::UserInterfaceVibrancy::Unspecified,
        "the destroyed view removes the mask's overrides"
    );

    const auto masked = makeView({0, 0, 100, 100});
    {
        const auto mask = makeView({0, 0, 50, 50});
        weakMask = mask;
        masked->setMask(mask);
    }
    weakMask.lock()->removeFromSuperview();
    require(weakMask.expired(), "a removed mask view is released");
    require(!masked->mask(), "the weak reference ends with the mask view");
}

// With a MultiLayer, the mask masks the outermost layer, in the MultiLayer's space: the mask view's frame
// stays in the masked view's bounds coordinates.
void multiLayer() {
    const auto view = makeView({0, 0, 100, 100});
    view->setBounds({5, 7, 100, 100});
    auto assertion = view->takeMultiLayerAssertion();
    const auto mask = makeView({10, 20, 30, 40});
    view->setMask(mask);
    require(view->outermostLayer()->mask() == mask->layer(), "the MultiLayer is masked");
    require(!view->layer()->mask(), "the view's own layer is not masked");
    require(near(mask->layer()->position(), 20, 33), "the mask is offset by the bounds origin");
    view->setBounds({0, 0, 100, 100});
    require(near(mask->layer()->position(), 25, 40), "the mask follows the bounds origin");
    mask->setFrame({0, 0, 30, 40});
    view->setBounds({5, 7, 100, 100});
    require(near(mask->layer()->position(), 10, 13), "a new mask frame is in the bounds coordinates");
    assertion.reset();
    require(view->outermostLayer() == view->layer(), "the view unwraps");
    require(view->layer()->mask() == mask->layer(), "the mask returns to the view's layer");
    require(near(mask->layer()->position(), 15, 20), "the mask frame is in the layer's space again");

    // Wrapping after the mask is set moves the mask to the MultiLayer.
    assertion = view->takeMultiLayerAssertion();
    require(view->outermostLayer()->mask() == mask->layer(), "wrapping moves the mask");
    require(near(mask->layer()->position(), 10, 13), "wrapping keeps the mask frame");
    view->setMask(nullptr);
    require(!view->outermostLayer()->mask(), "the MultiLayer's mask is removed");
    assertion.reset();

    // A wrapped mask view masks with its MultiLayer.
    const auto other = makeView({0, 0, 100, 100});
    const auto wrapped = makeView({0, 0, 50, 50});
    other->setMask(wrapped);
    auto maskAssertion = wrapped->takeMultiLayerAssertion();
    require(other->layer()->mask() == wrapped->outermostLayer(), "the mask view's MultiLayer is the mask");
    require(other->layer()->sublayers().empty(), "the MultiLayer is not a sublayer");
    require(
        wrapped->outermostLayer()->sublayers().front() == wrapped->layer(), "the MultiLayer wraps the layer"
    );
    maskAssertion.reset();
    require(other->layer()->mask() == wrapped->layer(), "unwrapping restores the mask view's layer");
    require(other->layer()->sublayers().empty(), "the mask view's layer is not a sublayer");
    other->setMask(nullptr);
    require(!wrapped->superview(), "the wrapped mask view leaves");
}

// The mask view's animations advance with the view it masks.
void animations() {
    const auto view = makeView({0, 0, 100, 100});
    const auto mask = makeView({0, 0, 50, 50});
    view->setMask(mask);
    view->updateAnimations(0);
    require(!view->hasPendingAnimations(), "nothing is pending");
    mask->setNeedsAnimationUpdate();
    require(view->hasPendingAnimations(), "the mask view's pending animation is reported");
    view->updateAnimations(0);
    require(!view->hasPendingAnimations(), "the mask view's animation advances");
}

// Counts what a view in a mask is told.
class RecordingView : public uiui::View {
    public:
    int traitChanges = 0;
    int layouts = 0;
    int tintChanges = 0;
    int windowChanges = 0;

    protected:
    void traitCollectionDidChange(const uiui::TraitCollection &previous) override {
        View::traitCollectionDidChange(previous);
        ++traitChanges;
    }

    void layoutSubviews() override {
        View::layoutSubviews();
        ++layouts;
    }

    void tintColorDidChange() override {
        View::tintColorDidChange();
        ++tintChanges;
    }

    void didMoveToWindow() override {
        View::didMoveToWindow();
        ++windowChanges;
    }
};

// Traits reach the mask view and its descendants like any subview's, and the mask's own overrides stay.
void traitPropagation() {
    const auto scene = std::make_shared<uiui::WindowScene>();
    const auto window = std::make_shared<uiui::Window>();
    scene->addWindow(window);
    const auto view = makeView({0, 0, 100, 100});
    const auto mask = std::make_shared<RecordingView>();
    const auto inner = std::make_shared<RecordingView>();
    mask->addSubview(inner);
    window->addSubview(view);
    view->setMask(mask);
    mask->traitChanges = inner->traitChanges = 0;

    auto traits = scene->traitCollection();
    traits.displayScale = 1.5;
    traits.userInterfaceStyle = uiui::UserInterfaceStyle::Dark;
    scene->setTraitCollection(traits);
    require(view->traitCollection().displayScale == 1.5, "the masked view has the scene's scale");
    for (const auto &target : {mask, inner}) {
        require(target->traitCollection().displayScale == 1.5, "a mask has the scene's scale");
        require(
            target->traitCollection().userInterfaceStyle == uiui::UserInterfaceStyle::Dark,
            "a mask has the scene's style"
        );
        require(target->traitChanges == 1, "a mask hears of one trait change once");
        require(
            target->traitCollection().vibrancy == uiui::UserInterfaceVibrancy::None,
            "a mask stays without vibrancy"
        );
    }

    // A second change, with the snapshot of the children already taken, and with a MultiLayer.
    auto assertion = view->takeMultiLayerAssertion();
    traits.displayScale = 2;
    scene->setTraitCollection(traits);
    require(inner->traitCollection().displayScale == 2, "so does the mask of a MultiLayer");

    view->setMask(nullptr);
    traits.displayScale = 3;
    scene->setTraitCollection(traits);
    require(inner->traitCollection().displayScale == 2, "a mask that left hears nothing more");
}

// A layout pass visits the mask, when it is set and whenever something in it asks for layout.
void layoutPropagation() {
    uiui::setLayoutVerificationEnabled(true);
    const auto failures = uiui::layoutStatistics().verificationFailures;
    const auto root = makeView({0, 0, 200, 200});
    const auto view = makeView({0, 0, 100, 100});
    const auto sibling = makeView({0, 0, 10, 10});
    const auto mask = std::make_shared<RecordingView>();
    const auto inner = std::make_shared<RecordingView>();
    mask->addSubview(inner);
    root->addSubview(view);
    view->addSubview(sibling);
    root->layoutIfNeeded();
    view->setMask(mask);
    root->layoutIfNeeded();
    require(mask->layouts == 1 && inner->layouts == 1, "the pass after setMask lays the mask out");
    root->layoutIfNeeded();
    require(mask->layouts == 1 && inner->layouts == 1, "a clean mask is not laid out again");
    inner->setNeedsLayout();
    root->layoutIfNeeded();
    require(mask->layouts == 1 && inner->layouts == 2, "a view in the mask asks for layout by itself");
    mask->setFrame({0, 0, 50, 50});
    root->layoutIfNeeded();
    require(mask->layouts == 2, "a resized mask is laid out");
    view->setMask(nullptr);
    root->layoutIfNeeded();
    inner->setNeedsLayout();
    root->layoutIfNeeded();
    require(inner->layouts == 2, "a mask that left is not laid out");
    require(uiui::layoutStatistics().verificationFailures == failures, "the layout caches are consistent");
    uiui::setLayoutVerificationEnabled(false);
}

// A label in a mask draws itself at the display's scale, without anyone forcing its layout.
void labelDisplay() {
    const auto scene = std::make_shared<uiui::WindowScene>();
    const auto window = std::make_shared<uiui::Window>();
    scene->addWindow(window);
    window->setFrame({0, 0, 300, 100});
    auto traits = scene->traitCollection();
    traits.displayScale = 1;
    scene->setTraitCollection(traits);
    const auto view = makeView({0, 0, 200, 50});
    const auto mask = makeView({0, 0, 200, 50});
    const auto label = std::make_shared<uiui::Label>();
    label->setText("12:34");
    label->setFrame({0, 0, 200, 50});
    mask->addSubview(label);
    view->setMask(mask);
    window->addSubview(view);
    window->layoutIfNeeded();
    const auto first = label->layer()->content();
    if (!first) {
        // Without a text system nothing is drawn, in a mask or out of it.
        const auto outside = std::make_shared<uiui::Label>();
        outside->setText("12:34");
        outside->setFrame({0, 0, 200, 50});
        window->addSubview(outside);
        window->layoutIfNeeded();
        require(!outside->layer()->content(), "a label in a mask draws like one outside");
        return;
    }
    traits.displayScale = 1.5;
    scene->setTraitCollection(traits);
    window->layoutIfNeeded();
    const auto second = label->layer()->content();
    require(second && second != first, "a new scale draws the label again");
    const auto pixels = second->rasterSize(1.5);
    require(
        std::abs(pixels.width - 300) < 1 && std::abs(pixels.height - 75) < 1, "at the pixels of the display"
    );
}

// The rest of what a superview tells its children.
void hierarchyNotifications() {
    const auto scene = std::make_shared<uiui::WindowScene>();
    const auto window = std::make_shared<uiui::Window>();
    scene->addWindow(window);
    const auto view = makeView({0, 0, 100, 100});
    const auto mask = std::make_shared<RecordingView>();
    const auto inner = std::make_shared<RecordingView>();
    mask->addSubview(inner);
    view->setMask(mask);
    window->addSubview(view);
    require(mask->windowChanges == 1 && inner->windowChanges == 1, "the mask enters the window");
    view->setTintColor(uiui::Color(1.f, 0.f, 0.f, 1.f));
    require(mask->tintChanges == 1 && inner->tintChanges == 1, "the mask takes the tint");
    view->removeFromSuperview();
    require(mask->windowChanges == 2 && inner->windowChanges == 2, "the mask leaves the window");
    mask->setNeedsAnimationUpdate();
    require(view->hasPendingAnimations(), "the mask's animation is pending");
    view->updateAnimations(0);
    require(!view->hasPendingAnimations(), "and advances");
    require(view->hitTest({50, 50}) == view, "the mask takes no touches");
    require(view->allSubviews().empty(), "and is no subview");
}

// A mask whose layer was taken off behind the view's back still leaves with setMask.
void detachedMaskLayer() {
    const auto view = makeView({0, 0, 100, 100});
    const auto mask = makeView({0, 0, 50, 50});
    view->setMask(mask);
    view->layer()->setMask(nullptr);
    const auto next = makeView({0, 0, 60, 60});
    view->setMask(next);
    require(!mask->superview(), "the previous mask view has no superview");
    require(mask->shouldAdaptToMaterials(), "and adapts to materials again");
    require(view->layer()->mask() == next->layer(), "the new mask is installed");
}

} // namespace

int main() {
    try {
        installation();
        replacementAndRemoval();
        moving();
        ownership();
        multiLayer();
        animations();
        traitPropagation();
        layoutPropagation();
        labelDisplay();
        hierarchyNotifications();
        detachedMaskLayer();
        std::cout << "UiUi mask view tests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
