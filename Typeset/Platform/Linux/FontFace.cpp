//
//  Typeset's Linux backend.
//

#include "Typeset/Platform/Linux/FontFace.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <climits>
#include <cmath>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include <hb-ot.h>
#include <hb.h>
#include <map>
#include <mutex>
#include <unordered_map>
#include FT_FREETYPE_H
#include FT_BITMAP_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H

namespace typeset::detail::freetype {
namespace {
// Fonts are drawn from static storage until the process ends, so the shared state is never destroyed.
template <class T> T &immortal() {
    static T *const value = new T;
    return *value;
}

struct Library {
    FT_Library library = nullptr;
    // FreeType opens and closes faces of one library on one thread at a time.
    std::mutex mutex;

    Library() {
        if (FT_Init_FreeType(&library) != 0) {
            library = nullptr;
        }
    }
};

struct PatternDeleter {
    void operator()(FcPattern *pattern) const {
        FcPatternDestroy(pattern);
    }
};
struct FontSetDeleter {
    void operator()(FcFontSet *set) const {
        FcFontSetDestroy(set);
    }
};
struct ObjectSetDeleter {
    void operator()(FcObjectSet *set) const {
        FcObjectSetDestroy(set);
    }
};
using Pattern = std::unique_ptr<FcPattern, PatternDeleter>;
using FontSet = std::unique_ptr<FcFontSet, FontSetDeleter>;
using ObjectSet = std::unique_ptr<FcObjectSet, ObjectSetDeleter>;

const FcChar8 *fcString(const std::string &string) {
    return reinterpret_cast<const FcChar8 *>(string.c_str());
}

std::string patternString(const FcPattern *pattern, const char *object, int index = 0) {
    FcChar8 *value = nullptr;
    if (FcPatternGetString(pattern, object, index, &value) != FcResultMatch || !value) {
        return {};
    }
    return reinterpret_cast<const char *>(value);
}

int patternInteger(const FcPattern *pattern, const char *object, int fallback) {
    int value = fallback;
    return FcPatternGetInteger(pattern, object, 0, &value) == FcResultMatch ? value : fallback;
}

bool patternBool(const FcPattern *pattern, const char *object) {
    FcBool value = FcFalse;
    return FcPatternGetBool(pattern, object, 0, &value) == FcResultMatch && value == FcTrue;
}

// The English family name, else the first.
std::string patternFamily(const FcPattern *pattern) {
    for (int index = 0;; ++index) {
        const std::string language = patternString(pattern, FC_FAMILYLANG, index);
        if (language.empty()) {
            break;
        }
        if (language == "en") {
            return patternString(pattern, FC_FAMILY, index);
        }
    }
    return patternString(pattern, FC_FAMILY);
}

bool patternHasFamily(const FcPattern *pattern, const std::string &family) {
    FcChar8 *value = nullptr;
    for (int index = 0; FcPatternGetString(pattern, FC_FAMILY, index, &value) == FcResultMatch; ++index) {
        if (FcStrCmpIgnoreCase(value, fcString(family)) == 0) {
            return true;
        }
    }
    return false;
}

int patternWeight(const FcPattern *pattern) {
    double weight = FC_WEIGHT_REGULAR;
    if (FcPatternGetDouble(pattern, FC_WEIGHT, 0, &weight) != FcResultMatch) {
        return 400;
    }
    return static_cast<int>(std::lround(FcWeightToOpenTypeDouble(weight)));
}

// Describes a font Fontconfig matched for a pattern.
FaceDescription describe(FcPattern *request, FcPattern *font) {
    const Pattern prepared(FcFontRenderPrepare(nullptr, request, font));
    const FcPattern *pattern = prepared ? prepared.get() : font;
    FaceDescription description;
    description.path = patternString(pattern, FC_FILE);
    description.index = patternInteger(pattern, FC_INDEX, 0);
    // The style of the font itself: the prepared pattern claims the slant Fontconfig would synthesize.
    description.weight = patternWeight(font);
    description.italic = patternInteger(font, FC_SLANT, FC_SLANT_ROMAN) != FC_SLANT_ROMAN;
    description.family = patternFamily(pattern);
    description.postScriptName = patternString(pattern, FC_POSTSCRIPT_NAME);
    description.variations = patternString(pattern, FC_FONT_VARIATIONS);
    return description;
}

Pattern makePattern(std::span<const std::string> families, int weight, bool italic) {
    Pattern pattern(FcPatternCreate());
    for (const auto &family : families) {
        FcPatternAddString(pattern.get(), FC_FAMILY, fcString(family));
    }
    FcPatternAddDouble(pattern.get(), FC_WEIGHT, FcWeightFromOpenTypeDouble(weight));
    FcPatternAddInteger(pattern.get(), FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    return pattern;
}

// Characters that need no glyph of their own: controls, spaces HarfBuzz can substitute, joiners,
// variation selectors and tags.
bool needsNoGlyph(char32_t character) {
    auto *functions = hb_unicode_funcs_get_default();
    switch (hb_unicode_general_category(functions, character)) {
        case HB_UNICODE_GENERAL_CATEGORY_CONTROL:
        case HB_UNICODE_GENERAL_CATEGORY_FORMAT:
        case HB_UNICODE_GENERAL_CATEGORY_LINE_SEPARATOR:
        case HB_UNICODE_GENERAL_CATEGORY_PARAGRAPH_SEPARATOR:
        case HB_UNICODE_GENERAL_CATEGORY_SPACE_SEPARATOR:
            return true;
        default:
            return (character >= 0xFE00 && character <= 0xFE0F) ||
                   (character >= 0xE0100 && character <= 0xE01EF) || character == 0x034F;
    }
}
} // namespace

struct Face::Storage {
    FaceDescription description;
    FaceMetrics metrics;
    FT_Face face = nullptr;
    hb_font_t *font = nullptr;
    double unitsPerEm = 1000;
    bool color = false;
    bool opticalSize = false;
    // The face's size and glyph slot, and the glyph cache.
    std::mutex mutex;
    FT_F26Dot6 lastCharSize = 0;
    std::unordered_map<uint64_t, std::shared_ptr<const GlyphBitmap>> glyphs;
    size_t glyphBytes = 0;
    // Lock-free direct-mapped nominal glyph coverage cache: (codepoint << 2) | (covered ? 2 : 1).
    static constexpr size_t coverCacheSize = 1024;
    std::array<std::atomic<uint32_t>, coverCacheSize> coverCache_{};

