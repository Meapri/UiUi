// UiUi's platform services on Linux: images, symbols and where resources are looked for.
#include "Check.h"
#include "Source/Application/Internal/DefaultWritingDirection.h"
#include "Source/Images/Internal/ImageDecoder.h"
#include "Source/Images/Internal/PathRasterizer.h"
#include "Source/Resources/Internal/ResourceLocation.h"
#include "UiUiLinux/LinuxImages.h"
#include <cairo.h>
#include <turbojpeg.h>
#include <array>
#include <cstdlib>
#include <string_view>

using namespace uiui;

namespace {
using Bytes = std::vector<uint8_t>;
using Pixel = std::array<int, 4>; // blue, green, red, alpha

Bytes png(cairo_format_t format, double alpha) {
    auto *surface = cairo_image_surface_create(format, 4, 2);
    auto *context = cairo_create(surface);
    cairo_set_source_rgba(context, 1, 0.5, 0, alpha);
    cairo_paint(context);
    Bytes bytes;
    cairo_surface_write_to_png_stream(
        surface,
        [](void *out, const unsigned char *data, unsigned int length) {
            static_cast<Bytes *>(out)->insert(static_cast<Bytes *>(out)->end(), data, data + length);
            return CAIRO_STATUS_SUCCESS;
        },
        &bytes
    );
    cairo_destroy(context);
    cairo_surface_destroy(surface);
    return bytes;
}

Bytes jpeg() {
    const Bytes red = [] {
        Bytes pixels;
        for (int index = 0; index < 16 * 16; ++index) {
            pixels.insert(pixels.end(), {0, 0, 255, 0});
        }
        return pixels;
    }();
    auto *encoder = tjInitCompress();
    unsigned char *out = nullptr;
    unsigned long size = 0;
    tjCompress2(encoder, red.data(), 16, 0, 16, TJPF_BGRX, &out, &size, TJSAMP_444, 95, 0);
    Bytes bytes(out, out + size);
    tjFree(out);
    tjDestroy(encoder);
    return bytes;
}

std::span<const uint8_t> data(std::string_view text) {
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

Pixel pixel(const ipr::ImageSource &source, size_t x, size_t y) {
    const auto size = source.pixelSize();
    Bytes pixels;
    CHECK(source.rasterize(size_t(size.width), size_t(size.height), size, pixels));
    const auto *at = &pixels[(y * size_t(size.width) + x) * 4];
    return {at[0], at[1], at[2], at[3]};
}

bool near(Pixel a, Pixel b, int tolerance = 2) {
    for (size_t index = 0; index < a.size(); ++index) {
        if (std::abs(a[index] - b[index]) > tolerance) {
            return false;
        }
    }
    return true;
}

void images() {
    const auto translucent = detail::decodeImage(png(CAIRO_FORMAT_ARGB32, 0.5));
    CHECK(translucent && !translucent->isOpaque());
    CHECK((translucent->pixelSize() == ipr::Size{4, 2}));
    CHECK(near(pixel(*translucent, 3, 1), {0, 64, 128, 128})); // premultiplied

    const auto opaque = detail::decodeImage(png(CAIRO_FORMAT_RGB24, 1));
    CHECK(opaque && opaque->isOpaque() && near(pixel(*opaque, 0, 0), {0, 128, 255, 255}));

    const auto deep = detail::decodeImage(png(CAIRO_FORMAT_RGBA128F, 0.5)); // 16 bits per channel
    CHECK(deep && !deep->isOpaque() && near(pixel(*deep, 0, 0), {0, 64, 128, 128}));

    Bytes region;
    CHECK(opaque->rasterizeRegion({1, 1, 2, 1}, region) && region.size() == 8 && region[7] == 255);
    CHECK(!opaque->rasterizeRegion({3, 1, 2, 1}, region) && !opaque->rasterizeRegion({0.5, 0, 1, 1}, region));

    const auto photo = detail::decodeImage(jpeg());
    CHECK(photo && photo->isOpaque() && near(pixel(*photo, 8, 8), {0, 0, 255, 255}, 6));

    auto broken = png(CAIRO_FORMAT_ARGB32, 1);
    broken.resize(broken.size() / 2);
    CHECK(!detail::decodeImage(broken));
    broken = png(CAIRO_FORMAT_ARGB32, 1);
    broken[16] = 0x7F; // a width of two thousand million
    CHECK(!detail::decodeImage(broken));
    CHECK(!detail::decodeImage(data("not an image")) && !detail::decodeImage({}));
}

void vectorImages() {
    constexpr std::string_view svg =
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"><rect width="4" height="8" fill="#f00"/></svg>)";
    const auto own = detail::decodeImage(data(svg));
    CHECK(own && (own->pixelSize() == ipr::Size{8, 8}));
    CHECK(near(pixel(*own, 1, 4), {0, 0, 255, 255}) && near(pixel(*own, 6, 4), {0, 0, 0, 0}));

    // 24 points on a 1.5x display: 36 sharp pixels.
    const auto icon = svgImage(data(svg), {24, 24}, 1.5);
    CHECK(icon && (icon->size() == ipr::Size{24, 24}));
    CHECK(!svgImage(data("<svg"), {24, 24}, 1.5));
}

void symbols() {
    using Verb = detail::VectorGlyph::Verb;
    detail::VectorGlyph glyph;
    // The left half, minus its lower half, in units that run y up.
    glyph.layers.push_back({
        .operation = detail::VectorGlyph::Operation::Fill,
        .fillRule = detail::VectorGlyph::FillRule::NonZero,
        .verbs = {Verb::Move, Verb::Line, Verb::Line, Verb::Line, Verb::Close},
        .points = {0, 0, 0.5, 0, 0.5, 1, 0, 1},
    });
    glyph.layers.push_back({
        .operation = detail::VectorGlyph::Operation::Clear,
        .fillRule = detail::VectorGlyph::FillRule::NonZero,
        .verbs = {Verb::Move, Verb::Line, Verb::Quad, Verb::Cubic, Verb::Close},
        .points = {0, 0, 1, 0, 1, 0.25, 1, 0.5, 0.75, 0.5, 0.25, 0.5, 0, 0.5},
    });
    Bytes pixels;
    CHECK(detail::canRasterizeVectorGlyphs());
    CHECK(detail::rasterizeVectorGlyph(glyph, 0, 0, 10, 10, 10, 10, pixels));
    const auto alpha = [&](size_t x, size_t y) { return pixels[(y * 10 + x) * 4 + 3]; };
    CHECK(alpha(2, 2) == 255 && alpha(7, 2) == 0 && alpha(2, 7) == 0);
    CHECK(!detail::rasterizeVectorGlyph(glyph, 0, 0, 1, 1, 0, 10, pixels));
}

void environment() {
    setenv("LC_ALL", "", 1);
    setenv("LC_MESSAGES", "ar_EG.UTF-8", 1);
    CHECK(detail::defaultWritingDirectionIsRightToLeft());
    setenv("LC_ALL", "ko_KR.UTF-8", 1);
    CHECK(!detail::defaultWritingDirectionIsRightToLeft());
    CHECK(detail::executableDirectory() && std::filesystem::is_directory(*detail::executableDirectory()));
}
} // namespace

int main() {
    images();
    vectorImages();
    symbols();
    environment();
    return failures;
}
