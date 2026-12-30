//
//  Typeset's Linux backend.
//

#include "Typeset/Platform/Linux/TextShaper.h"
#include "Typeset/Platform/Linux/LinuxFont.h"
#include "Typeset/Platform/Linux/TextAnalysis.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <hb.h>
#include <string>

namespace typeset::detail::freetype {
namespace {
struct BufferDeleter {
    void operator()(hb_buffer_t *buffer) const {
        hb_buffer_destroy(buffer);
    }
};

bool isControl(char16_t character) {
    return character < 0x20 || (character >= 0x7F && character < 0xA0) || character == 0x2028 ||
           character == 0x2029;
}

char32_t characterAt(std::u16string_view text, size_t index, size_t &length) {
    const char32_t unit = text[index];
    if (unit >= 0xD800 && unit < 0xDC00 && index + 1 < text.size()) {
        length = 2;
        return 0x10000 + ((unit - 0xD800) << 10) + (text[index + 1] - 0xDC00);
    }
    length = 1;
    return unit;
}

// Raw HarfBuzz shaping output in font units, independent of point size and kerning.
struct RawGlyph {
    uint32_t codepoint = 0;
    uint32_t clusterOffset = 0;
    int32_t xAdvance = 0;
    int32_t xOffset = 0;
    int32_t yOffset = 0;
    bool unsafeToBreak = false;
};

// Bounded thread-local direct-mapped cache for short shaped runs (exact match including up to 8
// UTF-16 units of HarfBuzz shaping context on each side; HarfBuzz uses at most 5 code points).
struct ShapeCacheEntry {
    const Face *face = nullptr;
    uint32_t script = 0;
    uint8_t flags = 0;
    uint16_t preLength = 0;
    uint16_t runLength = 0;
    std::u16string context;
    std::vector<RawGlyph> glyphs;
};

struct ShapeCache {
    static constexpr size_t sets = 512;
    static constexpr size_t ways = 2;
    static constexpr size_t maxRunLength = 128;
    struct Set {
        std::array<ShapeCacheEntry, ways> entries;
        uint8_t nextVictim = 0;
    };
    std::array<Set, sets> table;