    Storage() = default;
    Storage(const Storage &) = delete;
    Storage &operator=(const Storage &) = delete;

    ~Storage() {
        if (face) {
            auto &library = immortal<Library>();
            std::lock_guard lock(library.mutex);
            FT_Done_Face(face);
        }
        hb_font_destroy(font);
    }

    bool drawsStrikes() const {
        return color && FT_HAS_FIXED_SIZES(face);
    }

    void readMetrics();
    void setVariations(double opticalSizeValue);
    bool loadOutline(uint32_t index, double pixelSize);
    bool loadStrike(uint32_t index, double pixelSize, double &ratio);
    bool render(uint32_t index, double pixelSize, int phase, GlyphBitmap &result);
};

namespace {
constexpr size_t maximumGlyphBytes = 16 * 1024 * 1024;
// The slant of a synthesized italic: 12 degrees.
constexpr double syntheticSlant = 0.2126;

// How much of each source sample one row or column of a scaled bitmap takes: exact areas when
// shrinking, linear interpolation when enlarging.
struct Weights {
    int first = 0;
    std::vector<float> values;
};

Weights weightsFor(int position, double origin, double ratio, int count) {
    Weights result;
    if (ratio < 1) {
        const double begin = (position - origin) / ratio;
        const double end = (position + 1 - origin) / ratio;
        result.first = std::max(0, static_cast<int>(std::floor(begin)));
        const int last = std::min(count, static_cast<int>(std::ceil(end)));
        for (int index = result.first; index < last; ++index) {
            const double overlap = std::min(end, index + 1.0) - std::max(begin, double(index));
            result.values.push_back(static_cast<float>(std::max(0.0, overlap) * ratio));
        }
    } else {
        const double center = (position + 0.5 - origin) / ratio - 0.5;
        const int lower = static_cast<int>(std::floor(center));
        result.first = std::max(0, lower);
        for (int index = result.first; index <= std::min(count - 1, lower + 1); ++index) {
            result.values.push_back(static_cast<float>(1 - std::abs(index - center)));
        }
    }
    return result;
}

// Scales a color bitmap whose top-left corner lands at (x, y), cut to `clip`.
GlyphBitmap scaledBitmap(const FT_Bitmap &source, double x, double y, double ratio, const int (&clip)[4]) {
    GlyphBitmap result;
    result.color = true;
    const int sourceWidth = static_cast<int>(source.width);
    const int sourceHeight = static_cast<int>(source.rows);
    const double margin = ratio < 1 ? 0 : 0.5 * ratio;
    result.left = std::max(clip[0], static_cast<int>(std::floor(x - margin)));
    result.top = std::max(clip[1], static_cast<int>(std::floor(y - margin)));
    const int right =
        std::min(clip[0] + clip[2], static_cast<int>(std::ceil(x + sourceWidth * ratio + margin)));
    const int bottom =
        std::min(clip[1] + clip[3], static_cast<int>(std::ceil(y + sourceHeight * ratio + margin)));
    if (right <= result.left || bottom <= result.top || sourceWidth == 0 || sourceHeight == 0) {
        return result;
    }
    result.width = right - result.left;
    result.height = bottom - result.top;
    result.pixels.resize(size_t(result.width) * size_t(result.height) * 4);
    std::vector<Weights> columns;
    columns.reserve(size_t(result.width));
    for (int column = 0; column < result.width; ++column) {
        columns.push_back(weightsFor(result.left + column, x, ratio, sourceWidth));
    }
    // Every row is resampled from whole source rows, so a cut bitmap has the uncut one's pixels.
    std::map<int, std::vector<float>> rows;
    for (int row = 0; row < result.height; ++row) {
        const Weights vertical = weightsFor(result.top + row, y, ratio, sourceHeight);
        rows.erase(rows.begin(), rows.lower_bound(vertical.first));
        std::vector<float> sums(size_t(result.width) * 4);
        for (size_t index = 0; index < vertical.values.size(); ++index) {
            const int sourceRow = vertical.first + static_cast<int>(index);
            auto [found, inserted] = rows.try_emplace(sourceRow);
            auto &line = found->second;
            if (inserted) {
                line.resize(size_t(result.width) * 4);
                const uint8_t *pixels = source.buffer + ptrdiff_t(sourceRow) * source.pitch;
                for (size_t column = 0; column < columns.size(); ++column) {
                    const Weights &horizontal = columns[column];
                    for (size_t sample = 0; sample < horizontal.values.size(); ++sample) {
                        const uint8_t *pixel = pixels + (size_t(horizontal.first) + sample) * 4;
                        for (size_t channel = 0; channel < 4; ++channel) {
                            line[column * 4 + channel] += horizontal.values[sample] * pixel[channel];
                        }
                    }
                }
            }
            for (size_t value = 0; value < sums.size(); ++value) {
                sums[value] += vertical.values[index] * line[value];
            }
        }
        uint8_t *target = result.pixels.data() + size_t(row) * size_t(result.width) * 4;
        for (size_t column = 0; column < columns.size(); ++column) {
            const auto alpha = static_cast<uint8_t>(std::clamp(sums[column * 4 + 3] + 0.5f, 0.0f, 255.0f));
            for (size_t channel = 0; channel < 3; ++channel) {
                const float value = std::clamp(sums[column * 4 + channel] + 0.5f, 0.0f, 255.0f);
                target[column * 4 + channel] = std::min(alpha, static_cast<uint8_t>(value));
            }
            target[column * 4 + 3] = alpha;
        }
    }
    return result;
}

FT_F26Dot6 fixedSize(double pixelSize) {
    return std::max<FT_F26Dot6>(1, std::lround(pixelSize * 64));
}
} // namespace

void Face::Storage::readMetrics() {
    hb_position_t value = 0;
    const auto metric = [&](hb_ot_metrics_tag_t tag) {
        hb_ot_metrics_get_position_with_fallback(font, tag, &value);
        return value / unitsPerEm;
    };
    metrics.ascent = metric(HB_OT_METRICS_TAG_HORIZONTAL_ASCENDER);
    metrics.descent = -metric(HB_OT_METRICS_TAG_HORIZONTAL_DESCENDER);
    metrics.lineGap = std::max(0.0, metric(HB_OT_METRICS_TAG_HORIZONTAL_LINE_GAP));
    metrics.capHeight = metric(HB_OT_METRICS_TAG_CAP_HEIGHT);
    metrics.xHeight = metric(HB_OT_METRICS_TAG_X_HEIGHT);
    // A variable face's box describes its default instance; bold instances reach a little farther.
    metrics.inkAbove = std::max(metrics.ascent, face->bbox.yMax / unitsPerEm) + 0.25;
    metrics.inkBelow = std::max(metrics.descent, -face->bbox.yMin / unitsPerEm) + 0.25;
}

void Face::Storage::setVariations(double opticalSizeValue) {
    hb_face_t *shaped = hb_font_get_face(font);
    unsigned count = hb_ot_var_get_axis_count(shaped);
    if (count == 0) {
        return;
    }
    std::vector<hb_ot_var_axis_info_t> axes(count);
    hb_ot_var_get_axis_infos(shaped, 0, &count, axes.data());
    std::vector<float> coordinates(count);
    for (unsigned index = 0; index < count; ++index) {
        coordinates[index] = axes[index].default_value;
    }
    // The upper half of a Fontconfig index is a named instance, counted from one.
    if (const int instance = description.index >> 16; instance > 0) {
        unsigned length = count;
        hb_ot_var_named_instance_get_design_coords(
            shaped, static_cast<unsigned>(instance - 1), &length, coordinates.data()
        );
    }
    const auto set = [&](hb_tag_t tag, float value) {
        for (unsigned index = 0; index < count; ++index) {
            if (axes[index].tag == tag) {
                coordinates[index] = std::clamp(value, axes[index].min_value, axes[index].max_value);
                return true;
            }
        }
        return false;
    };
    opticalSize = set(HB_OT_TAG_VAR_AXIS_OPTICAL_SIZE, static_cast<float>(opticalSizeValue));
    const std::string &settings = description.variations;
    for (size_t start = 0; start < settings.size();) {
        const size_t end = std::min(settings.find(',', start), settings.size());
        hb_variation_t variation;
        if (hb_variation_from_string(settings.data() + start, static_cast<int>(end - start), &variation)) {
            set(variation.tag, variation.value);
        }
        start = end + 1;
    }
    hb_font_set_var_coords_design(font, coordinates.data(), count);
    std::vector<FT_Fixed> fixed(count);
    for (unsigned index = 0; index < count; ++index) {
        fixed[index] = std::lround(double(coordinates[index]) * 65536);
    }
    FT_Set_Var_Design_Coordinates(face, count, fixed.data());
}

// Loads an outline into the glyph slot. Outlines keep their designed shapes and are fitted only
// vertically, so stems and advances stay where HarfBuzz placed them at every scale.
bool Face::Storage::loadOutline(uint32_t index, double pixelSize) {
    if (!FT_IS_SCALABLE(face) || pixelSize > 32000) {
        return false;
    }
    const FT_F26Dot6 charSize = fixedSize(pixelSize);
    if (charSize != lastCharSize) {
        if (FT_Set_Char_Size(face, 0, charSize, 72, 72) != 0) {
            lastCharSize = 0;
            return false;
        }
        lastCharSize = charSize;
    }
    const bool fits = !description.synthesizesItalic && pixelSize <= 48;
    const FT_Int32 flags = FT_LOAD_NO_BITMAP | (fits ? FT_LOAD_TARGET_LIGHT : FT_LOAD_NO_HINTING);
    if (FT_Load_Glyph(face, index, flags) != 0 || face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) {
        return false;
    }
    if (description.synthesizesItalic) {
        const FT_Matrix slant{0x10000, std::lround(syntheticSlant * 0x10000), 0, 0x10000};
        FT_Outline_Transform(&face->glyph->outline, &slant);
    }
    return true;
}

// Loads the color strike nearest above a size into the glyph slot.
bool Face::Storage::loadStrike(uint32_t index, double pixelSize, double &ratio) {
    int best = -1;
    for (int strike = 0; strike < face->num_fixed_sizes; ++strike) {
        const auto size = face->available_sizes[strike].y_ppem;
        const auto chosen = best < 0 ? 0 : face->available_sizes[best].y_ppem;
        const FT_Pos wanted = fixedSize(pixelSize);
        if (best < 0 || (chosen < wanted ? size > chosen : size >= wanted && size < chosen)) {
            best = strike;
        }
    }
    lastCharSize = 0;
    if (best < 0 || face->available_sizes[best].y_ppem <= 0 || FT_Select_Size(face, best) != 0 ||
        FT_Load_Glyph(face, index, FT_LOAD_COLOR) != 0 || face->glyph->format != FT_GLYPH_FORMAT_BITMAP ||
        face->glyph->bitmap.pixel_mode != FT_PIXEL_MODE_BGRA) {
        return false;
    }
    ratio = pixelSize * 64 / double(face->available_sizes[best].y_ppem);
    return true;
}

bool Face::Storage::render(uint32_t index, double pixelSize, int phase, GlyphBitmap &result) {
    double ratio = 1;
    if (drawsStrikes() && loadStrike(index, pixelSize, ratio)) {
        const auto *slot = face->glyph;
        constexpr int everything[4] = {-(1 << 20), -(1 << 20), 1 << 21, 1 << 21};
        result = scaledBitmap(
            slot->bitmap, slot->bitmap_left * ratio, -slot->bitmap_top * ratio, ratio, everything
        );
        return true;
    }
    if (!loadOutline(index, pixelSize)) {
        return false;
    }
    FT_GlyphSlot slot = face->glyph;
    if (color) {
        // Layered color outlines are composed by FreeType from the glyph itself.
        if (FT_Load_Glyph(face, index, FT_LOAD_COLOR | FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING) != 0) {
            return false;
        }
    } else if (phase != 0) {
        FT_Outline_Translate(&slot->outline, phase * 16, 0);
    }
    if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) {
        return false;
    }
    const FT_Bitmap &bitmap = slot->bitmap;
    result.left = slot->bitmap_left;
    result.top = -slot->bitmap_top;
    result.width = static_cast<int>(bitmap.width);
    result.height = static_cast<int>(bitmap.rows);
    result.color = bitmap.pixel_mode == FT_PIXEL_MODE_BGRA;
    const size_t rowBytes = size_t(bitmap.width) * (result.color ? 4 : 1);
    result.pixels.resize(rowBytes * bitmap.rows);
    for (unsigned row = 0; row < bitmap.rows; ++row) {
        const uint8_t *source = bitmap.buffer + ptrdiff_t(row) * bitmap.pitch;
        std::copy(source, source + rowBytes, result.pixels.data() + row * rowBytes);
    }
    return true;
}

Face::Face(std::unique_ptr<Storage> storage) : storage_(std::move(storage)) {}

Face::~Face() = default;

std::shared_ptr<const Face> Face::open(const FaceDescription &description, double opticalSize) {
    if (description.path.empty()) {
        return nullptr;
    }
    auto storage = std::make_unique<Storage>();
    storage->description = description;
    // One mapping of the file serves both libraries.
    hb_blob_t *blob = hb_blob_create_from_file_or_fail(description.path.c_str());
    if (!blob) {
        return nullptr;
    }
    unsigned length = 0;
    const char *data = hb_blob_get_data(blob, &length);
    auto &library = immortal<Library>();
    {
        std::lock_guard lock(library.mutex);
        if (!library.library || FT_New_Memory_Face(
                                    library.library,
                                    reinterpret_cast<const FT_Byte *>(data),
                                    static_cast<FT_Long>(length),
                                    description.index,
                                    &storage->face
                                ) != 0) {
            storage->face = nullptr;
        }
    }
    hb_face_t *shaped = hb_face_create(blob, static_cast<unsigned>(description.index & 0xFFFF));
    // The HarfBuzz face keeps the mapping, and the storage closes the FreeType face before it.
    hb_blob_destroy(blob);
    const unsigned glyphCount = hb_face_get_glyph_count(shaped);
    storage->unitsPerEm = hb_face_get_upem(shaped);
    storage->font = hb_font_create(shaped);
    hb_face_destroy(shaped);
    if (!storage->face || glyphCount == 0 || !(storage->unitsPerEm > 0)) {
        return nullptr;
    }
    const auto scale = static_cast<int>(storage->unitsPerEm);
    hb_font_set_scale(storage->font, scale, scale);
    storage->color = FT_HAS_COLOR(storage->face);
    storage->setVariations(opticalSize);
    if (description.synthesizesItalic) {
        hb_font_set_synthetic_slant(storage->font, static_cast<float>(syntheticSlant));
    }
    hb_font_make_immutable(storage->font);
    storage->readMetrics();
    return std::shared_ptr<const Face>(new Face(std::move(storage)));
}

const FaceDescription &Face::description() const {
    return storage_->description;
}

const FaceMetrics &Face::metrics() const {
    return storage_->metrics;
}

hb_font_t *Face::shaper() const {
    return storage_->font;
}

double Face::unitsPerEm() const {
    return storage_->unitsPerEm;
}

bool Face::hasColorGlyphs() const {
    return storage_->color;
}

bool Face::hasOpticalSizeAxis() const {
    return storage_->opticalSize;
}

bool Face::covers(char32_t character) const {
    const uint32_t code = static_cast<uint32_t>(character);
    if (code <= 0x10FFFFu) {
        const size_t slot = (code ^ (code >> 9)) & (Storage::coverCacheSize - 1);
        const uint32_t entry = storage_->coverCache_[slot].load(std::memory_order_relaxed);
        if ((entry & 3u) != 0 && (entry >> 2) == code) {
            return (entry & 2u) != 0;
        }
        hb_codepoint_t glyph = 0;
        const bool covered = hb_font_get_nominal_glyph(storage_->font, character, &glyph) && glyph != 0;
        storage_->coverCache_[slot].store((code << 2) | (covered ? 2u : 1u), std::memory_order_relaxed);
        return covered;
    }
    hb_codepoint_t glyph = 0;
    return hb_font_get_nominal_glyph(storage_->font, character, &glyph) && glyph != 0;
}

std::shared_ptr<const GlyphBitmap> Face::glyph(uint32_t index, double pixelSize, int phase) const {
    if (!(pixelSize > 0) || pixelSize > maximumCachedPixelSize) {
        return nullptr;
    }
    // Glyph indices have at most 24 bits, the size 15 and the phase 2.
    const uint64_t key =
        (uint64_t(index) << 24) | (uint64_t(fixedSize(pixelSize)) << 2) | uint64_t(phase & 3);
    std::lock_guard lock(storage_->mutex);
    if (const auto found = storage_->glyphs.find(key); found != storage_->glyphs.end()) {
        return found->second;
    }
    auto bitmap = std::make_shared<GlyphBitmap>();
    std::shared_ptr<const GlyphBitmap> result;
    if (storage_->render(index, pixelSize, phase & 3, *bitmap)) {
        result = std::move(bitmap);
    }
    const size_t bytes = (result ? result->pixels.size() : 0) + 128;
    if (storage_->glyphBytes + bytes > maximumGlyphBytes) {
        storage_->glyphs.clear();
        storage_->glyphBytes = 0;
    }
    storage_->glyphBytes += bytes;
    storage_->glyphs.emplace(key, result);
    return result;
}

void Face::drawCachedGlyphs(
    std::span<const GlyphDrawItem> items, double pixelSize, GlyphDrawCallback callback, void *context
) const {
    if (items.empty() || !(pixelSize > 0) || pixelSize > maximumCachedPixelSize) {
        return;
    }
    const uint64_t sizeBits = uint64_t(fixedSize(pixelSize)) << 2;
    std::lock_guard lock(storage_->mutex);
    for (const auto &item : items) {
        const uint64_t key = (uint64_t(item.index) << 24) | sizeBits | uint64_t(item.phase & 3);
        const GlyphBitmap *bitmapPtr = nullptr;
        if (const auto found = storage_->glyphs.find(key); found != storage_->glyphs.end()) {
            bitmapPtr = found->second.get();
        } else {
            auto bitmap = std::make_shared<GlyphBitmap>();
            std::shared_ptr<const GlyphBitmap> result;
            if (storage_->render(item.index, pixelSize, item.phase & 3, *bitmap)) {
                result = std::move(bitmap);
            }
            const size_t bytes = (result ? result->pixels.size() : 0) + 128;
            if (storage_->glyphBytes + bytes > maximumGlyphBytes) {
                storage_->glyphs.clear();
                storage_->glyphBytes = 0;
            }
            storage_->glyphBytes += bytes;
            bitmapPtr = result.get();
            storage_->glyphs.emplace(key, std::move(result));
        }
        if (bitmapPtr && !bitmapPtr->pixels.empty()) {
            callback(*bitmapPtr, item, context);
        }
    }
}

std::optional<GlyphBitmap>
Face::glyphInClip(uint32_t index, double pixelSize, double x, double y, const int (&clip)[4]) const {
    std::lock_guard lock(storage_->mutex);
    double ratio = 1;
    if (storage_->drawsStrikes() && storage_->loadStrike(index, pixelSize, ratio)) {
        const auto *slot = storage_->face->glyph;
        return scaledBitmap(
            slot->bitmap,
            std::floor(x + 0.5) + slot->bitmap_left * ratio,
            std::floor(y + 0.5) - slot->bitmap_top * ratio,
            ratio,
            clip
        );
    }
    if (!storage_->loadOutline(index, pixelSize)) {
        return std::nullopt;
    }
    FT_Outline &outline = storage_->face->glyph->outline;
    FT_Outline_Translate(&outline, std::lround(x * 64), -std::lround(y * 64));
    FT_BBox box;
    FT_Outline_Get_CBox(&outline, &box);
    GlyphBitmap result;
    const auto bounded = [](FT_Pos value, int low, int high) {
        return static_cast<int>(std::clamp<FT_Pos>(value, low, high));
    };
    result.left = bounded(box.xMin >> 6, clip[0], clip[0] + clip[2]);
    result.top = bounded((-box.yMax) >> 6, clip[1], clip[1] + clip[3]);
    result.width = bounded((box.xMax + 63) >> 6, clip[0], clip[0] + clip[2]) - result.left;
    result.height = bounded((-box.yMin + 63) >> 6, clip[1], clip[1] + clip[3]) - result.top;
    if (result.width <= 0 || result.height <= 0) {
        return GlyphBitmap{};
    }
    result.pixels.resize(size_t(result.width) * size_t(result.height));
    FT_Outline_Translate(&outline, -FT_Pos(result.left) * 64, FT_Pos(result.top + result.height) * 64);
    FT_Bitmap bitmap{};
    bitmap.width = static_cast<unsigned>(result.width);
    bitmap.rows = static_cast<unsigned>(result.height);
    bitmap.pitch = result.width;
    bitmap.buffer = result.pixels.data();
    bitmap.num_grays = 256;
    bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;
    if (FT_Outline_Get_Bitmap(immortal<Library>().library, &outline, &bitmap) != 0) {
        return std::nullopt;
    }
    return result;
}

namespace {
// Every face opened so far.
struct FaceCache {
    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<const Face>> faces;
};

std::shared_ptr<const Face> cachedFace(const FaceDescription &description, double pointSize) {
    const std::string key = description.path + '\n' + std::to_string(description.index) + '\n' +
                            description.variations + (description.synthesizesItalic ? "\nslanted" : "\n");
    auto &cache = immortal<FaceCache>();
    std::lock_guard lock(cache.mutex);
    auto found = cache.faces.find(key);
    if (found == cache.faces.end()) {
        found = cache.faces.emplace(key, Face::open(description, pointSize)).first;
    }
    if (!found->second || !found->second->hasOpticalSizeAxis()) {
        return found->second;
    }
    // Faces with an optical size axis have one instance per size, to half a point.
    const double size = std::round(pointSize * 2) / 2;
    const std::string sized = key + '\n' + std::to_string(size);
    found = cache.faces.find(sized);
    if (found == cache.faces.end()) {
        found = cache.faces.emplace(sized, Face::open(description, size)).first;
    }
    return found->second;
}

// The installed fonts in Fontconfig's order of preference for a style and the user's language,
// without those that add no characters.
class FallbackList {
    public:
    struct Candidate {
        FcPattern *pattern = nullptr;
        FcCharSet *characters = nullptr;
        bool color = false;
        std::optional<FaceDescription> description;
    };

