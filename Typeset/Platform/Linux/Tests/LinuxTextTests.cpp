//
//  Typeset's Linux backend.
//

#include "Typeset/Platform/Linux/LinuxFont.h"
#include "Typeset/Platform/Linux/TextAnalysis.h"
#include "Typeset/Platform/Linux/TextShaper.h"
#include "Typeset/TextLayout.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace typeset;
using namespace typeset::detail::freetype;

namespace {
void require(bool condition, const std::string &message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

TextAttributes attributes(const Font &font) {
    TextAttributes result;
    result.font = font;
    return result;
}

double widthOf(const std::string &text, const Font &font, double kern = 0) {
    auto style = attributes(font);
    style.kern = kern;
    return TextLayout::create({text, style})->size().width;
}

std::vector<ShapedRun> shaped(const std::u16string &text, const Font &font) {
    const auto flags = textFlags(text);
    int base = -1;
    const auto levels = bidirectionalLevels(text, base);
    std::vector<ShapedRun> runs;
    shape(text, flags, 0, text.size(), levels.data(), attributes(font), 0, runs);
    return runs;
}

size_t missingGlyphs(const std::u16string &text, const Font &font) {
    size_t missing = 0;
    for (const auto &run : shaped(text, font)) {
        for (const auto &glyph : run.glyphs) {
            missing += glyph.index == 0;
        }
    }
    return missing;
}

void systemFont() {
    const auto body = Font::system(17);
    require(!body.familyName().empty() && !body.postScriptName().empty(), "The system font has no name");
    require(
        body.capHeight() > body.xHeight() && body.xHeight() > 0 && body.capHeight() < body.ascender(),
        "Font metrics are out of order"
    );
    require(body.withItalic().isItalic(), "The system font has no italic");
    require(!(body.withItalic() == body), "The italic equals the upright font");
    require(body.withLeading(3).leading() == 3 && body.withLeading(3).withSize(12).leading() == 0, "Leading");
    // Heavier faces of a family are wider; every weight keeps its description.
    double previous = 0;
    for (int index = 0; index < 9; ++index) {
        const auto weight = static_cast<FontWeight>(index);
        require(Font::system(17, weight).weight() == weight, "A weight was lost");
        const double width = widthOf("Hamburgefonstiv", Font::system(17, weight));
        require(width >= previous * 0.98, "A heavier weight is narrower");
        previous = width;
    }
    require(
        widthOf("Hamburgefonstiv", Font::system(17, FontWeight::Black)) >
            widthOf("Hamburgefonstiv", Font::system(17, FontWeight::Thin)),
        "Weights share one face"
    );
    const auto named = Font::named(body.postScriptName(), 12);
    require(named && named->postScriptName() == body.postScriptName(), "A face did not resolve by its own name");
    require(named->withSize(20).postScriptName() == body.postScriptName(), "Resizing changed a named face");
    require(!Font::named("", 12) && !Font::named("Helvetica-Nonsense", 12), "An unknown face was found");
}

void digits() {
    const auto tabular = withTabularFigures(Font::system(17));
    const double one = widthOf("1111", tabular);
    for (const char *text : {"0000", "2345", "6789", "8888"}) {
        require(std::abs(widthOf(text, tabular) - one) < 1e-6, "Tabular figures differ in width");
    }
    require(withTabularFigures(tabular.withSize(30)) == tabular.withSize(30), "Resizing lost tabular figures");
    require(!(tabular == Font::system(17)), "Tabular figures do not distinguish fonts");
    const auto mono = monospacedSystemFont(17);
    require(std::abs(widthOf("iiii", mono) - widthOf("WWWW", mono)) < 1e-6, "The monospaced font is not");
}

void fallback() {
    const auto font = Font::system(17);
    for (const auto *text :
         {u"설정 · Wi-Fi 100% ✦ 안녕하세요",
          u"외관 · 화면 1920×1200 @ 1.5× — 설정 · 한글 입력",
          u"漢字 日本語 かな カナ 繁體中文",
          u"⌘ ⌥ ⇧ ⌃ → ★ ✓",
          u"😀 👩‍💻 👨‍👩‍👧 🇰🇷 ❤️ 1️⃣ 👍🏽",
          u"\u1112\u1161\u11AB\u1100\u1173\u11AF",
          u"tab\tline\u2028feed\u0001"}) {
        require(missingGlyphs(text, font) == 0, "Text has missing glyphs");
    }
    // Hangul written as separate jamo is the same text.
    require(
        std::abs(widthOf("한글", font) - widthOf("\u1112\u1161\u11AB\u1100\u1173\u11AF", font)) < 1e-6,
        "Decomposed Hangul is set differently"
    );
    require(shaped(u"한글 Latin 123", font).front().face == shaped(u"Latin", font).front().face, "Mixed faces");
    require(shaped(u"❤️", font).front().face->hasColorGlyphs(), "An emoji sequence is not in color");
    require(!shaped(u"❤", font).front().face->hasColorGlyphs(), "A text symbol is in color");
    // Fallback faces do not change the line's height.
    require(
        TextLayout::create({"가😀漢", attributes(font)})->size().height ==
            TextLayout::create({"a", attributes(font)})->size().height,
        "Fallback changed the line height"
    );
}

void koreanLines() {
    const std::u16string text = u"Wi-Fi를 켜고 설정(한글)에서 漢字";
    const auto flags = textFlags(text);
    for (size_t index = 1; index < text.size(); ++index) {
        const bool breaks = (flags[index] & LineBreakOpportunity) != 0;
        const bool expected = text[index - 1] == ' ' || index == 3 || index + 1 == text.size();
        require(breaks == expected, "Korean line breaks are wrong at " + std::to_string(index));
    }
    // A word longer than the line still breaks between syllables.
    const auto narrow = TextLayout::create({"가나다라마바사아자차", attributes(Font::system(17))}, {{50, 1000}});
    require(narrow->lines().size() > 2 && !narrow->isOverflowing(), "A long Korean word overflowed");
}

void bidirectionalCarets() {
    // "abc " runs right, then the Arabic word runs left: its boundaries descend.
    const auto layout = TextLayout::create({"abc مرحبا", attributes(Font::system(17))});
    const auto caret = [&](size_t offset) { return *layout->caretOffsets(0, offset); };
    require(caret(5).primary > caret(6).primary && caret(1).primary < caret(2).primary, "Caret order");
    require(caret(4).primary != caret(4).secondary, "A direction boundary has one caret");
    require(std::abs(caret(4).primary - layout->size().width) < 1e-6, "A right-to-left word starts at its right");
    // Trailing spaces have carets past the text and take no width.
    const auto spaces = TextLayout::create({"ab  ", attributes(Font::system(17))});
    require(
        std::abs(spaces->size().width - widthOf("ab", Font::system(17))) < 1e-6 &&
            spaces->caretOffsets(0, 4)->primary > spaces->caretOffsets(0, 3)->primary,
        "Trailing spaces have no carets"
    );
}

void kerningAndJustification() {
    const auto font = Font::system(17);
    require(std::abs(widthOf("한글abc", font, 2) - widthOf("한글abc", font) - 10) < 0.5, "Letter spacing");
    auto style = attributes(font);
    style.paragraphStyle.alignment = TextAlignment::Justified;
    const auto layout = TextLayout::create({"one two three four five six seven eight", style}, {{120, 1000}});
    for (size_t index = 0; index + 1 < layout->lines().size(); ++index) {
        require(std::abs(layout->lines()[index].width - 120) < 1e-6, "A justified line does not fill its width");
    }
    require(layout->lines().back().width < 119, "The last line was justified");
}

void drawing() {
    const auto style = attributes(Font::system(15));
    const auto layout = TextLayout::create({"설정 100% 😀", style});
    require(layout->rasterize({120, 30}, 1.5)->width() == 180, "A fractional scale was not applied");
    // Text larger than the glyph cache draws the same pixels whole and in parts.
    const auto large = TextLayout::create({"가g😀", attributes(Font::system(400))});
    const Size canvas{1300, 520};
    const auto whole = large->rasterize(canvas, 1);
    size_t inked = 0;
    for (size_t row = 0; row < whole->height(); row += 130) {
        const auto part = large->rasterize(canvas, 1, {}, {325, row, 650, 130});
        for (size_t y = 0; y < 130; ++y) {
            for (size_t x = 0; x < 650 * 4; ++x) {
                const int a = part->pixels()[y * 650 * 4 + x];
                const int b = whole->pixels()[((row + y) * whole->width() + 325) * 4 + x];
                require(std::abs(a - b) <= 1, "A part of large text differs");
                inked += a != 0;
            }
        }
    }
    require(inked > 10000, "Large text is empty");
    const auto huge = TextLayout::create({"가", attributes(Font::system(16384))});
    require(huge && huge->rasterize({100, 100}, 3) != nullptr, "The largest font failed");
}

// Random text in random boxes keeps the promises every layout makes.
void randomText(unsigned seed) {
    std::mt19937 random(seed);
    const std::vector<std::string> pieces = {
        "한", "글", "설정", " ", "  ", "\n", "\r\n", "\t", "a", "Wi-Fi", "fi", "ffl", "é", "e\u0301", "\u1112",
        "\u1161", "\u11AB", "漢", "カ", "、", "(", ")", "100%", "مرحبا", "بالعالم", "שלום", "ไทย", "हिन्दी", "😀",
        "👩‍💻", "🇰🇷", "🇰", "\u200D", "\uFE0F", "\u2028", "\u202E", "\u202C", "✦", "\u0001", "\u0301", "𓂀", "—"
    };
    const auto pick = [&](size_t count) { return static_cast<size_t>(random() % count); };
    for (int iteration = 0; iteration < 400; ++iteration) {
        AttributedString string;
        std::vector<Font> fonts = {Font::system(13), Font::system(20, FontWeight::Bold), monospacedSystemFont(15)};
        for (size_t run = 0; run <= pick(3); ++run) {
            auto style = attributes(fonts[pick(3)]);
            style.kern = pick(4) == 0 ? 1.5 : 0;
            style.paragraphStyle.lineBreakMode = static_cast<LineBreakMode>(pick(6));
            style.paragraphStyle.alignment = static_cast<TextAlignment>(pick(5));
            style.paragraphStyle.baseWritingDirection = static_cast<WritingDirection>(pick(3));
            std::string text;
            for (size_t index = 0; index <= pick(14); ++index) {
                text += pieces[pick(pieces.size())];
            }
            string.append(text, style);
        }
        const double width = 20 + double(pick(300));
        const LayoutConstraints constraints{{width, 20 + double(pick(200))}, pick(4)};
        const auto layout = TextLayout::create(string, constraints);
        const std::string where = "seed " + std::to_string(seed) + ", text " + std::to_string(iteration);
        require(layout && !layout->lines().empty(), where + ": no layout");
        size_t end = 0;
        for (size_t index = 0; index < layout->lines().size(); ++index) {
            const auto &line = layout->lines()[index];
            require(line.location == end, where + ": a line does not follow the one before");
            end = line.location + line.length;
            require(std::isfinite(line.width) && line.width >= 0 && std::isfinite(line.baseline.x), where);
            if (line.truncated) {
                continue;
            }
            for (size_t offset = line.location; offset <= end; ++offset) {
                const auto caret = layout->caretOffsets(index, offset);
                require(!caret || std::isfinite(caret->primary + caret->secondary), where + ": caret");
            }
            const auto hit = layout->hitTest({double(pick(300)), line.baseline.y});
            require(!hit || hit->utf16Offset <= layout->utf16Length(), where + ": hit");
        }
        require(end <= layout->utf16Length(), where + ": lines pass the end");
        require(layout->isOverflowing() || end == layout->utf16Length(), where + ": text was lost silently");
        require(layout->rasterize({width, 100}, 1.5) != nullptr, where + ": no bitmap");
    }
}

// Fonts, layouts and glyphs made on several threads at once.
void threads() {
    std::vector<std::thread> workers;
    std::vector<std::vector<uint8_t>> pixels(4);
    for (auto &result : pixels) {
        workers.emplace_back([&result] {
            for (int size = 40; size < 60; ++size) {
                const auto font = Font::system(size, static_cast<FontWeight>(size % 9));
                const auto layout = TextLayout::create({"설정 Wi-Fi ✦ 😀 漢字 مرحبا", attributes(font)});
                const auto bitmap = layout->rasterize({500, 80}, 1.5);
                result.insert(result.end(), bitmap->pixels().begin(), bitmap->pixels().end());
            }
        });
    }
    for (auto &worker : workers) {
        worker.join();
    }
    for (const auto &result : pixels) {
        require(result == pixels[0], "Threads drew different pixels");
    }
}
} // namespace

int main() {
    try {
        systemFont();
        digits();
        fallback();
        koreanLines();
        bidirectionalCarets();
        kerningAndJustification();
        drawing();
        for (unsigned seed = 1; seed <= 3; ++seed) {
            randomText(seed);
        }
        threads();
        std::cout << "Linux text tests passed\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
