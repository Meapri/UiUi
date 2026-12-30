#pragma once

#include "UiUiLinux/SurfaceBackend.h"
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <list>

// A software VulkanSurfaceOutput for the tests: fills wl_shm buffers and commits as vkQueuePresentKHR does.
namespace uiui::wayland::testing {

class ShmOutput final : public VulkanSurfaceOutput {
    public:
    // Premultiplied BGRA8, width * 4 bytes a row.
    using Painter = std::function<void(uint32_t *pixels, int32_t width, int32_t height, double scale)>;

    explicit ShmOutput(Painter painter) : painter_(std::move(painter)) {}

    ~ShmOutput() override {
        detachWayland();
        if (shm_) {
            wl_shm_destroy(shm_);
        }
    }

    bool attachWayland(wl_display *display, wl_surface *surface, int32_t width, int32_t height) override {
        if (!shm_) {
            // A queue of its own, as a Vulkan driver has.
            auto *queue = wl_display_create_queue(display);
            auto *wrapper = static_cast<wl_display *>(wl_proxy_create_wrapper(display));
            wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(wrapper), queue);
            auto *registry = wl_display_get_registry(wrapper);
            wl_proxy_wrapper_destroy(wrapper);
            static constexpr wl_registry_listener listener{
                [](void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
                    if (std::strcmp(interface, wl_shm_interface.name) == 0) {
                        static_cast<ShmOutput *>(data)->shm_ =
                            static_cast<wl_shm *>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
                    }
                },
                [](void *, wl_registry *, uint32_t) {},
            };
            wl_registry_add_listener(registry, &listener, this);
            wl_display_roundtrip_queue(display, queue);
            wl_registry_destroy(registry);
            if (!shm_) {
                return false;
            }
            wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(shm_), nullptr);
            wl_event_queue_destroy(queue);
        }
        surface_ = surface;
        resizeWayland(width, height);
        return true;
    }

    void resizeWayland(int32_t width, int32_t height) override {
        width_ = width;
        height_ = height;
        needsRedraw_ = true;
    }

    void detachWayland() override {
        surface_ = nullptr;
        buffers_.clear();
    }

    bool isAttached() const override {
        return surface_ != nullptr;
    }

    void setRenderScale(double scale) override {
        scale_ = scale;
    }

    void setNeedsRedraw() override {
        needsRedraw_ = true;
    }

    bool needsRedraw() const override {
        return needsRedraw_;
    }

    bool renderAndPresent() override {
        std::erase_if(buffers_, [&](const Buffer &b) {
            return !b.busy && (b.width != width_ || b.height != height_);
        });
        auto found = std::ranges::find_if(buffers_, [](const Buffer &buffer) { return !buffer.busy; });
        if (found == buffers_.end()) {
            buffers_.emplace_back(shm_, width_, height_);
            found = std::prev(buffers_.end());
        }
        painter_(found->pixels, width_, height_, scale_);
        found->busy = true;
        wl_surface_attach(surface_, found->buffer, 0, 0);
        wl_surface_damage_buffer(surface_, 0, 0, width_, height_);
        wl_surface_commit(surface_);
        needsRedraw_ = false;
        return true;
    }

    // Bytes of pixel memory held: zero while hidden.
    size_t residentBytes() const {
        size_t total = 0;
        for (const auto &buffer : buffers_) {
            total += buffer.bytes;
        }
        return total;
    }

    private:
    struct Buffer {
        Buffer(wl_shm *shm, int32_t w, int32_t h) : width(w), height(h), bytes(size_t(w) * size_t(h) * 4) {
            const int fd = memfd_create("uiui-shm", MFD_CLOEXEC);
            [[maybe_unused]] const int result = ftruncate(fd, static_cast<off_t>(bytes));
            pixels = static_cast<uint32_t *>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
            auto *pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(bytes));
            buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            static constexpr wl_buffer_listener listener{[](void *data, wl_buffer *) {
                static_cast<Buffer *>(data)->busy = false;
            }};
            wl_buffer_add_listener(buffer, &listener, this);
        }

        ~Buffer() {
            wl_buffer_destroy(buffer);
            munmap(pixels, bytes);
        }

        Buffer(const Buffer &) = delete;
        Buffer &operator=(const Buffer &) = delete;

        int32_t width;
        int32_t height;
        size_t bytes;
        uint32_t *pixels = nullptr;
        wl_buffer *buffer = nullptr;
        bool busy = false;
    };

    Painter painter_;
    wl_shm *shm_ = nullptr;
    wl_surface *surface_ = nullptr;
    int32_t width_ = 0;
    int32_t height_ = 0;
    double scale_ = 1;
    bool needsRedraw_ = false;
    std::list<Buffer> buffers_;
};

} // namespace uiui::wayland::testing
