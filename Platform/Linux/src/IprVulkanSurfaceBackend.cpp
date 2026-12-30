#include "UiUiLinux/IprVulkanSurfaceBackend.h"
#include "Vulkan/Device.h"
#include "Vulkan/LayerRenderer.h"
#include "Vulkan/RenderOutput.h"

namespace uiui::wayland {

std::shared_ptr<ipr::vulkan::Device> IprVulkanSurfaceBackend::createDevice(bool validates) {
    ipr::vulkan::Device::Options options;
    options.enablesValidation = validates;
    options.enablesSurfaceExtensions = true;
    return ipr::vulkan::Device::create(options);
}

IprVulkanSurfaceBackend::IprVulkanSurfaceBackend(std::shared_ptr<ipr::vulkan::Device> device)
    : device_(std::move(device)), output_(std::make_shared<ipr::vulkan::WindowOutput>(*device_)),
      renderer_(std::make_unique<ipr::vulkan::LayerRenderer>(device_)) {
    // LinuxSurface paces the frames. FIFO would wait inside present for a covered surface to be shown.
    output_->setPresentMode(VK_PRESENT_MODE_MAILBOX_KHR);
    renderer_->setOutput(output_);
    renderer_->setRecordsFrameMetrics(false);
}

IprVulkanSurfaceBackend::~IprVulkanSurfaceBackend() {
    output_->detachWayland();
}

ipr::LayerRenderer &IprVulkanSurfaceBackend::renderer() {
    return *renderer_;
}

ipr::vulkan::LayerRenderer &IprVulkanSurfaceBackend::vulkanRenderer() {
    return *renderer_;
}

ipr::vulkan::WindowOutput &IprVulkanSurfaceBackend::windowOutput() {
    return *output_;
}

bool IprVulkanSurfaceBackend::attachWayland(
    wl_display *display, wl_surface *surface, int32_t pixelWidth, int32_t pixelHeight
) {
    if (!output_->attachWayland(display, surface, pixelWidth, pixelHeight)) {
        return false;
    }
    if (const auto format = output_->format(); format != preparedFormat_) {
        // The pipelines, before the first frame needs them. They stay when the surface is hidden.
        renderer_->prepare(format);
        preparedFormat_ = format;
    }
    return true;
}

void IprVulkanSurfaceBackend::resizeWayland(int32_t pixelWidth, int32_t pixelHeight) {
    output_->resizeWayland(pixelWidth, pixelHeight);
}

void IprVulkanSurfaceBackend::detachWayland() {
    // Waits for the GPU, and has the renderer free its images too.
    output_->detachWayland();
}

bool IprVulkanSurfaceBackend::isAttached() const {
    return output_->isAttached();
}

void IprVulkanSurfaceBackend::setRenderScale(double scale) {
    renderer_->setRenderScale(scale);
}

void IprVulkanSurfaceBackend::setNeedsRedraw() {
    renderer_->setNeedsRedraw();
}

bool IprVulkanSurfaceBackend::needsRedraw() const {
    return renderer_->needsRedraw();
}

bool IprVulkanSurfaceBackend::renderAndPresent() {
    // A rendered frame is not always a presented one, and only a present commits the wl_surface.
    const uint64_t presented = output_->presentedFrameCount();
    renderer_->renderIfNeeded();
    return output_->presentedFrameCount() != presented;
}

bool IprVulkanSurfaceBackend::hasPendingWork() const {
    return renderer_->hasPendingWork();
}

void IprVulkanSurfaceBackend::pollCompletedWork() {
    renderer_->pollCompletedWork();
}

} // namespace uiui::wayland
