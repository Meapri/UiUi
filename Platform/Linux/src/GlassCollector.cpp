#include "GlassCollector.h"
#include "Source/Glass/GlassGroupView/GlassGroupView.h"
#include "UiUi/Application/WindowScene.h"
#include <algorithm>
#include <cmath>
#include <typeinfo>

namespace uiui {
namespace {
// Points: less is invisible, and floating-point sums stay below it.
constexpr double kTolerance = 0.01;

bool intersects(const ipr::Rect &a, const ipr::Rect &b) {
    return a.origin.x < b.origin.x + b.size.width - kTolerance &&
           b.origin.x < a.origin.x + a.size.width - kTolerance &&
           a.origin.y < b.origin.y + b.size.height - kTolerance &&
           b.origin.y < a.origin.y + a.size.height - kTolerance;
}

bool contains(const ipr::Rect &outer, const ipr::Rect &inner) {
    return inner.origin.x >= outer.origin.x - kTolerance && inner.origin.y >= outer.origin.y - kTolerance &&
           inner.origin.x + inner.size.width <= outer.origin.x + outer.size.width + kTolerance &&
           inner.origin.y + inner.size.height <= outer.origin.y + outer.size.height + kTolerance;
}

bool isEmpty(const ipr::Rect &rect) {
    return rect.size.width <= kTolerance || rect.size.height <= kTolerance;
}

ipr::Rect intersection(const ipr::Rect &a, const ipr::Rect &b) {
    const double left = std::max(a.origin.x, b.origin.x);
    const double top = std::max(a.origin.y, b.origin.y);
    const double right = std::min(a.origin.x + a.size.width, b.origin.x + b.size.width);
    const double bottom = std::min(a.origin.y + a.size.height, b.origin.y + b.size.height);
    return {left, top, std::max(right - left, 0.0), std::max(bottom - top, 0.0)};
}

// The card corner that looks like a UiUi corner of this radius. A continuous corner starts 1.528 radii from
// the edge's end but passes as close to the corner as the circle does, which fixes the superellipse's power;
// where the side is too short for that (a capsule), it approaches the circle.
void setCorner(wayland::GlassCard &card, double radius, ipr::CornerCurve curve) {
    const double longest = std::min(card.width, card.height) / 2;
    radius = std::min(radius, longest);
    const double extent = curve == ipr::CornerCurve::Continuous ? std::min(radius * 1.528, longest) : radius;
    card.cornerRadius = extent;
    card.cornerPower = 2;
    if (extent > radius) {
        const double depth = (1 - std::sqrt(0.5)) * radius / extent;
        card.cornerPower = std::clamp(-std::log(2) / std::log(1 - depth), 2.0, 8.0);
    }
}

// Whether the layer itself may put pixels on the surface.
bool draws(const ipr::Layer &layer) {
    return layer.content() || layer.backgroundColor().alpha > 0 || layer.shadowOpacity() > 0 ||
           typeid(layer) != typeid(ipr::Layer);
}
} // namespace

struct GlassCollector::Walk {
    std::shared_ptr<View> window;
    // In scene points.
    ipr::Rect surface;
    bool includesInvisible = false;
    // What was drawn before the view being visited, in scene points.
    std::vector<ipr::Rect> drawn;
    std::vector<wayland::GlassCard> cards;

    void addDrawn(const ipr::Rect &rect, const std::optional<ipr::Rect> &clip) {
        const auto visible = intersection(clip ? intersection(rect, *clip) : rect, surface);
        if (!isEmpty(visible)) {
            drawn.push_back(visible);
        }
    }

    struct Placement {
        ipr::Rect rect;
        // Scene points per point of the view, when it is only moved and scaled.
        std::optional<double> scale;
    };

