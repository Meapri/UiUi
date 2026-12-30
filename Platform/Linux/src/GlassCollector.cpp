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
bool draws(const ipr::Layer &layer, bool isSubclass) {
    return layer.content() || layer.backgroundColor().alpha > 0 || layer.shadowOpacity() > 0 || isSubclass;
}

template <typename Fn>
void forEachSublayer(const View &view, Fn &&fn) {
    const auto client = view.layer();
    const auto outer = view.outermostLayer();
    if (outer == client) {
        for (const auto &child : client->sublayers()) {
            fn(child);
        }
        return;
    }
    for (const auto &child : outer->sublayers()) {
        if (child == client) {
            for (const auto &inner : client->sublayers()) {
                fn(inner);
            }
        } else {
            fn(child);
        }
    }
}

ipr::Transform3D outermostGeometryTransform(const View &view, bool presented) {
    const auto outer = view.outermostLayer();
    if (presented) {
        return outer->geometryTransform();
    }
    const auto model = view.transform();
    if (model == outer->transform()) {
        return outer->geometryTransform();
    }
    if (!outer->flipsHorizontalAxis()) {
        return model;
    }
    return ipr::Layer::horizontallyFlippedTransform(
        model, outer->bounds().size.width, outer->anchorPoint().x
    );
}
} // namespace

GlassCollector::~GlassCollector() {
    detachObserver();
}

void GlassCollector::detachObserver() {
    if (const auto layer = observedLayer_.lock()) {
        layer->removeRenderingObserver(this);
    }
    observedLayer_.reset();
}

void GlassCollector::observeScene(const WindowScene &scene) {
    const auto sceneLayer = scene.layer();
    if (observedLayer_.lock() == sceneLayer) {
        return;
    }
    detachObserver();
    observedLayer_ = sceneLayer;
    hierarchyDirty_ = true;
    effectsDirty_ = true;
    if (sceneLayer) {
        sceneLayer->addRenderingObserver(this, [this](ipr::Layer &, ipr::LayerChange change) {
            if (change == ipr::LayerChange::Hierarchy || change == ipr::LayerChange::Attachment) {
                hierarchyDirty_ = true;
                effectsDirty_ = true;
            } else if (change == ipr::LayerChange::Filters || change == ipr::LayerChange::Content) {
                effectsDirty_ = true;
            }
        });
    }
}

void GlassCollector::refreshNodeEffect(Node &node, const VisualEffectView &glass) {
    const auto effect = glass.effect();
    node.hasAnyEffect = effect != nullptr;
    const auto *glassEffect = dynamic_cast<const GlassEffect *>(effect.get());
    if (glassEffect && !glassEffect->tintColor()) {
        node.isUntintedGlass = true;
        node.defaultProfile = glassEffect->style() == GlassEffectStyle::Clear
                                  ? wayland::GlassProfile::Clear
                                  : wayland::GlassProfile::Regular;
    } else {
        node.isUntintedGlass = false;
        node.defaultProfile = wayland::GlassProfile::Regular;
    }
}