    FallbackList(bool monospaced, int weight, bool italic) {
        static const std::string systemFamilies[] = {
            "Pretendard", "Pretendard Variable", "system-ui", "sans-serif"
        };
        static const std::string monospacedFamilies[] = {"monospace"};
        pattern_ = makePattern(
            monospaced ? std::span<const std::string>(monospacedFamilies)
                       : std::span<const std::string>(systemFamilies),
            weight,
            italic
        );
        FcConfigSubstitute(nullptr, pattern_.get(), FcMatchPattern);
        FcDefaultSubstitute(pattern_.get());
        FcResult result = FcResultMatch;
        sorted_.reset(FcFontSort(nullptr, pattern_.get(), FcTrue, nullptr, &result));
        if (!sorted_) {
            return;
        }
        for (int index = 0; index < sorted_->nfont; ++index) {
            Candidate candidate;
            candidate.pattern = sorted_->fonts[index];
            const std::string format = patternString(candidate.pattern, FC_FONTFORMAT);
            if ((format == "TrueType" || format == "CFF") &&
                FcPatternGetCharSet(candidate.pattern, FC_CHARSET, 0, &candidate.characters) ==
                    FcResultMatch) {
                candidate.color = patternBool(candidate.pattern, FC_COLOR);
                candidates_.push_back(std::move(candidate));
            }
        }
    }

