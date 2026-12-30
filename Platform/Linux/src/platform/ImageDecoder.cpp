#include "Source/Images/Internal/ImageDecoder.h"
#include "UiUiLinux/LinuxImages.h"
#include <cairo.h>
#include <librsvg/rsvg.h>
#include <turbojpeg.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

namespace uiui {
namespace {
constexpr size_t kMaximumBytes = 64 * 1024 * 1024;
constexpr double kMaximumPixels = 16 * 1024 * 1024;

using Bytes = std::span<const uint8_t>;
using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using Context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;

bool isAllowed(double width, double height) {
    return width >= 1 && height >= 1 && width * height <= kMaximumPixels;
}

// Tightly packed, premultiplied BGRA8 pixels.
class Bitmap final : public ipr::ImageSource {
    public:
    Bitmap(size_t width, size_t height, bool opaque, std::vector<uint8_t> pixels)
        : width_(width), height_(height), opaque_(opaque), pixels_(std::move(pixels)) {}

    ipr::Size pixelSize() const override {
        return {double(width_), double(height_)};
    }

    bool isOpaque() const override {
        return opaque_;
    }

    bool rasterize(
        size_t width, size_t height, ipr::Size contentSize, std::vector<uint8_t> &pixels
    ) const override {
        if (contentSize != pixelSize() || width < width_ || height < height_ || width > SIZE_MAX / 4 ||
            height > SIZE_MAX / (width * 4)) {
            return false;
        }
        if (width == width_ && height == height_) {
            pixels = pixels_;
            return true;
        }
        pixels.assign(width * height * 4, 0);
        copyRows(0, 0, width_, height_, pixels.data(), width * 4);
        return true;
    }

    bool rasterizeRegion(ipr::Rect region, std::vector<uint8_t> &pixels) const override {
        const auto [origin, size] = region;
        const auto isWhole = [](double value) { return value == std::floor(value); };
        if (!(origin.x >= 0) || !(origin.y >= 0) || !(size.width >= 1) || !(size.height >= 1) ||
            origin.x + size.width > double(width_) || origin.y + size.height > double(height_) ||
            !isWhole(origin.x) || !isWhole(origin.y) || !isWhole(size.width) || !isWhole(size.height)) {
            return false;
        }
        const auto width = size_t(size.width);
        const auto height = size_t(size.height);
        pixels.resize(width * height * 4);
        copyRows(size_t(origin.x), size_t(origin.y), width, height, pixels.data(), width * 4);
        return true;
    }

    private:
    void copyRows(size_t x, size_t y, size_t width, size_t height, uint8_t *out, size_t stride) const {
        for (size_t row = 0; row < height; ++row) {
            std::memcpy(out + row * stride, pixels_.data() + ((y + row) * width_ + x) * 4, width * 4);
        }
    }