uint32_t GlassCollector::buildNode(const std::shared_ptr<View> &view, const View *parent, bool isWindow) {
    const uint32_t myIndex = static_cast<uint32_t>(nodes_.size());
    nodes_.emplace_back();
    {
        auto &node = nodes_[myIndex];
        node.view = view;
        node.glass = dynamic_cast<VisualEffectView *>(view.get());
        if (node.glass) {
            hasAnyGlass_ = true;
            refreshNodeEffect(node, *node.glass);
        }
        const auto client = view->layer();
        const auto outer = view->outermostLayer();
        node.layerIsSubclass = typeid(*client) != typeid(ipr::Layer);
        node.isWindow = isWindow;
        node.isPrivateChild = parent != nullptr && outer->superlayer() == parent->outermostLayer().get() &&
                              parent->outermostLayer() != parent->layer();
    }

    const auto client = view->layer();
    const auto outer = view->outermostLayer();
    const bool hasSublayers =
        !client->sublayers().empty() || (outer != client && outer->sublayers().size() > 1);
    if (!hasSublayers) {
        return myIndex;
    }

    const auto subviews = view->allSubviews();
    uint32_t lastChild = kNone;
    forEachSublayer(*view, [&](const std::shared_ptr<ipr::Layer> &sublayer) {
        uint32_t childIndex = kNone;
        const auto subview =
            std::ranges::find(subviews, sublayer, [](const auto &child) { return child->outermostLayer(); });
        if (subview != subviews.end()) {
            childIndex = buildNode(*subview, view.get(), false);
        } else {
            childIndex = static_cast<uint32_t>(nodes_.size());
            nodes_.emplace_back();
            nodes_[childIndex].sublayer = sublayer;
        }
        if (lastChild == kNone) {
            nodes_[myIndex].firstChild = childIndex;
        } else {
            nodes_[lastChild].nextSibling = childIndex;
        }
        lastChild = childIndex;
    });
    return myIndex;
}

void GlassCollector::rebuildHierarchy(const WindowScene &scene) {
    nodes_.clear();
    windowRoots_.clear();
    hasAnyGlass_ = false;
    for (const auto &window : scene.windows()) {
        windowRoots_.push_back(buildNode(window, nullptr, true));
    }
}

std::optional<GlassCollector::Affine2D>
GlassCollector::Affine2D::fromLayer(const ipr::Layer &layer, const ipr::Transform3D &transform) {
    if (!transform.isAffine()) {
        return std::nullopt;
    }
    const double det = transform.m11 * transform.m22 - transform.m12 * transform.m21;
    if (!std::isfinite(det) || std::abs(det) < 1e-12) {
        return std::nullopt;
    }
    const auto anchor = layer.anchor();
    const auto position = layer.position();
    const Affine2D result{
        .a = transform.m11,
        .b = transform.m12,
        .c = transform.m21,
        .d = transform.m22,
        .tx = transform.m41 + position.x - anchor.x * transform.m11 - anchor.y * transform.m21,
        .ty = transform.m42 + position.y - anchor.x * transform.m12 - anchor.y * transform.m22,
    };
    if (!std::isfinite(result.tx) || !std::isfinite(result.ty)) {
        return std::nullopt;
    }
    return result;
}

GlassCollector::Affine2D
GlassCollector::Affine2D::compose(const Affine2D &parent, const Affine2D &child) {
    return {
        .a = parent.a * child.a + parent.c * child.b,
        .b = parent.b * child.a + parent.d * child.b,
        .c = parent.a * child.c + parent.c * child.d,
        .d = parent.b * child.c + parent.d * child.d,
        .tx = parent.a * child.tx + parent.c * child.ty + parent.tx,
        .ty = parent.b * child.tx + parent.d * child.ty + parent.ty,
    };
}

std::optional<ipr::Point> GlassCollector::Affine2D::apply(double x, double y) const {
    const double rx = a * x + c * y + tx;
    const double ry = b * x + d * y + ty;
    if (!std::isfinite(rx) || !std::isfinite(ry)) {
        return std::nullopt;
    }
    return ipr::Point{rx, ry};
}

void GlassCollector::addDrawn(const ipr::Rect &rect, const std::optional<ipr::Rect> &clip) {
    const auto visible = intersection(clip ? intersection(rect, *clip) : rect, surface_);
    if (!isEmpty(visible)) {
        drawn_.push_back(visible);
    }
}