    size_t size() const {
        return candidates_.size();
    }

    bool isColor(size_t index) const {
        return candidates_[index].color;
    }

    bool covers(size_t index, std::span<const char32_t> characters) const {
        return std::ranges::all_of(characters, [&](char32_t character) {
            return FcCharSetHasChar(candidates_[index].characters, character) == FcTrue;
        });
    }

    FaceDescription description(size_t index) {
        std::lock_guard lock(mutex_);
        auto &candidate = candidates_[index];
        if (!candidate.description) {
            candidate.description = describe(pattern_.get(), candidate.pattern);
        }
        return *candidate.description;
    }

    private:
    std::mutex mutex_;
    Pattern pattern_;
    FontSet sorted_;
    std::vector<Candidate> candidates_;
};

std::shared_ptr<FallbackList> fallbackList(bool monospaced, int weight, bool italic) {
    struct Cache {
        std::mutex mutex;
        std::map<std::tuple<bool, int, bool>, std::shared_ptr<FallbackList>> lists;
    };
    auto &cache = immortal<Cache>();
    std::lock_guard lock(cache.mutex);
    auto &list = cache.lists[{monospaced, weight, italic}];
    if (!list) {
        list = std::make_shared<FallbackList>(monospaced, weight, italic);
    }
    return list;
}

class ResolvedFaceSet final : public FaceSet {
    public:
    ResolvedFaceSet(
        std::shared_ptr<const Face> primary,
        std::shared_ptr<FallbackList> fallbacks,
        bool monospaced,
        int weight,
        bool italic,
        double size
    )
        : primary_(std::move(primary)), fallbacks_(std::move(fallbacks)), monospaced_(monospaced),
          weight_(weight), italic_(italic), pointSize_(size) {}

