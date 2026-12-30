// uiui-record X Y W H SECONDS [FILE]   watches a part of the output, in points, for flicker.
//
// Takes every frame the compositor draws while the caller has something appear or leave, and compares them.
// Says `recording` when it has begun, and at the end one line:
//
//   frames=61 moved=24 rise=0.02@30 jump=1.04@19
//
// rise   how far the picture ever went back from what it settled on: something came, went and came again
// jump   the largest change of a single frame against the largest one before it, once the movement is under
//        way: something popped in or out. A frame that took two refreshes may change twice as much.
//
// The distances are mean differences of brightness, 0 to 255. FILE.raw gets the frames (BGRX) and FILE.txt their
// number, size and times, for looking at them.
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
constexpr size_t kMostFrames = 240;
// Less is the noise of a pointer or a caret.
constexpr double kMoves = 0.05;
// So many steps a movement takes to get up to speed.
constexpr size_t kFirstSteps = 5;

struct Frame {
    uint32_t *pixels;
    double time;
};

wl_display *display;
wl_shm *shm;
wl_output *output;
zwlr_screencopy_manager_v1 *manager;
int32_t area[4];
uint32_t format, width, height, stride;
std::vector<Frame> frames;
wl_buffer *buffer;
uint32_t *pixels;

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void next();

constexpr zwlr_screencopy_frame_v1_listener frameListener{
    .buffer =
        [](void *, zwlr_screencopy_frame_v1 *, uint32_t f, uint32_t w, uint32_t h, uint32_t s) {
            format = f;
            width = w;
            height = h;
            stride = s;
        },
    .flags = [](void *, zwlr_screencopy_frame_v1 *, uint32_t) {},
    .ready =
        [](void *, zwlr_screencopy_frame_v1 *frame, uint32_t high, uint32_t low, uint32_t nanoseconds) {
            frames.push_back({pixels, double(uint64_t(high) << 32 | low) + nanoseconds / 1e9});
            wl_buffer_destroy(buffer);
            zwlr_screencopy_frame_v1_destroy(frame);
            next();
        },
    .failed =
        [](void *, zwlr_screencopy_frame_v1 *) {
            std::fprintf(stderr, "the compositor refused a capture\n");
            std::exit(1);
        },
    .damage = [](void *, zwlr_screencopy_frame_v1 *, uint32_t, uint32_t, uint32_t, uint32_t) {},
    .linux_dmabuf = [](void *, zwlr_screencopy_frame_v1 *, uint32_t, uint32_t, uint32_t) {},
    .buffer_done =
        [](void *, zwlr_screencopy_frame_v1 *frame) {
            const size_t bytes = size_t(stride) * height;
            const int fd = memfd_create("uiui-record", MFD_CLOEXEC);
            if (ftruncate(fd, off_t(bytes)) != 0) {
                std::exit(1);
            }
            pixels = static_cast<uint32_t *>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
            auto *pool = wl_shm_create_pool(shm, fd, int32_t(bytes));
            buffer = wl_shm_pool_create_buffer(pool, 0, int32_t(width), int32_t(height), int32_t(stride), format);
            wl_shm_pool_destroy(pool);
            close(fd);
            // The first one as it is, then each that shows something new.
            frames.empty() ? zwlr_screencopy_frame_v1_copy(frame, buffer)
                           : zwlr_screencopy_frame_v1_copy_with_damage(frame, buffer);
        },
};

void next() {
    if (frames.size() < kMostFrames) {
        auto *frame = zwlr_screencopy_manager_v1_capture_output_region(
            manager, 0, output, area[0], area[1], area[2], area[3]
        );
        zwlr_screencopy_frame_v1_add_listener(frame, &frameListener, nullptr);
    }
}