std::span<const wayland::GlassCard> GlassCollector::collectView(const WindowScene &scene, Include include) {
    observeScene(scene);
    if (hierarchyDirty_) {
        rebuildHierarchy(scene);
        hierarchyDirty_ = false;
        effectsDirty_ = false;
    }
    if (!entries_.empty()) {
        std::erase_if(entries_, [](const Entry &entry) { return entry.view.expired(); });
        for (auto &entry : entries_) {
            entry.collected = false;
        }
    }
    cards_.clear();
    if (!hasAnyGlass_) {
        return cards_;
    }
    if (effectsDirty_) {
        for (auto &node : nodes_) {
            if (node.glass) {
                if (const auto view = node.view.lock()) {
                    refreshNodeEffect(node, *node.glass);
                }
            }
        }
        effectsDirty_ = false;
    }
    drawn_.clear();
    surface_ = scene.layer()->bounds();
    includesInvisible_ = include == Include::Invisible;
    for (const uint32_t rootIndex : windowRoots_) {
        visit(rootIndex, {});
    }
    if (cards_.size() > wayland::glasswire::maxCards) {
        cards_.resize(wayland::glasswire::maxCards);
    }
    return cards_;
}

std::vector<wayland::GlassCard> GlassCollector::collect(const WindowScene &scene, Include include) {
    const auto span = collectView(scene, include);
    return {span.begin(), span.end()};
}

void GlassCollector::visit(uint32_t nodeIndex, Context context) {
    const auto &node = nodes_[nodeIndex];
    const auto view = node.view.lock();
    if (!view) {
        return;
    }
    const auto layer = view->layer();
    const auto outer = view->outermostLayer();
    if (!outer->compositesInParent()) {
        return;
    }
    context.opacity *= outer->opacity();
    if (layer != outer) {
        context.opacity *= layer->opacity();
    }
    if (context.opacity <= wayland::glasswire::minimumOpacity && !includesInvisible_) {
        return;
    }
    const bool layerDraws = draws(*layer, node.layerIsSubclass) || node.hasAnyEffect;
    if (!node.glass && !layerDraws && node.firstChild == kNone) {
        return;
    }

    // Compute accumulated 2D affine transforms from this view's outer and client layers to scene coordinates.
    std::optional<Affine2D> myOuterToScene;
    std::optional<Affine2D> myLayerToScene;
    if (node.isWindow) {
        // Matches window->convertPointToSuperview (presented = false).
        myOuterToScene = Affine2D::fromLayer(*outer, outermostGeometryTransform(*view, false));
    } else if (context.layerToScene) {
        const auto &parentSpace = node.isPrivateChild ? *context.outerToScene : *context.layerToScene;
        if (const auto outerLocal = Affine2D::fromLayer(*outer, outer->geometryTransform())) {
            myOuterToScene = Affine2D::compose(parentSpace, *outerLocal);
        }
    }
    if (myOuterToScene) {
        if (outer != layer) {
            if (const auto clientLocal = Affine2D::fromLayer(*layer, layer->geometryTransform())) {
                myLayerToScene = Affine2D::compose(*myOuterToScene, *clientLocal);
            }
        } else {
            myLayerToScene = myOuterToScene;
        }
    }

    // Compute placement lazily at most once per view, only when actually needed.
    bool placementComputed = false;
    std::optional<Placement> placement;
    const auto getPlacement = [&]() -> const std::optional<Placement> & {
        if (placementComputed) {
            return placement;
        }
        placementComputed = true;
        if (!myLayerToScene) {
            return placement;
        }
        const auto bounds = layer->bounds();
        const double right = bounds.origin.x + bounds.size.width;
        const double bottom = bounds.origin.y + bounds.size.height;
        const auto a = myLayerToScene->apply(bounds.origin.x, bounds.origin.y);
        const auto b = myLayerToScene->apply(right, bounds.origin.y);
        const auto c = myLayerToScene->apply(bounds.origin.x, bottom);
        const auto d = myLayerToScene->apply(right, bottom);
        if (!a || !b || !c || !d) {
            return placement;
        }
        const auto [left, farRight] = std::minmax({a->x, b->x, c->x, d->x});
        const auto [top, farBottom] = std::minmax({a->y, b->y, c->y, d->y});
        Placement result{{left, top, farRight - left, farBottom - top}, std::nullopt};
        if (bounds.size.width > 0 && bounds.size.height > 0 && std::abs(a->y - b->y) < kTolerance &&
            std::abs(a->x - c->x) < kTolerance && b->x > a->x && c->y > a->y) {
            const double horizontal = (b->x - a->x) / bounds.size.width;
            const double vertical = (c->y - a->y) / bounds.size.height;
            // Flex stretches glass a little while it is dragged; the card follows its rectangle.
            if (std::abs(horizontal - vertical) < 0.25 * std::max(horizontal, vertical)) {
                result.scale = std::min(horizontal, vertical);
            }
        }
        placement = result;
        return placement;
    };

    if (node.glass) {
        const auto glassView = std::static_pointer_cast<VisualEffectView>(view);
        if (auto next = card(node, glassView, getPlacement(), context)) {
            auto &entry = entryFor(glassView);
            entry.collected = true;
            next->id = entry.id;
            if (entry.profile) {
                next->profile = *entry.profile;
            }
            cards_.push_back(*next);
        }
    }

    const auto markDrawn = [&] {
        if (const auto &p = getPlacement()) {
            addDrawn(p->rect, context.clip);
        }
    };
    if (layerDraws) {
        markDrawn();
    }

    if (node.firstChild == kNone) {
        return;
    }

    auto below = context;
    if (!below.masked && outer->mask()) {
        below.masked = view->mask() != nullptr;
    }
    below.layerToScene = myLayerToScene;
    below.outerToScene = myOuterToScene;
    if (layer->clipToBounds() && !node.isWindow) {
        if (const auto &p = getPlacement()) {
            below.clip = below.clip ? intersection(*below.clip, p->rect) : p->rect;
        }
    }

    // In drawing order: what lies above a glass, like the droplet a slider lifts over the whole window, does
    // not lie under it.
    for (uint32_t childIndex = node.firstChild; childIndex != kNone; childIndex = nodes_[childIndex].nextSibling) {
        const auto &child = nodes_[childIndex];
        if (!child.view.expired()) {
            visit(childIndex, below);
        } else if (const auto sublayer = child.sublayer.lock()) {
            if (sublayer->compositesInParent() && sublayer->opacity() > 0) {
                // A layer without a view: somewhere in this one.
                markDrawn();
            }
        }
    }
}