    const std::shared_ptr<const Face> &primary() const override {
        return primary_;
    }

    std::shared_ptr<const Face>
    faceFor(std::span<const char32_t> cluster, bool prefersColor) const override {
        if (cluster.size() == 1 && !prefersColor && primary_->covers(cluster[0])) {
            return primary_;
        }
        // The characters as written, and composed as HarfBuzz composes them for faces without marks
        // or conjoining jamo.
        std::u32string written;
        std::u32string composed;
        auto *functions = hb_unicode_funcs_get_default();
        for (const char32_t character : cluster) {
            if (needsNoGlyph(character)) {
                continue;
            }
            written.push_back(character);
            hb_codepoint_t joined = 0;
            if (!composed.empty() && hb_unicode_compose(functions, composed.back(), character, &joined)) {
                composed.back() = joined;
            } else {
                composed.push_back(character);
            }
        }
        if (written.empty()) {
            return primary_;
        }
        const auto primaryCovers = [&](const std::u32string &characters) {
            return std::ranges::all_of(characters, [&](char32_t character) {
                return primary_->covers(character);
            });
        };
        if (!prefersColor && (primaryCovers(written) || primaryCovers(composed))) {
            return primary_;
        }
        const std::u32string key = (prefersColor ? U'c' : U't') + written;
        std::lock_guard lock(mutex_);
        if (const auto found = chosen_.find(key); found != chosen_.end()) {
            return found->second;
        }
        if (!fallbacks_) {
            fallbacks_ = fallbackList(monospaced_, weight_, italic_);
        }
        auto face = search(written, composed, prefersColor);
        if (!face && prefersColor && (primaryCovers(written) || primaryCovers(composed))) {
            face = primary_;
        }
        if (!face) {
            face = search(written, composed, !prefersColor);
        }
        if (!face && written.size() > 1) {
            // No face has the whole sequence: the one with its base character shows most of it.
            const std::u32string base(1, written.front());
            face = primaryCovers(base) ? primary_ : search(base, base, prefersColor);
            face = face ? face : search(base, base, !prefersColor);
        }
        if (chosen_.size() >= 4096) {
            chosen_.clear();
        }
        return chosen_[key] = face ? face : primary_;
    }

