//
//  Typeset's Linux backend.
//

#pragma once

#include "Typeset/AttributedString.h"
#include "Typeset/Platform/Linux/FontFace.h"
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

struct hb_buffer_t;

namespace typeset::detail::freetype {
struct ShapedGlyph {
    uint32_t index = 0;
    // The UTF-16 offset of the first character the glyph shows.
    uint32_t cluster = 0;
    // Whether text broken before the cluster shapes differently.
    bool unsafeToBreak = false;
    // Points, y up.
    double advance = 0;
    double x = 0;
    double y = 0;
};

// Characters in one face, direction, script and set of attributes, with their glyphs from left to
// right.
struct ShapedRun {
    std::shared_ptr<const Face> face;
    size_t start = 0;
    size_t end = 0;
    size_t attributes = 0;
    uint32_t script = 0;
    uint8_t level = 0;
    std::vector<ShapedGlyph> glyphs;

    bool isRightToLeft() const {
        return (level & 1) != 0;
    }

    double width() const {
        double result = 0;
        for (const auto &glyph : glyphs) {
            result += glyph.advance;
        }
        return result;
    }
};

// Shapes `text`, whose flags are its text boundaries. [start, end) lies in one paragraph and in one
// run of attributes; `levels` are the bidirectional levels from `start`. Appends the runs in logical
// order.
void shape(
    std::u16string_view text,
    const std::vector<uint8_t> &flags,
    size_t start,
    size_t end,
    const uint8_t *levels,
    const TextAttributes &attributes,
    size_t attributesIndex,
    std::vector<ShapedRun> &runs
);

// The part of a run in [start, end), shaped again when a cut joins or kerns across the run.
ShapedRun cut(
    const ShapedRun &run,
    std::u16string_view text,
    size_t start,
    size_t end,
    const TextAttributes &attributes
);

// Whether cutting `run` at `offset` preserves the shaped glyphs without reshaping.
bool isSafeToBreak(const ShapedRun &run, size_t offset);
} // namespace typeset::detail::freetype