std::optional<wayland::GlassCard> GlassCollector::card(
    const Node &node,
    const std::shared_ptr<VisualEffectView> &view,
    const std::optional<Placement> &placement,
    const Context &context
) const {
    if (!node.isUntintedGlass || context.masked || (view->outermostLayer()->mask() && view->mask())) {
        return std::nullopt;
    }
    // In a glass container the group belongs to the container and draws several views at once.
    const auto group = view->glassGroupViewForTesting();
    if (!group || group->superview() != view || !placement || !placement->scale ||
        (context.clip && !contains(*context.clip, placement->rect)) ||
        (!includesInvisible_ && !intersects(surface_, placement->rect))) {
        return std::nullopt;
    }
    // The compositor's glass lies below the whole surface, so nothing may be drawn under it.
    if (std::ranges::any_of(drawn_, [&](const auto &rect) {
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
        .profile = node.defaultProfile,
        .ink = view->traitCollection().userInterfaceStyle == UserInterfaceStyle::Dark
                   ? wayland::GlassInk::Light
                   : wayland::GlassInk::Dark,
        .opacity = includesInvisible_ ? 1 : context.opacity,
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

void GlassCollector::trim() {
    showAll();
    std::erase_if(entries_, [](const Entry &entry) { return entry.view.expired(); });
    for (auto &entry : entries_) {
        entry.collected = false;
    }
    drawn_.clear();
    cards_.clear();
    nodes_.clear();
    windowRoots_.clear();
    hierarchyDirty_ = true;
    effectsDirty_ = true;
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
