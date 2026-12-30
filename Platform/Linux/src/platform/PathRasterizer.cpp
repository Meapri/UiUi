#include "Source/Images/Internal/PathRasterizer.h"
#include <cairo.h>
#include <memory>

namespace uiui::detail {
namespace {
void addPath(cairo_t *context, const VectorGlyph::Layer &layer) {
    const float *point = layer.points.data();
    const float *const end = point + layer.points.size();
    for (const auto verb : layer.verbs) {
        const int count = verb == VectorGlyph::Verb::Close   ? 0
                          : verb == VectorGlyph::Verb::Quad  ? 4
                          : verb == VectorGlyph::Verb::Cubic ? 6
                                                             : 2;
        if (end - point < count) {
            return;
        }
        switch (verb) {
            case VectorGlyph::Verb::Move:
                cairo_move_to(context, point[0], point[1]);
                break;
            case VectorGlyph::Verb::Line:
                cairo_line_to(context, point[0], point[1]);
                break;
            case VectorGlyph::Verb::Quad: {
                double x = point[0];
                double y = point[1];
                if (cairo_has_current_point(context)) {
                    cairo_get_current_point(context, &x, &y);
                }
                // The cubic with the same shape.
                cairo_curve_to(
                    context,
                    x + (point[0] - x) * 2 / 3,
                    y + (point[1] - y) * 2 / 3,
                    point[2] + (point[0] - point[2]) * 2.0 / 3,
                    point[3] + (point[1] - point[3]) * 2.0 / 3,
                    point[2],
                    point[3]
                );
                break;
            }
            case VectorGlyph::Verb::Cubic:
                cairo_curve_to(context, point[0], point[1], point[2], point[3], point[4], point[5]);
                break;
            case VectorGlyph::Verb::Close:
                cairo_close_path(context);
                break;
        }
        point += count;
    }
}
} // namespace

bool canRasterizeVectorGlyphs() {
    return true;
}

bool rasterizeVectorGlyph(
    const VectorGlyph &glyph,
    double originX,
    double originY,
    double scaleX,
    double scaleY,
    size_t width,
    size_t height,
    std::vector<uint8_t> &pixels
) {
    if (width == 0 || height == 0 || width > 16384 || height > 16384) {
        return false;
    }
    const std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> coverage(
        cairo_image_surface_create(CAIRO_FORMAT_A8, static_cast<int>(width), static_cast<int>(height)),
        &cairo_surface_destroy
    );
    const std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context(
        cairo_create(coverage.get()), &cairo_destroy
    );
    cairo_set_antialias(context.get(), CAIRO_ANTIALIAS_BEST);
    // Glyph units run y up.
    cairo_translate(context.get(), originX, double(height) - originY);
    cairo_scale(context.get(), scaleX, -scaleY);
    for (const auto &layer : glyph.layers) {
        const bool clears = layer.operation == VectorGlyph::Operation::Clear;
        const bool evenOdd = layer.fillRule == VectorGlyph::FillRule::EvenOdd;
        cairo_set_operator(context.get(), clears ? CAIRO_OPERATOR_DEST_OUT : CAIRO_OPERATOR_OVER);
        cairo_set_fill_rule(context.get(), evenOdd ? CAIRO_FILL_RULE_EVEN_ODD : CAIRO_FILL_RULE_WINDING);
        cairo_new_path(context.get());
        addPath(context.get(), layer);
        cairo_fill(context.get());
    }
    if (cairo_status(context.get()) != CAIRO_STATUS_SUCCESS) {
        return false;
    }
    cairo_surface_flush(coverage.get());
    const uint8_t *source = cairo_image_surface_get_data(coverage.get());
    const int stride = cairo_image_surface_get_stride(coverage.get());
    // Opaque black under the coverage.
    pixels.assign(width * height * 4, 0);
    for (size_t y = 0; y < height; ++y) {
        const uint8_t *row = source + y * static_cast<size_t>(stride);
        for (size_t x = 0; x < width; ++x) {
            pixels[(y * width + x) * 4 + 3] = row[x];
        }
    }
    return true;
}
} // namespace uiui::detail
