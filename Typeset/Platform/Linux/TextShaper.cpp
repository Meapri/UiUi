//
//  Typeset's Linux backend.
//

#include "Typeset/Platform/Linux/TextShaper.h"
#include "Typeset/Platform/Linux/LinuxFont.h"
#include "Typeset/Platform/Linux/TextAnalysis.h"
#include <algorithm>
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

// Fills a run's glyphs. `isolated` hides the text around the run from the shaper.
void shapeRun(ShapedRun &run, std::u16string_view text, const TextAttributes &attributes, bool isolated) {
    thread_local const std::unique_ptr<hb_buffer_t, BufferDeleter> owned(hb_buffer_create());
    static const hb_language_t language = hb_language_from_string(userLanguage().c_str(), -1);
    hb_buffer_t *buffer = owned.get();
    hb_buffer_clear_contents(buffer);
    const auto *characters = reinterpret_cast<const uint16_t *>(text.data());
    const auto length = static_cast<int>(run.end - run.start);
    const size_t base = isolated ? run.start : 0;
    if (isolated) {
        hb_buffer_add_utf16(buffer, characters + run.start, length, 0, length);
    } else {
        hb_buffer_add_utf16(
            buffer, characters, static_cast<int>(text.size()), static_cast<unsigned>(run.start), length
        );
    }
    hb_buffer_set_direction(buffer, run.isRightToLeft() ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(buffer, static_cast<hb_script_t>(run.script));
    hb_buffer_set_language(buffer, language);
    hb_feature_t features[3];
    unsigned featureCount = 0;
    const auto addFeature = [&](hb_tag_t tag, uint32_t value) {
        features[featureCount++] = {tag, value, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END};
    };
    const auto &font = linuxFont(attributes.font);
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
    const double scale = font.pointSize / run.face->unitsPerEm();
    run.glyphs.resize(count);
    for (unsigned index = 0; index < count; ++index) {
        auto &glyph = run.glyphs[index];
        glyph.index = infos[index].codepoint;
        glyph.cluster = static_cast<uint32_t>(infos[index].cluster + base);
        glyph.unsafeToBreak =
            (hb_glyph_info_get_glyph_flags(&infos[index]) & HB_GLYPH_FLAG_UNSAFE_TO_BREAK) != 0;
        glyph.advance = positions[index].x_advance * scale;
        glyph.x = positions[index].x_offset * scale;
        glyph.y = positions[index].y_offset * scale;
        const char16_t character = text[glyph.cluster];
        if (isControl(character)) {
            // Controls show nothing; a tab is as wide as four spaces.
            hb_codepoint_t space = 0;
            hb_font_get_nominal_glyph(run.face->shaper(), ' ', &space);
            glyph.index = space;
            glyph.advance =
                character == '\t' ? 4 * hb_font_get_glyph_h_advance(run.face->shaper(), space) * scale : 0;
            glyph.x = glyph.y = 0;
        }
        const bool endsCluster = index + 1 == count || infos[index + 1].cluster != infos[index].cluster;
        if (endsCluster && !isControl(character)) {
            glyph.advance += attributes.kern;
        }
    }
}

hb_script_t scriptOf(char32_t character) {
    return hb_unicode_script(hb_unicode_funcs_get_default(), character);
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
    const size_t firstRun = runs.size();
    std::u32string cluster;
    for (size_t index = start; index < end;) {
        // One composed character, or the part of it these attributes cover.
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
    const auto isSafe = [&](size_t offset) {
        if (offset == run.start || offset == run.end) {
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
    };
    if (isSafe(result.start) && isSafe(result.end)) {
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