    private:
    std::shared_ptr<const Face>
    search(const std::u32string &written, const std::u32string &composed, bool color) const {
        for (size_t index = 0; index < fallbacks_->size(); ++index) {
            if (fallbacks_->isColor(index) != color ||
                !(fallbacks_->covers(index, written) || fallbacks_->covers(index, composed))) {
                continue;
            }
            if (auto face = cachedFace(fallbacks_->description(index), pointSize_)) {
                return face;
            }
        }
        return nullptr;
    }

    std::shared_ptr<const Face> primary_;
    mutable std::shared_ptr<FallbackList> fallbacks_;
    bool monospaced_ = false;
    int weight_ = 400;
    bool italic_ = false;
    double pointSize_;
    mutable std::mutex mutex_;
    mutable std::unordered_map<std::u32string, std::shared_ptr<const Face>> chosen_;
};

// The installed fonts whose property has exactly this value.
FontSet fontsWith(const char *object, const std::string &value) {
    const Pattern pattern(FcPatternCreate());
    FcPatternAddString(pattern.get(), object, fcString(value));
    const ObjectSet objects(FcObjectSetBuild(
        FC_FAMILY,
        FC_FAMILYLANG,
        FC_POSTSCRIPT_NAME,
        FC_FILE,
        FC_INDEX,
        FC_WEIGHT,
        FC_SLANT,
        FC_FONTFORMAT,
        FC_VARIABLE,
        nullptr
    ));
    return FontSet(FcFontList(nullptr, pattern.get(), objects.get()));
}

bool isInstalled(const std::string &family) {
    const FontSet fonts = fontsWith(FC_FAMILY, family);
    return fonts && fonts->nfont > 0;
}

const FcPattern *exactFace(const FontSet &fonts, const std::string &postScriptName) {
    for (int index = 0; fonts && index < fonts->nfont; ++index) {
        const FcPattern *font = fonts->fonts[index];
        const std::string format = patternString(font, FC_FONTFORMAT);
        if (patternString(font, FC_POSTSCRIPT_NAME) == postScriptName && !patternBool(font, FC_VARIABLE) &&
            (format == "TrueType" || format == "CFF")) {
            return font;
        }
    }
    return nullptr;
}

std::optional<FaceDescription> namedDescription(const FaceRequest &request) {
    if (!request.postScriptName.empty()) {
        const FontSet fonts = fontsWith(FC_POSTSCRIPT_NAME, request.postScriptName);
        if (const FcPattern *font = exactFace(fonts, request.postScriptName)) {
            FaceDescription description;
            description.path = patternString(font, FC_FILE);
            description.index = patternInteger(font, FC_INDEX, 0);
            description.weight = request.weight;
            description.italic = request.italic;
            description.family = request.family;
            description.postScriptName = request.postScriptName;
            return description;
        }
        return std::nullopt;
    }
    // Aliases are not substituted: the family is known to be installed.
    const std::string families[] = {request.standIn.empty() ? request.family : request.standIn};
    const Pattern pattern = makePattern(families, request.weight, request.italic);
    FcDefaultSubstitute(pattern.get());
    FcResult result = FcResultMatch;
    const Pattern font(FcFontMatch(nullptr, pattern.get(), &result));
    if (!font || !patternHasFamily(font.get(), families[0])) {
        return std::nullopt;
    }
    return describe(pattern.get(), font.get());
}

std::optional<FaceDescription> systemMatchDescription(bool monospaced, int weight, bool italic) {
    static const std::string systemFamilies[] = {
        "Pretendard", "Pretendard Variable", "system-ui", "sans-serif"
    };
    static const std::string monospacedFamilies[] = {"monospace"};
    const Pattern pattern = makePattern(
        monospaced ? std::span<const std::string>(monospacedFamilies)
                   : std::span<const std::string>(systemFamilies),
        weight,
        italic
    );
    FcConfigSubstitute(nullptr, pattern.get(), FcMatchPattern);
    FcDefaultSubstitute(pattern.get());
    FcResult result = FcResultMatch;
    const Pattern matched(FcFontMatch(nullptr, pattern.get(), &result));
    if (!matched) {
        return std::nullopt;
    }
    const std::string format = patternString(matched.get(), FC_FONTFORMAT);
    if ((format != "TrueType" && format != "CFF") || patternBool(matched.get(), FC_COLOR)) {
        return std::nullopt;
    }
    FaceDescription description;
    description.path = patternString(matched.get(), FC_FILE);
    description.index = patternInteger(matched.get(), FC_INDEX, 0);
    description.weight = patternWeight(matched.get());
    // FcFontMatch runs FcFontRenderPrepare, which adds a shear FC_MATRIX when synthesizing oblique
    // from an upright face. Detect that so we synthesize italic identically to FcFontSort.
    FcMatrix *matrix = nullptr;
    const bool synthesizedOblique =
        FcPatternGetMatrix(matched.get(), FC_MATRIX, 0, &matrix) == FcResultMatch && matrix && matrix->xy != 0.0;
    description.italic =
        !synthesizedOblique && patternInteger(matched.get(), FC_SLANT, FC_SLANT_ROMAN) != FC_SLANT_ROMAN;
    description.family = patternFamily(matched.get());
    description.postScriptName = patternString(matched.get(), FC_POSTSCRIPT_NAME);
    description.variations = patternString(matched.get(), FC_FONT_VARIATIONS);
    description.synthesizesItalic = italic && !description.italic;
    return description;
}

std::shared_ptr<const FaceSet> resolve(const FaceRequest &request, double pointSize) {
    const bool monospaced = request.kind == FamilyKind::Monospaced;
    std::shared_ptr<const Face> primary;
    std::shared_ptr<FallbackList> fallbacks;
    if (request.kind == FamilyKind::Named) {
        if (const auto description = namedDescription(request)) {
            primary = cachedFace(*description, pointSize);
        }
    } else if (const auto description = systemMatchDescription(monospaced, request.weight, request.italic)) {
        primary = cachedFace(*description, pointSize);
    }
    if (!primary) {
        fallbacks = fallbackList(monospaced, request.weight, request.italic);
        for (size_t index = 0; !primary && index < fallbacks->size(); ++index) {
            if (fallbacks->isColor(index)) {
                continue;
            }
            auto description = fallbacks->description(index);
            description.synthesizesItalic = request.italic && !description.italic;
            primary = cachedFace(description, pointSize);
        }
    }
    return primary ? std::make_shared<ResolvedFaceSet>(
                         std::move(primary),
                         std::move(fallbacks),
                         monospaced,
                         request.weight,
                         request.italic,
                         pointSize
                     )
                   : nullptr;
}

struct StandardFace {
    std::string_view prefix;
    std::string_view family;
    std::span<const std::string_view> standIns;
};

// The families every PostScript printer has, which documents and other platforms name without
// embedding them, with the installed families that share their metrics.
std::optional<FaceRequest> standardFace(std::string_view name) {
    static constexpr std::string_view sans[] = {
        "Liberation Sans", "Arimo", "Nimbus Sans", "TeX Gyre Heros", "FreeSans"
    };
    static constexpr std::string_view serif[] = {
        "Liberation Serif", "Tinos", "Nimbus Roman", "TeX Gyre Termes", "FreeSerif"
    };
    static constexpr std::string_view mono[] = {
        "Liberation Mono", "Cousine", "Nimbus Mono PS", "TeX Gyre Cursor", "FreeMono"
    };
    static constexpr StandardFace faces[] = {
        {"Helvetica", "Helvetica", sans},
        {"Arial", "Arial", sans},
        {"TimesNewRomanPS", "Times New Roman", serif},
        {"Times", "Times", serif},
        {"CourierNewPS", "Courier New", mono},
        {"Courier", "Courier", mono},
    };
    struct Style {
        std::string_view suffix;
        int weight;
        bool italic;
    };
    static constexpr Style styles[] = {
        {"", 400, false},
        {"-Roman", 400, false},
        {"-Bold", 700, false},
        {"-Italic", 400, true},
        {"-Oblique", 400, true},
        {"-BoldItalic", 700, true},
        {"-BoldOblique", 700, true},
    };
    for (const auto &face : faces) {
        if (!name.starts_with(face.prefix)) {
            continue;
        }
        auto suffix = name.substr(face.prefix.size());
        if (suffix.ends_with("MT")) {
            suffix.remove_suffix(2);
        }
        for (const auto &style : styles) {
            if (suffix != style.suffix) {
                continue;
            }
            for (const auto standIn : face.standIns) {
                if (isInstalled(std::string(standIn))) {
                    FaceRequest request;
                    request.kind = FamilyKind::Named;
                    request.family = face.family;
                    request.standIn = standIn;
                    request.weight = style.weight;
                    request.italic = style.italic;
                    return request;
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<FaceRequest> lookUp(const std::string &name) {
    if (name == "system-ui" || name == "sans-serif") {
        return FaceRequest{};
    }
    if (name == "monospace" || name == "ui-monospace") {
        FaceRequest request;
        request.kind = FamilyKind::Monospaced;
        return request;
    }
    const FontSet fonts = fontsWith(FC_POSTSCRIPT_NAME, name);
    if (const FcPattern *font = exactFace(fonts, name)) {
        FaceRequest request;
        request.kind = FamilyKind::Named;
        request.family = patternFamily(font);
        request.postScriptName = name;
        request.weight = patternWeight(font);
        request.italic = patternInteger(font, FC_SLANT, FC_SLANT_ROMAN) != FC_SLANT_ROMAN;
        return request;
    }
    return standardFace(name);
}
struct FaceSetKey {
    FamilyKind kind = FamilyKind::System;
    int weight = 400;
    bool italic = false;
    double opticalSize = 0;
    std::string family;
    std::string standIn;
    std::string postScriptName;

    bool operator==(const FaceSetKey &) const = default;
};

struct FaceSetKeyHash {
    size_t operator()(const FaceSetKey &key) const noexcept {
        size_t h = std::hash<int>{}(static_cast<int>(key.kind));
        h ^= std::hash<int>{}(key.weight) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<bool>{}(key.italic) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<uint64_t>{}(std::bit_cast<uint64_t>(key.opticalSize)) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<std::string>{}(key.family) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<std::string>{}(key.standIn) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<std::string>{}(key.postScriptName) + 0x9e3779b9u + (h << 6) + (h >> 2);
        return h;
    }
};
} // namespace

std::shared_ptr<const FaceSet> faceSet(const FaceRequest &request, double pointSize) {
    struct Cache {
        std::mutex mutex;
        // Faces with an optical size axis are kept per size, the others once at size zero.
        std::unordered_map<FaceSetKey, std::shared_ptr<const FaceSet>, FaceSetKeyHash> sets;
    };
    auto &cache = immortal<Cache>();
    FaceSetKey key{
        request.kind, request.weight, request.italic, 0.0, request.family, request.standIn, request.postScriptName
    };
    const double opticalSize = std::round(pointSize * 2) / 2;
    {
        std::lock_guard lock(cache.mutex);
        if (const auto found = cache.sets.find(key); found != cache.sets.end()) {
            return found->second;
        }
        key.opticalSize = opticalSize;
        if (const auto found = cache.sets.find(key); found != cache.sets.end()) {
            return found->second;
        }
    }
    auto faces = resolve(request, pointSize);
    if (faces) {
        key.opticalSize = faces->primary()->hasOpticalSizeAxis() ? opticalSize : 0.0;
        std::lock_guard lock(cache.mutex);
        auto [it, inserted] = cache.sets.emplace(std::move(key), std::move(faces));
        return it->second;
    }
    return faces;
}

std::optional<FaceRequest> requestForPostScriptName(std::string_view name) {
    struct Cache {
        std::mutex mutex;
        std::unordered_map<std::string, std::optional<FaceRequest>> requests;
    };
    if (name.empty() || name.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }
    auto &cache = immortal<Cache>();
    std::lock_guard lock(cache.mutex);
    std::string key(name);
    if (const auto found = cache.requests.find(key); found != cache.requests.end()) {
        return found->second;
    }
    auto request = lookUp(key);
    if (cache.requests.size() >= 1024) {
        cache.requests.clear();
    }
    cache.requests.emplace(std::move(key), request);
    return request;
}

bool hasItalicFace(const FaceRequest &request) {
    struct Cache {
        std::mutex mutex;
        std::unordered_map<std::string, bool> results;
    };
    const std::string key =
        request.family + '\n' + request.standIn + '\n' + std::to_string(request.weight);
    auto &cache = immortal<Cache>();
    {
        std::lock_guard lock(cache.mutex);
        if (const auto found = cache.results.find(key); found != cache.results.end()) {
            return found->second;
        }
    }
    auto italic = request;
    italic.italic = true;
    italic.postScriptName.clear();
    const auto description = namedDescription(italic);
    const bool result = description && description->italic;
    std::lock_guard lock(cache.mutex);
    if (cache.results.size() >= 512) {
        cache.results.clear();
    }
    cache.results.emplace(key, result);
    return result;
}

const std::string &userLanguage() {
    static const std::string *const language = [] {
        auto *result = new std::string;
        if (FcStrSet *languages = FcGetDefaultLangs()) {
            if (FcStrList *list = FcStrListCreate(languages)) {
                if (const FcChar8 *first = FcStrListNext(list)) {
                    *result = reinterpret_cast<const char *>(first);
                }
                FcStrListDone(list);
            }
            FcStrSetDestroy(languages);
        }
        return result;
    }();
    return *language;
}
} // namespace typeset::detail::freetype