    std::optional<Placement> place(const View &view) const {
        const auto bounds = view.bounds();
        const auto convert = [&](double x, double y) -> std::optional<ipr::Point> {
            const auto point = view.convertDrawnPointToView({x, y}, window);
            return point ? window->convertPointToSuperview(*point) : std::nullopt;
        };
        const double right = bounds.origin.x + bounds.size.width;
        const double bottom = bounds.origin.y + bounds.size.height;
        const auto a = convert(bounds.origin.x, bounds.origin.y);
        const auto b = convert(right, bounds.origin.y);
        const auto c = convert(bounds.origin.x, bottom);
        const auto d = convert(right, bottom);
        if (!a || !b || !c || !d) {
            return std::nullopt;
        }
        const auto [left, farRight] = std::minmax({a->x, b->x, c->x, d->x});
        const auto [top, farBottom] = std::minmax({a->y, b->y, c->y, d->y});
        Placement placement{{left, top, farRight - left, farBottom - top}, std::nullopt};
        if (bounds.size.width > 0 && bounds.size.height > 0 && std::abs(a->y - b->y) < kTolerance &&
            std::abs(a->x - c->x) < kTolerance && b->x > a->x && c->y > a->y) {
            const double horizontal = (b->x - a->x) / bounds.size.width;
            const double vertical = (c->y - a->y) / bounds.size.height;
            // Flex stretches glass a little while it is dragged; the card follows its rectangle.
            if (std::abs(horizontal - vertical) < 0.25 * std::max(horizontal, vertical)) {
                placement.scale = std::min(horizontal, vertical);
            }
        }
        return placement;
    }
};

std::vector<wayland::GlassCard> GlassCollector::collect(const WindowScene &scene, Include include) {
    std::erase_if(entries_, [](const Entry &entry) { return entry.view.expired(); });
    for (auto &entry : entries_) {
        entry.collected = false;
    }
    Walk walk;
    walk.surface = scene.layer()->bounds();
    walk.includesInvisible = include == Include::Invisible;
    for (const auto &window : scene.windows()) {
        walk.window = window;
        visit(walk, window, {});
    }
    if (walk.cards.size() > wayland::glasswire::maxCards) {
        walk.cards.resize(wayland::glasswire::maxCards);
    }
    return std::move(walk.cards);
}

void GlassCollector::visit(Walk &walk, const std::shared_ptr<View> &view, Context context) {
    const auto layer = view->layer();
    context.opacity *= view->alpha();
    if (layer != view->outermostLayer()) {
        context.opacity *= layer->opacity();
    }
    if (view->isHidden() ||
        (context.opacity <= wayland::glasswire::minimumOpacity && !walk.includesInvisible)) {
        return;
    }
    const auto glass = std::dynamic_pointer_cast<VisualEffectView>(view);
    if (glass) {
        if (auto next = card(walk, glass, context)) {
            auto &entry = entryFor(glass);
            entry.collected = true;
            next->id = entry.id;
            if (entry.profile) {
                next->profile = *entry.profile;
            }
            walk.cards.push_back(*next);
        }
    }
    const auto placement = walk.place(*view);
    const auto addDrawn = [&] {
        if (placement) {
            walk.addDrawn(placement->rect, context.clip);
        }
    };
    if (draws(*layer) || (glass && glass->effect())) {
        addDrawn();
    }
    auto below = context;
    below.masked |= view->mask() != nullptr;
    if (view->clipsToBounds() && view != walk.window && placement) {
        below.clip = below.clip ? intersection(*below.clip, placement->rect) : placement->rect;
    }
    // In drawing order: what lies above a glass, like the droplet a slider lifts over the whole window, does
    // not lie under it.
    const auto subviews = view->allSubviews();
    for (const auto &sublayer : view->allSublayers()) {
        const auto subview =
            std::ranges::find(subviews, sublayer, [](const auto &child) { return child->outermostLayer(); });
        if (subview != subviews.end()) {
            visit(walk, *subview, below);
        } else if (sublayer->compositesInParent() && sublayer->opacity() > 0) {
            // A layer without a view: somewhere in this one.
            addDrawn();
        }
    }
}

std::optional<wayland::GlassCard> GlassCollector::card(
    const Walk &walk, const std::shared_ptr<VisualEffectView> &view, const Context &context
) const {
    const auto effect = std::dynamic_pointer_cast<GlassEffect>(view->effect());
    if (!effect || effect->tintColor() || view->mask() || context.masked) {
        return std::nullopt;
    }
    // In a glass container the group belongs to the container and draws several views at once.
    const auto group = view->glassGroupViewForTesting();
    const auto placement = walk.place(*view);
    if (!group || group->superview() != view || !placement || !placement->scale ||
        (context.clip && !contains(*context.clip, placement->rect)) ||
        (!walk.includesInvisible && !intersects(walk.surface, placement->rect))) {
        return std::nullopt;
    }
    // The compositor's glass lies below the whole surface, so nothing may be drawn under it.
    if (std::ranges::any_of(walk.drawn, [&](const auto &rect) {
            return intersects(rect, placement->rect);
        })) {
        return std::nullopt;
    }
    const auto &shapes = group->contourShapes();
    if (shapes.size() != 1) {
        return std::nullopt;
    }
    const auto &shape = shapes.front();
    double radius = shape.cornerRadius;
    if (shape.cornerRadii) {
        radius = shape.cornerRadii->uniformRadius();
        if (std::isnan(radius)) {
            return std::nullopt;
        }
    }
    const auto &rect = placement->rect;
    wayland::GlassCard result{
        .id = 0,
        .x = rect.origin.x,
        .y = rect.origin.y,
        .width = rect.size.width,
        .height = rect.size.height,
        .cornerRadius = 0,
        .cornerPower = {},
        .profile = effect->style() == GlassEffectStyle::Clear ? wayland::GlassProfile::Clear
                                                              : wayland::GlassProfile::Regular,
        .ink = view->traitCollection().userInterfaceStyle == UserInterfaceStyle::Dark
                   ? wayland::GlassInk::Light
                   : wayland::GlassInk::Dark,
        .opacity = walk.includesInvisible ? 1 : context.opacity,
    };
    setCorner(result, radius * *placement->scale, shape.cornerCurve);
    return result;
}

void GlassCollector::apply(const wayland::LumenGlassClient &client) {
    for (auto &entry : entries_) {
        const auto view = entry.view.lock();
        const auto glass = view ? view->glassGroupViewForTesting() : nullptr;
        const bool hides = glass && entry.collected && client.isCompositorGlassActive(entry.id);
        const auto hidden = entry.hiddenGlass.lock();
        if (hidden && !(hides && hidden == glass)) {
            View::performWithoutAnimation([&] { hidden->setHidden(false); });
            entry.hiddenGlass.reset();
        }
        if (hides && entry.hiddenGlass.expired()) {
            View::performWithoutAnimation([&] { glass->setHidden(true); });
            entry.hiddenGlass = std::shared_ptr<View>(glass);
        }
    }
}

void GlassCollector::showAll() {
    for (auto &entry : entries_) {
        if (const auto hidden = entry.hiddenGlass.lock()) {
            View::performWithoutAnimation([&] { hidden->setHidden(false); });
        }
        entry.hiddenGlass.reset();
    }
}

void GlassCollector::setProfile(
    const std::shared_ptr<VisualEffectView> &view, wayland::GlassProfile profile
) {
    entryFor(view).profile = profile;
}

GlassCollector::Entry &GlassCollector::entryFor(const std::shared_ptr<VisualEffectView> &view) {
    const auto found =
        std::ranges::find_if(entries_, [&](const Entry &entry) { return entry.view.lock() == view; });
    if (found != entries_.end()) {
        return *found;
    }
    auto &entry = entries_.emplace_back();
    entry.view = view;
    entry.id = ++lastId_;
    return entry;
}

} // namespace uiui