    size_t width_;
    size_t height_;
    bool opaque_;
    std::vector<uint8_t> pixels_;
};

// ARGB32 or RGB24, whose native words are BGRA8 bytes on the little-endian machines Linux desktops are.
std::shared_ptr<const Bitmap> bitmap(cairo_surface_t *surface) {
    cairo_surface_flush(surface);
    const auto width = size_t(cairo_image_surface_get_width(surface));
    const auto height = size_t(cairo_image_surface_get_height(surface));
    const auto stride = size_t(cairo_image_surface_get_stride(surface));
    const uint8_t *data = cairo_image_surface_get_data(surface);
    const bool opaque = cairo_image_surface_get_format(surface) == CAIRO_FORMAT_RGB24;
    if (!data || cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        return nullptr;
    }
    std::vector<uint8_t> pixels(width * height * 4);
    for (size_t y = 0; y < height; ++y) {
        std::memcpy(pixels.data() + y * width * 4, data + y * stride, width * 4);
    }
    if (opaque) {
        // RGB24 leaves the fourth byte undefined.
        for (size_t index = 3; index < pixels.size(); index += 4) {
            pixels[index] = 255;
        }
    }
    return std::make_shared<Bitmap>(width, height, opaque, std::move(pixels));
}

uint32_t bigEndian(const uint8_t *bytes) {
    return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

std::shared_ptr<const Bitmap> decodePNG(Bytes data) {
    // The size is in the header chunk, right behind the signature.
    if (data.size() < 33 || !isAllowed(bigEndian(&data[16]), bigEndian(&data[20]))) {
        return nullptr;
    }
    const auto read = [](void *closure, unsigned char *out, unsigned int length) {
        auto &rest = *static_cast<Bytes *>(closure);
        if (length > rest.size()) {
            return CAIRO_STATUS_READ_ERROR;
        }
        std::memcpy(out, rest.data(), length);
        rest = rest.subspan(length);
        return CAIRO_STATUS_SUCCESS;
    };
    const Surface decoded(cairo_image_surface_create_from_png_stream(read, &data), &cairo_surface_destroy);
    if (cairo_surface_status(decoded.get()) != CAIRO_STATUS_SUCCESS) {
        return nullptr;
    }
    const auto format = cairo_image_surface_get_format(decoded.get());
    if (format == CAIRO_FORMAT_ARGB32 || format == CAIRO_FORMAT_RGB24) {
        return bitmap(decoded.get());
    }
    // 16 bits per channel arrive as floats.
    const Surface converted(
        cairo_image_surface_create(
            cairo_surface_get_content(decoded.get()) == CAIRO_CONTENT_COLOR ? CAIRO_FORMAT_RGB24
                                                                            : CAIRO_FORMAT_ARGB32,
            cairo_image_surface_get_width(decoded.get()),
            cairo_image_surface_get_height(decoded.get())
        ),
        &cairo_surface_destroy
    );
    const Context context(cairo_create(converted.get()), &cairo_destroy);
    cairo_set_source_surface(context.get(), decoded.get(), 0, 0);
    cairo_paint(context.get());
    return bitmap(converted.get());
}

std::shared_ptr<const Bitmap> decodeJPEG(Bytes data) {
    const std::unique_ptr<void, decltype(&tjDestroy)> decoder(tjInitDecompress(), &tjDestroy);
    int width = 0;
    int height = 0;
    int subsampling = 0;
    int colorspace = 0;
    if (!decoder ||
        tjDecompressHeader3(
            decoder.get(), data.data(), data.size(), &width, &height, &subsampling, &colorspace
        ) != 0 ||
        !isAllowed(width, height)) {
        return nullptr;
    }
    std::vector<uint8_t> pixels(size_t(width) * size_t(height) * 4);
    // A warning (a truncated file) still gives a picture.
    if (tjDecompress2(
            decoder.get(), data.data(), data.size(), pixels.data(), width, 0, height, TJPF_BGRA, 0
        ) != 0 &&
        tjGetErrorCode(decoder.get()) == TJERR_FATAL) {
        return nullptr;
    }
    return std::make_shared<Bitmap>(size_t(width), size_t(height), true, std::move(pixels));
}

using SVG = std::unique_ptr<RsvgHandle, decltype(&g_object_unref)>;

SVG parseSVG(Bytes data) {
    // Without a base URI, references to other files are not followed.
    return {rsvg_handle_new_from_data(data.data(), data.size(), nullptr), &g_object_unref};
}

ipr::Size intrinsicSize(RsvgHandle *svg) {
    double width = 0;
    double height = 0;
    if (rsvg_handle_get_intrinsic_size_in_pixels(svg, &width, &height)) {
        return {width, height};
    }
    gboolean hasWidth = false;
    gboolean hasHeight = false;
    gboolean hasBox = false;
    RsvgLength widthLength;
    RsvgLength heightLength;
    RsvgRectangle box{};
    rsvg_handle_get_intrinsic_dimensions(
        svg, &hasWidth, &widthLength, &hasHeight, &heightLength, &hasBox, &box
    );
    // CSS's size for a picture that names none.
    return hasBox ? ipr::Size{box.width, box.height} : ipr::Size{300, 150};
}

std::shared_ptr<const Bitmap> drawSVG(RsvgHandle *svg, double pixelWidth, double pixelHeight) {
    const double width = std::ceil(pixelWidth - 1e-6);
    const double height = std::ceil(pixelHeight - 1e-6);
    if (!isAllowed(width, height)) {
        return nullptr;
    }
    const Surface surface(
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, int(width), int(height)), &cairo_surface_destroy
    );
    const Context context(cairo_create(surface.get()), &cairo_destroy);
    const RsvgRectangle viewport{0, 0, width, height};
    if (!rsvg_handle_render_document(svg, context.get(), &viewport, nullptr)) {
        return nullptr;
    }
    return bitmap(surface.get());
}

bool isSVG(Bytes data) {
    if (data.size() > 2 && data[0] == 0x1F && data[1] == 0x8B) {
        return true; // svgz; the parser refuses other compressed data.
    }
    const std::string_view head(
        reinterpret_cast<const char *>(data.data()), std::min<size_t>(data.size(), 4096)
    );
    return head.find("<svg") != std::string_view::npos;
}
} // namespace

std::shared_ptr<const Image> svgImage(Bytes data, ipr::Size size, double displayScale) {
    if (data.empty() || data.size() > kMaximumBytes || !(displayScale > 0) || !isSVG(data)) {
        return nullptr;
    }
    const auto svg = parseSVG(data);
    return svg ? Image::fromSource(
                     drawSVG(svg.get(), size.width * displayScale, size.height * displayScale), displayScale
                 )
               : nullptr;
}

namespace detail {
std::shared_ptr<const ipr::ImageSource> decodeImage(Bytes data) {
    if (data.size() < 4 || data.size() > kMaximumBytes) {
        return nullptr;
    }
    if (std::memcmp(data.data(), "\x89PNG", 4) == 0) {
        return decodePNG(data);
    }
    if (std::memcmp(data.data(), "\xFF\xD8\xFF", 3) == 0) {
        return decodeJPEG(data);
    }
    if (isSVG(data)) {
        if (const auto svg = parseSVG(data)) {
            const auto size = intrinsicSize(svg.get());
            return drawSVG(svg.get(), size.width, size.height);
        }
    }
    return nullptr;
}
} // namespace detail
} // namespace uiui