    static size_t setIndex(
        const Face *face,
        uint32_t script,
        uint8_t flags,
        uint16_t preLength,
        uint16_t runLength,
        std::u16string_view context
    ) noexcept {
        size_t h = reinterpret_cast<uintptr_t>(face) * 11400714819323198485ull;
        h ^= (size_t(script) * 2654435761u) ^ (size_t(flags) << 17) ^ (size_t(preLength) << 21) ^
             (size_t(runLength) << 9);
        for (const char16_t ch : context) {
            h = (h ^ ch) * 1099511628211ull;
        }
        return (h ^ (h >> 16)) & (sets - 1);
    }
};

void materializeGlyphs(
    ShapedRun &run,
    std::u16string_view text,
    const TextAttributes &attributes,
    const std::vector<RawGlyph> &raw
) {
    const auto &font = linuxFont(attributes.font);
    const double scale = font.pointSize / run.face->unitsPerEm();
    const size_t count = raw.size();
    run.glyphs.resize(count);
    hb_codepoint_t cachedSpace = 0;
    double cachedTabAdvance = 0;
    bool haveSpace = false;
    for (size_t index = 0; index < count; ++index) {
        const auto &src = raw[index];
        auto &glyph = run.glyphs[index];
        glyph.index = src.codepoint;
        glyph.cluster = static_cast<uint32_t>(run.start + src.clusterOffset);
        glyph.unsafeToBreak = src.unsafeToBreak;
        glyph.advance = src.xAdvance * scale;
        glyph.x = src.xOffset * scale;
        glyph.y = src.yOffset * scale;
        const char16_t character = text[glyph.cluster];
        if (isControl(character)) {
            // Controls show nothing; a tab is as wide as four spaces.
            if (!haveSpace) {
                hb_font_get_nominal_glyph(run.face->shaper(), ' ', &cachedSpace);
                cachedTabAdvance =
                    4 * hb_font_get_glyph_h_advance(run.face->shaper(), cachedSpace) * scale;
                haveSpace = true;
            }
            glyph.index = cachedSpace;
            glyph.advance = character == '\t' ? cachedTabAdvance : 0;
            glyph.x = glyph.y = 0;
        }
        const bool endsCluster = index + 1 == count || raw[index + 1].clusterOffset != src.clusterOffset;
        if (endsCluster && !isControl(character)) {
            glyph.advance += attributes.kern;
        }
    }
}

// Fills a run's glyphs. `isolated` hides the text around the run from the shaper.
void shapeRun(ShapedRun &run, std::u16string_view text, const TextAttributes &attributes, bool isolated) {
    const size_t runLength = run.end - run.start;
    const auto &font = linuxFont(attributes.font);
    const uint8_t flags = static_cast<uint8_t>(
        (run.isRightToLeft() ? 1 : 0) | (font.tabularFigures ? 2 : 0) | (attributes.kern != 0 ? 4 : 0)
    );

    // Slice up to 8 UTF-16 units of shaping context on each side (HarfBuzz inspects at most 5
    // code points) without splitting a surrogate pair.
    size_t ctxStart = run.start;
    size_t ctxEnd = run.end;
    if (!isolated) {
        ctxStart = run.start > 8 ? run.start - 8 : 0;
        if (ctxStart > 0 && text[ctxStart] >= 0xDC00 && text[ctxStart] <= 0xDFFF) {
            ++ctxStart;
        }
        ctxEnd = std::min(text.size(), run.end + 8);
        if (ctxEnd < text.size() && text[ctxEnd - 1] >= 0xD800 && text[ctxEnd - 1] <= 0xDBFF) {
            --ctxEnd;
        }
    }
    const size_t preLength = run.start - ctxStart;
    const std::u16string_view contextView = text.substr(ctxStart, ctxEnd - ctxStart);

    const bool cacheable = runLength <= ShapeCache::maxRunLength;
    ShapeCacheEntry *slot = nullptr;
    if (cacheable) {
        thread_local ShapeCache cache;
        auto &set = cache.table[ShapeCache::setIndex(
            run.face.get(),
            run.script,
            flags,
            static_cast<uint16_t>(preLength),
            static_cast<uint16_t>(runLength),
            contextView
        )];
        for (size_t way = 0; way < ShapeCache::ways; ++way) {
            auto &entry = set.entries[way];
            if (entry.face == run.face.get() && entry.script == run.script && entry.flags == flags &&
                entry.preLength == preLength && entry.runLength == runLength && entry.context == contextView) {
                set.nextVictim = static_cast<uint8_t>(way ^ 1u);
                materializeGlyphs(run, text, attributes, entry.glyphs);
                return;
            }
        }
        const uint8_t victim = set.nextVictim;
        set.nextVictim = static_cast<uint8_t>(victim ^ 1u);
        slot = &set.entries[victim];
    }

    thread_local const std::unique_ptr<hb_buffer_t, BufferDeleter> owned(hb_buffer_create());
    static const hb_language_t language = hb_language_from_string(userLanguage().c_str(), -1);
    hb_buffer_t *buffer = owned.get();
    hb_buffer_clear_contents(buffer);
    const auto *characters = reinterpret_cast<const uint16_t *>(contextView.data());
    hb_buffer_add_utf16(
        buffer,
        characters,
        static_cast<int>(contextView.size()),
        static_cast<unsigned>(preLength),
        static_cast<int>(runLength)
    );
    hb_buffer_set_direction(buffer, run.isRightToLeft() ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(buffer, static_cast<hb_script_t>(run.script));
    hb_buffer_set_language(buffer, language);
    hb_feature_t features[3];
    unsigned featureCount = 0;
    const auto addFeature = [&](hb_tag_t tag, uint32_t value) {
        features[featureCount++] = {tag, value, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END};
    };
    if (font.tabularFigures) {
        addFeature(HB_TAG('t', 'n', 'u', 'm'), 1);
    }
    if (attributes.kern != 0) {
        // Letters set apart do not join into ligatures.
        addFeature(HB_TAG('l', 'i', 'g', 'a'), 0);
        addFeature(HB_TAG('c', 'l', 'i', 'g'), 0);
    }
    hb_shape(run.face->shaper(), buffer, features, featureCount);

    unsigned count = 0;
    const auto *infos = hb_buffer_get_glyph_infos(buffer, &count);
    const auto *positions = hb_buffer_get_glyph_positions(buffer, &count);

    if (cacheable) {
        slot->face = run.face.get();
        slot->script = run.script;
        slot->flags = flags;
        slot->preLength = static_cast<uint16_t>(preLength);
        slot->runLength = static_cast<uint16_t>(runLength);
        slot->context.assign(contextView.data(), contextView.size());
        slot->glyphs.resize(count);
        for (unsigned index = 0; index < count; ++index) {
            slot->glyphs[index] = RawGlyph{
                infos[index].codepoint,
                static_cast<uint32_t>(infos[index].cluster - preLength),
                positions[index].x_advance,
                positions[index].x_offset,
                positions[index].y_offset,
                (hb_glyph_info_get_glyph_flags(&infos[index]) & HB_GLYPH_FLAG_UNSAFE_TO_BREAK) != 0,
            };
        }
        materializeGlyphs(run, text, attributes, slot->glyphs);
        return;
    }

    const double scale = font.pointSize / run.face->unitsPerEm();
    run.glyphs.resize(count);
    hb_codepoint_t cachedSpace = 0;
    double cachedTabAdvance = 0;
    bool haveSpace = false;
    for (unsigned index = 0; index < count; ++index) {
        auto &glyph = run.glyphs[index];
        glyph.index = infos[index].codepoint;
        glyph.cluster = static_cast<uint32_t>(run.start + (infos[index].cluster - preLength));
        glyph.unsafeToBreak =
            (hb_glyph_info_get_glyph_flags(&infos[index]) & HB_GLYPH_FLAG_UNSAFE_TO_BREAK) != 0;
        glyph.advance = positions[index].x_advance * scale;
        glyph.x = positions[index].x_offset * scale;
        glyph.y = positions[index].y_offset * scale;
        const char16_t character = text[glyph.cluster];
        if (isControl(character)) {
            if (!haveSpace) {
                hb_font_get_nominal_glyph(run.face->shaper(), ' ', &cachedSpace);
                cachedTabAdvance =
                    4 * hb_font_get_glyph_h_advance(run.face->shaper(), cachedSpace) * scale;
                haveSpace = true;
            }
            glyph.index = cachedSpace;
            glyph.advance = character == '\t' ? cachedTabAdvance : 0;
            glyph.x = glyph.y = 0;
        }
        const bool endsCluster = index + 1 == count || infos[index + 1].cluster != infos[index].cluster;
        if (endsCluster && !isControl(character)) {
            glyph.advance += attributes.kern;
        }
    }
}

hb_script_t scriptOf(char32_t character) {
    if (character < 0x80) {
        return ((character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z'))
                   ? HB_SCRIPT_LATIN
                   : HB_SCRIPT_COMMON;
    }
    if (character >= 0xAC00 && character <= 0xD7A3) {
        return HB_SCRIPT_HANGUL;
    }
    static hb_unicode_funcs_t *const unicodeFuncs = hb_unicode_funcs_get_default();
    return hb_unicode_script(unicodeFuncs, character);
}

bool isReal(hb_script_t script) {
    return script != HB_SCRIPT_COMMON && script != HB_SCRIPT_INHERITED && script != HB_SCRIPT_UNKNOWN;
}
} // namespace

void shape(
    std::u16string_view text,
    const std::vector<uint8_t> &flags,
    size_t start,
    size_t end,
    const uint8_t *levels,
    const TextAttributes &attributes,
    size_t attributesIndex,
    std::vector<ShapedRun> &runs
) {
    const auto &font = linuxFont(attributes.font);
    const auto &primary = font.faces->primary();
    const Face *const primaryPtr = primary.get();
    const size_t firstRun = runs.size();
    std::u32string cluster;
    for (size_t index = start; index < end;) {
        // Fast path for a single BMP non-emoji character covered by the primary face.
        const char16_t unit = text[index];
        const size_t singleNext = index + 1;
        if ((singleNext == end || (flags[singleNext] & GraphemeBoundary)) &&
            (unit < 0x203C || (unit >= 0xAC00 && unit <= 0xD7A3))) {
            const char32_t ch = unit;
            const auto script = scriptOf(ch);
            const uint8_t level = levels[index - start];
            const bool primaryHit = primaryPtr->covers(ch);
            std::shared_ptr<const Face> fallbackFace;
            const Face *facePtr = primaryPtr;
            if (!primaryHit) {
                fallbackFace = font.faces->faceFor(std::span<const char32_t>(&ch, 1), false);
                facePtr = fallbackFace.get();
            }
            ShapedRun *current = runs.size() > firstRun ? &runs.back() : nullptr;
            if (current && current->face.get() == facePtr && current->level == level) {
                const auto running = static_cast<hb_script_t>(current->script);
                if (!isReal(script) || script == running || !isReal(running)) {
                    if (isReal(script)) {
                        current->script = script;
                    }
                    current->end = singleNext;
                    index = singleNext;
                    continue;
                }
            }
            ShapedRun run;
            run.face = primaryHit ? primary : std::move(fallbackFace);
            run.start = index;
            run.end = singleNext;
            run.attributes = attributesIndex;
            run.script = script;
            run.level = level;
            runs.push_back(std::move(run));
            index = singleNext;
            continue;
        }

        // General composed character cluster.
        cluster.clear();
        auto script = HB_SCRIPT_COMMON;
        size_t next = index;
        do {
            size_t length = 1;
            const char32_t character = characterAt(text, next, length);
            cluster.push_back(character);
            if (!isReal(script)) {
                script = scriptOf(character);
            }
            next += length;
        } while (next < end && !(flags[next] & GraphemeBoundary));
        next = std::min(next, end);
        const auto face = font.faces->faceFor(cluster, isEmojiPresentation(cluster));
        const uint8_t level = levels[index - start];
        ShapedRun *current = runs.size() > firstRun ? &runs.back() : nullptr;
        if (current && current->face == face && current->level == level) {
            // Characters shared by scripts take the script around them.
            const auto running = static_cast<hb_script_t>(current->script);
            if (!isReal(script) || script == running || !isReal(running)) {
                if (isReal(script)) {
                    current->script = script;
                }
                current->end = next;
                index = next;
                continue;
            }
        }
        ShapedRun run;
        run.face = face;
        run.start = index;
        run.end = next;
        run.attributes = attributesIndex;
        run.script = script;
        run.level = level;
        runs.push_back(std::move(run));
        index = next;
    }
    for (size_t index = firstRun; index < runs.size(); ++index) {
        shapeRun(runs[index], text, attributes, false);
    }
}

bool isSafeToBreak(const ShapedRun &run, size_t offset) {
    if (offset <= run.start || offset >= run.end) {
        return true;
    }
    bool found = false;
    for (const auto &glyph : run.glyphs) {
        if (glyph.cluster == offset) {
            found = true;
            if (glyph.unsafeToBreak) {
                return false;
            }
        }
    }
    return found;
}

ShapedRun cut(
    const ShapedRun &run,
    std::u16string_view text,
    size_t start,
    size_t end,
    const TextAttributes &attributes
) {
    if (start <= run.start && end >= run.end) {
        return run;
    }
    ShapedRun result;
    result.face = run.face;
    result.start = std::max(start, run.start);
    result.end = std::min(end, run.end);
    result.attributes = run.attributes;
    result.script = run.script;
    result.level = run.level;
    if (isSafeToBreak(run, result.start) && isSafeToBreak(run, result.end)) {
        for (const auto &glyph : run.glyphs) {
            if (glyph.cluster >= result.start && glyph.cluster < result.end) {
                result.glyphs.push_back(glyph);
            }
        }
    } else {
        shapeRun(result, text, attributes, true);
    }
    return result;
}
} // namespace typeset::detail::freetype
