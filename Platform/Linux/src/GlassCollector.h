#pragma once

#include "UiUi/Views/VisualEffectView/VisualEffectView.h"
#include "UiUiLinux/LumenGlassClient.h"
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace uiui {
class WindowScene;

// Finds the glass of a scene the compositor can draw, and hides UiUi's own while it does.
class GlassCollector {
    public:
    enum class Include {
        Visible,
        // Also what is faded out or outside the surface, at full opacity: what a panel is about to show when
        // it fades or slides in.
        Invisible,
    };

    GlassCollector() = default;
    ~GlassCollector();
    GlassCollector(const GlassCollector &) = delete;
    GlassCollector &operator=(const GlassCollector &) = delete;

    // The eligible glass views in drawing order, at the positions they are about to be drawn. The surface's
    // own edges cut no card: the compositor draws below the surface and not inside it, and a card that slides
    // in or springs past its place must not lose its glass on the way.
    std::vector<wayland::GlassCard> collect(const WindowScene &scene, Include include = Include::Visible);

    // Zero-allocation collection returning a span into the collector's persistent buffer.
    // Valid until the next collect/collectView/trim call.
    std::span<const wayland::GlassCard> collectView(const WindowScene &scene, Include include = Include::Visible);

    // Hides the glass of the cards the compositor draws in this frame and shows all other glass again.
    void apply(const wayland::LumenGlassClient &client);
    void showAll();
    // Shows all client glass and trims expired entries and transient scratch buffers while preserving
    // live card IDs and profiles across hide/show cycles.
    void trim();

    void setProfile(const std::shared_ptr<VisualEffectView> &view, wayland::GlassProfile profile);

    private:
    static constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();

    struct Entry {
        std::weak_ptr<VisualEffectView> view;
        uint32_t id = 0;
        std::optional<wayland::GlassProfile> profile;
        bool collected = false;
        // UiUi's glass, while hidden.
        std::weak_ptr<View> hiddenGlass;
    };

    struct Affine2D {
        double a = 1;
        double b = 0;
        double c = 0;
        double d = 1;
        double tx = 0;
        double ty = 0;

        static std::optional<Affine2D> fromLayer(const ipr::Layer &layer, const ipr::Transform3D &transform);
        static Affine2D compose(const Affine2D &parent, const Affine2D &child);
        std::optional<ipr::Point> apply(double x, double y) const;
    };

    // What a view's ancestors do to it.
    struct Context {
        double opacity = 1;
        // In scene points: nothing is drawn outside. The window's own edges are not part of it.
        std::optional<ipr::Rect> clip;
        // Below a mask view: nothing is a plain rectangle any more.
        bool masked = false;
        // Accumulated 2D affine transforms from parent's layer() and outermostLayer() to scene coordinates.
        std::optional<Affine2D> layerToScene;
        std::optional<Affine2D> outerToScene;
    };

    struct Node {
        std::weak_ptr<View> view;
        // Populated only for non-view sublayers.
        std::weak_ptr<ipr::Layer> sublayer;
        VisualEffectView *glass = nullptr;
        bool hasAnyEffect = false;
        bool isUntintedGlass = false;
        wayland::GlassProfile defaultProfile = wayland::GlassProfile::Regular;
        bool layerIsSubclass = false;
        bool isPrivateChild = false;
        bool isWindow = false;
        uint32_t firstChild = kNone;
        uint32_t nextSibling = kNone;
    };

    struct Placement {
        ipr::Rect rect;
        // Scene points per point of the view, when it is only moved and scaled.
        std::optional<double> scale;
    };

    void observeScene(const WindowScene &scene);
    void detachObserver();
    void rebuildHierarchy(const WindowScene &scene);
    uint32_t buildNode(const std::shared_ptr<View> &view, const View *parent, bool isWindow);
    static void refreshNodeEffect(Node &node, const VisualEffectView &glass);
    void addDrawn(const ipr::Rect &rect, const std::optional<ipr::Rect> &clip);

    Entry &entryFor(const std::shared_ptr<VisualEffectView> &view);
    void visit(uint32_t nodeIndex, Context context);
    std::optional<wayland::GlassCard> card(
        const Node &node,
        const std::shared_ptr<VisualEffectView> &view,
        const std::optional<Placement> &placement,
        const Context &context
    ) const;

    std::vector<Entry> entries_;
    uint32_t lastId_ = 0;

    // Persistent scratch & cached scene hierarchy (reused across frames for zero heap churn).
    std::weak_ptr<ipr::Layer> observedLayer_;
    bool hierarchyDirty_ = true;
    bool effectsDirty_ = true;
    bool hasAnyGlass_ = false;
    std::vector<Node> nodes_;
    std::vector<uint32_t> windowRoots_;
    std::vector<ipr::Rect> drawn_;
    std::vector<wayland::GlassCard> cards_;
    ipr::Rect surface_{};
    bool includesInvisible_ = false;
};

} // namespace uiui
