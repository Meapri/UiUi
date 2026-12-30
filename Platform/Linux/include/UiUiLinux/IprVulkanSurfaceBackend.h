#pragma once

#include "UiUiLinux/LayerTreeOutput.h"
#include <memory>

namespace ipr::vulkan {
class Device;
class LayerRenderer;
class WindowOutput;
} // namespace ipr::vulkan

namespace uiui::wayland {

// IPR's Vulkan renderer on a Wayland surface. All surfaces of a process share one device.
class IprVulkanSurfaceBackend final : public LayerTreeOutput {
    public:
    // nullptr when there is no Vulkan device that presents to Wayland.
    static std::shared_ptr<ipr::vulkan::Device> createDevice(bool validates = false);

    explicit IprVulkanSurfaceBackend(std::shared_ptr<ipr::vulkan::Device> device);
    ~IprVulkanSurfaceBackend() override;

    ipr::LayerRenderer &renderer() override;
    ipr::vulkan::LayerRenderer &vulkanRenderer();
    ipr::vulkan::WindowOutput &windowOutput();

    bool
    attachWayland(wl_display *display, wl_surface *surface, int32_t pixelWidth, int32_t pixelHeight) override;
    void resizeWayland(int32_t pixelWidth, int32_t pixelHeight) override;
    void detachWayland() override;
    bool isAttached() const override;
    void setRenderScale(double scale) override;
    void setNeedsRedraw() override;
    bool needsRedraw() const override;
    bool renderAndPresent() override;
    bool hasPendingWork() const override;
    void pollCompletedWork() override;

    private:
    std::shared_ptr<ipr::vulkan::Device> device_;
    std::shared_ptr<ipr::vulkan::WindowOutput> output_;
    std::unique_ptr<ipr::vulkan::LayerRenderer> renderer_;
    int preparedFormat_ = 0;
};

} // namespace uiui::wayland
