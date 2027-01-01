#pragma once

#include "ShmOutput.h"
#include "UiUiLinux/LayerTreeOutput.h"

// The output of a LinuxHost whose scene nobody draws: every frame is an empty wl_shm buffer.
namespace uiui::wayland::testing {

class HeadlessRenderer final : public ipr::LayerRenderer {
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

class HeadlessOutput final : public LayerTreeOutput {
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
    HeadlessRenderer renderer_;
    ShmOutput shm_{[](uint32_t *pixels, int32_t, int32_t, double) { *pixels = 0; }};
};

} // namespace uiui::wayland::testing
