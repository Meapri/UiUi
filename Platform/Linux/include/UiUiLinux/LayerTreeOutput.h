#pragma once

#include "Rendering/LayerRenderer.h"
#include "UiUiLinux/SurfaceBackend.h"

namespace uiui::wayland {

// A surface output that draws an IPR layer tree: what LinuxHost gives its scene to.
class LayerTreeOutput : public VulkanSurfaceOutput {
    public:
    // Lives as long as the output. The host sets its layer and redraw handler.
    virtual ipr::LayerRenderer &renderer() = 0;
};

} // namespace uiui::wayland
