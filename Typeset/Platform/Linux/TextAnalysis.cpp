//
//  Typeset's Linux backend.
//

#include "Typeset/Platform/Linux/TextAnalysis.h"
#include <algorithm>
#include <memory>
#include <unicode/ubidi.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/uscript.h>
#include <unicode/utf16.h>

namespace typeset::detail::freetype {
namespace {
struct BreakIteratorDeleter {
    void operator()(UBreakIterator *iterator) const {
        ubrk_close(iterator);
    }
};
using BreakIterator = std::unique_ptr<UBreakIterator, BreakIteratorDeleter>;

struct BidiDeleter {
    void operator()(UBiDi *bidi) const {
        ubidi_close(bidi);
    }
};

BreakIterator openIterator(UBreakIteratorType type) {
    UErrorCode error = U_ZERO_ERROR;
    BreakIterator iterator(ubrk_open(type, "", nullptr, 0, &error));
    return U_SUCCESS(error) ? std::move(iterator) : nullptr;
}

void mark(UBreakIterator *iterator, std::u16string_view text, uint8_t flag, std::vector<uint8_t> &flags) {
    UErrorCode error = U_ZERO_ERROR;
    if (iterator) {
        ubrk_setText(iterator, text.data(), static_cast<int32_t>(text.size()), &error);
    }
    if (!iterator || U_FAILURE(error)) {
        // Without ICU's data every code point is a boundary.
        for (size_t index = 0; index < text.size(); ++index) {
            flags[index] |= index > 0 && U16_IS_TRAIL(text[index]) && U16_IS_LEAD(text[index - 1]) ? 0 : flag;
        }
        flags[text.size()] |= flag;
        return;
    }
    for (int32_t index = ubrk_first(iterator); index != UBRK_DONE; index = ubrk_next(iterator)) {
        flags[static_cast<size_t>(index)] |= flag;
    }
    // The iterators outlive this text.
    ubrk_setText(iterator, u"", 0, &error);
}

bool isHangul(UChar32 character) {
    if (character < 0x1100) {
        return false;
    }
    if (character >= 0xAC00 && character <= 0xD7A3) {
        return true;
    }
    UErrorCode error = U_ZERO_ERROR;
    return uscript_getScript(character, &error) == USCRIPT_HANGUL;
}

// Characters that have Grapheme_Cluster_Break=Other (and are single UTF-16 code units, never
// combining/extending/joining with one another under UAX #29).
bool isSimpleGraphemeChar(char16_t character) {
    return (character >= 0x20 && character < 0x7F) || (character >= 0xAC00 && character <= 0xD7A3) ||
           character == 0x00B7 || character == 0x00D7 || character == 0x2014 || character == 0x2026 ||
           character == 0x2726;
}

// Whether Korean words continue across this neighbor of a Hangul syllable: other letters and
// digits (as in "Wi-Fi를"), the middle dot, and brackets that open after or close before it.
bool continuesHangul(UChar32 character) {
    if (character >= 0xAC00 && character <= 0xD7A3) {
        return true;
    }
    if (character < 0x80) {
        return (character >= '0' && character <= '9') || (character >= 'A' && character <= 'Z') ||
               (character >= 'a' && character <= 'z') || character == '(' || character == ')' ||
               character == '[' || character == ']' || character == '{' || character == '}';
    }
    if (character == 0xB7) {
        return true;
    }
    const auto type = u_charType(character);
    return isHangul(character) || type == U_START_PUNCTUATION || type == U_END_PUNCTUATION ||
           type == U_FINAL_PUNCTUATION ||
           (u_isalnum(character) && !u_hasBinaryProperty(character, UCHAR_IDEOGRAPHIC) &&
            uscript_hasScript(character, USCRIPT_HIRAGANA) == 0 &&
            uscript_hasScript(character, USCRIPT_KATAKANA) == 0);
}
} // namespace

std::vector<uint8_t> textFlags(std::u16string_view text) {
    std::vector<uint8_t> flags(text.size() + 1);
    bool allAscii = true;
    bool allSimpleGrapheme = true;
    bool hasNonAscii = false;
    bool hasAsciiLineBreak = false;
    for (const char16_t character : text) {
        if (character >= 0x20 && character < 0x7F) {
            if (character == ' ' || character == '-' || character == '/' || character == '?' ||
                character == '!' || character == '|' || character == '}') {
                hasAsciiLineBreak = true;
            }
            continue;
        }
        allAscii = false;
        if (character >= 0x1100) {
            hasNonAscii = true;
        }
        if (!isSimpleGraphemeChar(character)) {
            allSimpleGrapheme = false;
        }
    }
    if (allSimpleGrapheme) {
        std::ranges::fill(flags, uint8_t(GraphemeBoundary));
    } else {
        thread_local const BreakIterator characters = openIterator(UBRK_CHARACTER);
        mark(characters.get(), text, GraphemeBoundary, flags);
    }
    if (!allAscii || hasAsciiLineBreak) {
        thread_local const BreakIterator lines = openIterator(UBRK_LINE);
        mark(lines.get(), text, LineBreakOpportunity, flags);
    }
    if (!hasNonAscii) {
        return flags;
    }
    for (size_t index = 1; index < text.size(); ++index) {
        if (!(flags[index] & LineBreakOpportunity)) {
            continue;
        }
        UChar32 before = 0;
        UChar32 after = 0;
        if (allSimpleGrapheme) {
            before = text[index - 1];
            after = text[index];
        } else {
            U16_GET(text.data(), 0, index - 1, text.size(), before);
            U16_GET(text.data(), 0, index, text.size(), after);
        }
        if ((isHangul(before) && continuesHangul(after)) || (isHangul(after) && continuesHangul(before))) {
            flags[index] &= static_cast<uint8_t>(~LineBreakOpportunity);
        }
    }
    return flags;
}

std::vector<uint8_t> bidirectionalLevels(std::u16string_view paragraph, int &baseLevel) {
    // Text before the first right-to-left block needs no analysis in a left-to-right paragraph.
    const bool leftToRight = baseLevel != 1 && std::ranges::all_of(paragraph, [](char16_t character) {
        return character < 0x590 || (character >= 0x900 && character < 0x200E) ||
               (character > 0x202E && character < 0x2066) || (character > 0x2069 && character < 0xD800) ||
               (character >= 0xE000 && character < 0xFB1D) || (character > 0xFEFC && character < 0xFFFF);
    });
    if (!leftToRight) {
        thread_local const std::unique_ptr<UBiDi, BidiDeleter> bidi(ubidi_open());
        if (bidi) {
            UErrorCode error = U_ZERO_ERROR;
            const auto level =
                baseLevel < 0 ? UBiDiLevel(UBIDI_DEFAULT_LTR) : static_cast<UBiDiLevel>(baseLevel);
            ubidi_setPara(
                bidi.get(), paragraph.data(), static_cast<int32_t>(paragraph.size()), level, nullptr, &error
            );
            const UBiDiLevel *levels = ubidi_getLevels(bidi.get(), &error);
            if (U_SUCCESS(error) && levels) {
                baseLevel = ubidi_getParaLevel(bidi.get());
                return {levels, levels + paragraph.size()};
            }
        }
    }
    baseLevel = std::max(0, baseLevel);
    return std::vector<uint8_t>(paragraph.size(), static_cast<uint8_t>(baseLevel));
}

bool isEmojiPresentation(std::u32string_view cluster) {
    if (cluster.empty()) {
        return false;
    }
    const auto first = static_cast<UChar32>(cluster.front());
    if (cluster.size() == 1) {
        if (first < 0x203C || (first >= 0xAC00 && first <= 0xD7A3)) {
            return false;
        }
        return u_hasBinaryProperty(first, UCHAR_EMOJI_PRESENTATION);
    }
    if (cluster.find(U'\uFE0E') != std::u32string_view::npos) {
        return false;
    }
    if (cluster.find(U'\uFE0F') != std::u32string_view::npos) {
        return true;
    }
    if (first < 0x203C) {
        return false;
    }
    if (u_hasBinaryProperty(first, UCHAR_EMOJI_PRESENTATION)) {
        return true;
    }
    // Skin tones and joined sequences make any emoji base an emoji.
    return u_hasBinaryProperty(first, UCHAR_EMOJI) &&
           std::ranges::any_of(cluster.substr(1), [](char32_t character) {
               return character == 0x200D ||
                      u_hasBinaryProperty(static_cast<UChar32>(character), UCHAR_EMOJI_MODIFIER);
           });
}
} // namespace typeset::detail::freetype