constexpr wl_registry_listener registryListener{
    [](void *, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
        const auto bind = [&](auto *&object, const wl_interface &type, uint32_t version) {
            if (!object && std::strcmp(interface, type.name) == 0) {
                object = static_cast<std::remove_reference_t<decltype(object)>>(
                    wl_registry_bind(registry, name, &type, version)
                );
            }
        };
        bind(shm, wl_shm_interface, 1);
        bind(output, wl_output_interface, 1);
        bind(manager, zwlr_screencopy_manager_v1_interface, 3);
    },
    [](void *, wl_registry *, uint32_t) {},
};

// Every second pixel of every second row is plenty.
double distance(const Frame &a, const Frame &b) {
    uint64_t sum = 0;
    const auto light = [](uint32_t p) {
        return int(((p & 255) * 29 + (p >> 8 & 255) * 150 + (p >> 16 & 255) * 77) >> 8);
    };
    for (uint32_t y = 0; y < height; y += 2) {
        const auto *left = a.pixels + size_t(y) * stride / 4;
        const auto *right = b.pixels + size_t(y) * stride / 4;
        for (uint32_t x = 0; x < width; x += 2) {
            sum += uint64_t(std::abs(light(left[x]) - light(right[x])));
        }
    }
    return double(sum) / (double((width + 1) / 2) * double((height + 1) / 2));
}

void save(const std::string &path) {
    auto *raw = std::fopen((path + ".raw").c_str(), "wb");
    auto *text = std::fopen((path + ".txt").c_str(), "w");
    if (!raw || !text) {
        std::exit(1);
    }
    std::fprintf(text, "%zu %u %u %u\n", frames.size(), width, height, format);
    for (const auto &frame : frames) {
        for (uint32_t y = 0; y < height; ++y) {
            std::fwrite(frame.pixels + size_t(y) * stride / 4, 4, width, raw);
        }
        std::fprintf(text, "%.6f\n", frame.time);
    }
    std::fclose(raw);
    std::fclose(text);
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 6) {
        std::fprintf(stderr, "uiui-record X Y W H SECONDS [FILE]\n");
        return 2;
    }
    for (int i = 0; i < 4; ++i) {
        area[i] = std::atoi(argv[i + 1]);
    }
    display = wl_display_connect(nullptr);
    if (!display) {
        return 1;
    }
    wl_registry_add_listener(wl_display_get_registry(display), &registryListener, nullptr);
    wl_display_roundtrip(display);
    if (!manager || !output || !shm) {
        return 1;
    }
    next();
    bool told = false;
    for (const double end = now() + std::atof(argv[5]); now() < end;) {
        wl_display_flush(display);
        pollfd ready{wl_display_get_fd(display), POLLIN, 0};
        if (poll(&ready, 1, 10) > 0 && wl_display_dispatch(display) < 0) {
            return 1;
        }
        if (!frames.empty() && !std::exchange(told, true)) {
            std::puts("recording");
            std::fflush(stdout);
        }
    }

    double refresh = 1;
    for (size_t i = 1; i < frames.size(); ++i) {
        refresh = std::min(refresh, frames[i].time - frames[i - 1].time);
    }
    double nearest = 1e9, rise = 0, before = 0, jump = 0;
    size_t riseAt = 0, jumpAt = 0, moved = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        const double left = distance(frames[i], frames.back());
        const double late = i > 0 ? std::round((frames[i].time - frames[i - 1].time) / refresh) : 1;
        const double step = i > 0 ? distance(frames[i], frames[i - 1]) / std::max(late, 1.0) : 0;
        moved += step > kMoves;
        if (left - nearest > rise) {
            rise = left - nearest;
            riseAt = i;
        }
        nearest = std::min(nearest, left);
        if (moved > kFirstSteps && step > kMoves && step / before > jump) {
            jump = step / before;
            jumpAt = i;
        }
        before = std::max(before, step);
    }
    std::printf(
        "frames=%zu moved=%zu rise=%.2f@%zu jump=%.2f@%zu\n", frames.size(), moved, rise, riseAt, jump, jumpAt
    );
    if (argc > 6) {
        save(argv[6]);
    }
    return 0;
}
