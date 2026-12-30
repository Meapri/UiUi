#pragma once

#include <cstdint>

struct wl_display;
struct wl_surface;

namespace uiui::wayland {

// What a LinuxSurface needs from a renderer. IprVulkanSurfaceBackend implements it over
// ipr::vulkan::WindowOutput and LayerRenderer; the tests use wl_shm.
//
// The surface decides when to draw. Before `renderAndPresent` it has already sent every request that belongs
// to the frame (ack_configure, viewport, regions, frame callback, glass cards), so the wl_surface.commit
// inside vkQueuePresentKHR applies them together with the new buffer.
class VulkanSurfaceOutput {
    public:
    virtual ~VulkanSurfaceOutput() = default;

    // Creates the VkSurfaceKHR and swapchain. The size is in physical pixels, already multiplied by the
    // fractional scale. False leaves the output detached.
    virtual bool
    attachWayland(wl_display *display, wl_surface *surface, int32_t pixelWidth, int32_t pixelHeight) = 0;
    virtual void resizeWayland(int32_t pixelWidth, int32_t pixelHeight) = 0;

    // The surface was hidden, closed or destroyed. Waits for the GPU and frees the swapchain, the
    // VkSurfaceKHR and transient render targets before it returns: a hidden surface holds no video memory.
    // The wl_surface is already unmapped, and stays valid until this returns.
    virtual void detachWayland() = 0;
    virtual bool isAttached() const = 0;

    // Physical pixels per point (1.5).
    virtual void setRenderScale(double scale) = 0;
    virtual void setNeedsRedraw() = 0;
    virtual bool needsRedraw() const = 0;

    // Draws the current scene and presents it. True only if the wl_surface was committed; on false the
    // surface commits the pending state by itself and tries again one refresh later.
    //
    // Must not wait for a wl_surface.frame event of an earlier present (FIFO in some drivers does): frames
    // are paced by the caller, so MAILBOX is the right present mode.
    virtual bool renderAndPresent() = 0;

    // Work that finishes without a Wayland event, such as a GPU luma readback. It is polled only while true.
    virtual bool hasPendingWork() const {
        return false;
    }

    virtual void pollCompletedWork() {}
};

} // namespace uiui::wayland
