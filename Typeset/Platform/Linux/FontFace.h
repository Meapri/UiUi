//
//  Typeset's Linux backend.
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct FT_FaceRec_;
struct hb_font_t;

// Faces found by Fontconfig, shaped by HarfBuzz and drawn by FreeType. Faces are opened once per
// process and never closed, so repeated layouts reach neither the disk nor Fontconfig. Everything
// here can be used from any thread.
namespace typeset::detail::freetype {
struct GlyphBitmap {
    // The bitmap's top-left corner from the pen position on the baseline, in pixels, y down.
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    // Premultiplied BGRA8 for color glyphs, else one byte of coverage per pixel.
    bool color = false;
    std::vector<uint8_t> pixels;
};

// Metrics as fractions of the font size; the descent is positive.
struct FaceMetrics {
    double ascent = 0;
    double descent = 0;
    double lineGap = 0;
    double capHeight = 0;
    double xHeight = 0;
    // The farthest any glyph's ink reaches above and below the baseline.
    double inkAbove = 0;
    double inkBelow = 0;
};

struct FaceDescription {
    std::string path;
    int index = 0;
    // The OpenType weight, 1 through 1000.
    int weight = 400;
    bool italic = false;
    std::string family;
    std::string postScriptName;
    // Fontconfig variation settings of a variable font, as in `wght=500`.
    std::string variations;
    // Slants the upright outlines: the family has no italic face.
    bool synthesizesItalic = false;
};

// One face, or one instance of a variable face.
class Face {
    public:
    // Null when the file is not a font FreeType and HarfBuzz can both use. `opticalSize` sets the
    // optical size axis of variable faces that have one.
    static std::shared_ptr<const Face> open(const FaceDescription &description, double opticalSize);

    ~Face();
    Face(const Face &) = delete;
    Face &operator=(const Face &) = delete;

    const FaceDescription &description() const;
    const FaceMetrics &metrics() const;
    // Shapes in font units: a glyph position over `unitsPerEm` is a fraction of the font size.
    hb_font_t *shaper() const;
    double unitsPerEm() const;
    bool hasColorGlyphs() const;
    bool hasOpticalSizeAxis() const;
    bool covers(char32_t character) const;

    // The glyph at a size in pixels, moved right by `phase` quarters of a pixel. Null when the
    // glyph cannot be drawn; a glyph without ink has an empty bitmap.
    std::shared_ptr<const GlyphBitmap> glyph(uint32_t index, double pixelSize, int phase) const;

    // Calls `callback(bitmap, itemIndex)` for each glyph in a contiguous run under one lock,
    // avoiding per-glyph mutex and shared_ptr refcount overhead during line rasterization.
    struct GlyphDrawItem {
        uint32_t index = 0;
        int phase = 0;
        double column = 0;
        double y = 0;
    };
    using GlyphDrawCallback = void (*)(const GlyphBitmap &bitmap, const GlyphDrawItem &item, void *context);
    void drawCachedGlyphs(
        std::span<const GlyphDrawItem> items, double pixelSize, GlyphDrawCallback callback, void *context
    ) const;

    // Glyphs taller than this are drawn directly into the canvas instead of being cached.
    static constexpr double maximumCachedPixelSize = 256;

    // The coverage of an outline glyph with its pen at (x, y), cut to `clip`: left, top, width and
    // height in pixels, y down.
    std::optional<GlyphBitmap>
    glyphInClip(uint32_t index, double pixelSize, double x, double y, const int (&clip)[4]) const;

    private:
    struct Storage;
    explicit Face(std::unique_ptr<Storage> storage);
    std::unique_ptr<Storage> storage_;
};

enum class FamilyKind { System, Monospaced, Named };

// Describes the primary face of a font and the faces its missing characters fall back to.
struct FaceRequest {
    FamilyKind kind = FamilyKind::System;
    // The family name of a named face, as the font reports it.
    std::string family;
    // The installed family that stands in for `family`; empty when that is the family itself.
    std::string standIn;
    // The exact face, until its weight or slant is changed.
    std::string postScriptName;
    int weight = 400;
    bool italic = false;

    bool operator==(const FaceRequest &) const = default;
};

// A primary face with its fallbacks, in Fontconfig's order for the user's language.
class FaceSet {
    public:
    virtual ~FaceSet() = default;

    virtual const std::shared_ptr<const Face> &primary() const = 0;

    // The first face that has every character of a composed character, preferring color or
    // monochrome glyphs as asked. The primary face when none has them.
    virtual std::shared_ptr<const Face> faceFor(std::span<const char32_t> cluster, bool prefersColor) const = 0;

    // Fast path for a single non-emoji code point that may already be covered by `primary()`.
    std::shared_ptr<const Face> faceForSingle(char32_t character) const {
        const auto &head = primary();
        if (head->covers(character)) {
            return head;
        }
        return faceFor(std::span<const char32_t>(&character, 1), false);
    }
};

// Null when no font is installed.
std::shared_ptr<const FaceSet> faceSet(const FaceRequest &request, double pointSize);

// A face by its PostScript name, as the request that resolves to it. Fontconfig's generic family
// names and the metric-compatible stand-ins of Helvetica, Arial, Times and Courier resolve too.
std::optional<FaceRequest> requestForPostScriptName(std::string_view name);

// Whether the family of a named request has an italic face.
bool hasItalicFace(const FaceRequest &request);

// The user's language as a BCP 47 tag, from the environment.
const std::string &userLanguage();
} // namespace typeset::detail::freetype
