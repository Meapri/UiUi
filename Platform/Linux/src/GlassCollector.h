#pragma once

#include "UiUi/Views/VisualEffectView/VisualEffectView.h"
#include "UiUiLinux/LumenGlassClient.h"
#include <memory>
#include <optional>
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

    // The eligible glass views in drawing order, at the positions they are about to be drawn. The surface's
    // own edges cut no card: the compositor draws below the surface and not inside it, and a card that slides
    // in or springs past its place must not lose its glass on the way.
    std::vector<wayland::GlassCard> collect(const WindowScene &scene, Include include = Include::Visible);

    // Hides the glass of the cards the compositor draws in this frame and shows all other glass again.
    void apply(const wayland::LumenGlassClient &client);
    void showAll();

    void setProfile(const std::shared_ptr<VisualEffectView> &view, wayland::GlassProfile profile);

    private:
    struct Entry {
        std::weak_ptr<VisualEffectView> view;
        uint32_t id = 0;
        std::optional<wayland::GlassProfile> profile;
        bool collected = false;
        // UiUi's glass, while hidden.
        std::weak_ptr<View> hiddenGlass;
    };

    // What a view's ancestors do to it.
    struct Context {
        double opacity = 1;
        // In scene points: nothing is drawn outside. The window's own edges are not part of it.
        std::optional<ipr::Rect> clip;
        // Below a mask view: nothing is a plain rectangle any more.
        bool masked = false;
    };

    struct Walk;
    Entry &entryFor(const std::shared_ptr<VisualEffectView> &view);
    void visit(Walk &walk, const std::shared_ptr<View> &view, Context context);
    std::optional<wayland::GlassCard>
    card(const Walk &walk, const std::shared_ptr<VisualEffectView> &view, const Context &context) const;

    std::vector<Entry> entries_;
    uint32_t lastId_ = 0;
};

} // namespace uiui
