//
//  Typeset's Linux backend.
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// Unicode text boundaries and bidirectional levels, from ICU.
namespace typeset::detail::freetype {
enum TextFlag : uint8_t {
    // Between composed characters.
    GraphemeBoundary = 1,
    // Where a line can end, spaces included in the line before.
    LineBreakOpportunity = 2
};

// The flags of every UTF-16 offset of the text, its end included. Korean text breaks at spaces, as
// it is written, and not between syllables.
std::vector<uint8_t> textFlags(std::u16string_view text);

// The embedding level of every UTF-16 unit of a paragraph; odd levels run right to left.
// `baseLevel` is 0 or 1, or -1 to follow the first strong character. Receives the level used.
std::vector<uint8_t> bidirectionalLevels(std::u16string_view paragraph, int &baseLevel);

// Whether a composed character is drawn as an emoji rather than as text.
bool isEmojiPresentation(std::u32string_view cluster);
} // namespace typeset::detail::freetype
