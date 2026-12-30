//
//  Typeset's Linux backend.
//

#include "Typeset/TextLayout.h"
#include "Typeset/Platform/Linux/LinuxFont.h"
#include "Typeset/Platform/Linux/TextAnalysis.h"
#include "Typeset/Platform/Linux/TextShaper.h"
#include "Typeset/Source/Validation.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <thread>

// Every paragraph is shaped once. Lines break greedily over the measured characters and take their
// glyphs from the paragraph, shaped again only where a break joins or kerns across. Lines are stacked
// and the last visible line truncated by the rules every Typeset backend shares.
namespace typeset {
namespace {
using detail::freetype::Face;
using detail::freetype::GlyphBitmap;
using detail::freetype::GraphemeBoundary;
using detail::freetype::LineBreakOpportunity;
using detail::freetype::ShapedRun;

constexpr double tolerance = 0.000001;
constexpr std::u16string_view ellipsis = u"…";

bool isSeparator(char16_t character) {
    return character == '\n' || character == '\r' || character == 0x2029 || character == 0x85;
}

// Ends a line without ending its paragraph.
bool isLineSeparator(char16_t character) {
    return character == 0x2028 || character == 0x0B || character == 0x0C;
}

bool isTrailingSpace(char16_t character) {
    return character == ' ' || character == '\t' || character == 0x3000 || isLineSeparator(character);
}

bool truncates(LineBreakMode mode) {
    return mode == LineBreakMode::TruncatingHead || mode == LineBreakMode::TruncatingTail ||
           mode == LineBreakMode::TruncatingMiddle;
}

// The fraction of the free width placed before a line. Natural alignment follows the default writing
// direction, left to right on Linux.
double flushFactor(TextAlignment alignment) {
    switch (alignment) {
        case TextAlignment::Center:
            return 0.5;
        case TextAlignment::Right:
            return 1;
        case TextAlignment::Left:
        case TextAlignment::Justified:
        case TextAlignment::Natural:
            return 0;
    }
    return 0;
}

// Appends the UTF-16 form of valid UTF-8; false for malformed input.
bool appendUTF16(std::string_view text, std::u16string &out) {
    out.reserve(out.size() + text.size());
    size_t index = 0;
    const size_t size = text.size();
    const char *const data = text.data();
    while (index < size) {
        const auto lead = static_cast<unsigned char>(data[index]);
        if (lead < 0x80) {
            out.push_back(static_cast<char16_t>(lead));
            ++index;
            continue;
        }
        const size_t count = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
        if (lead < 0xC2 || lead > 0xF4 || count >= size - index) {
            return false;
        }
        char32_t code = lead & (0x3Fu >> count);
        for (size_t offset = 1; offset <= count; ++offset) {
            const auto next = static_cast<unsigned char>(data[index + offset]);
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            code = (code << 6) | (next & 0x3Fu);
        }
        constexpr char32_t minimum[] = {0, 0x80, 0x800, 0x10000};
        if (code < minimum[count] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
            return false;
        }
        if (code >= 0x10000) {
            code -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 + (code >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 + (code & 0x3FF)));
        } else {
            out.push_back(static_cast<char16_t>(code));
        }
        index += count + 1;
    }
    return true;
}

struct AttributeRun {
    size_t start = 0;
    size_t end = 0;
    const TextAttributes *attributes = nullptr;
};

struct PlacedGlyph {
    const Face *face = nullptr;
    uint32_t index = 0;
    uint32_t attributes = 0;
    // From the line's origin, in points, y up.
    double x = 0;
    double y = 0;
};

// A composed character of a line and the space it takes, from the line's origin.
struct Cell {
    size_t start = 0;
    size_t end = 0;
    double left = 0;
    double right = 0;
    bool rightToLeft = false;

    double leading() const {
        return rightToLeft ? right : left;
    }

    double trailing() const {
        return rightToLeft ? left : right;
    }
};

struct Line {
    std::vector<PlacedGlyph> glyphs;
    // In logical order; empty for truncated lines.
    std::vector<Cell> cells;
    double width = 0;
    // The farthest its ink can reach from the baseline.
    double inkAbove = 0;
    double inkBelow = 0;
};

// A paragraph as it was shaped.
struct Paragraph {
    size_t start = 0;
    size_t contentsEnd = 0;
    int baseLevel = 0;
    std::vector<ShapedRun> runs;
};

// A line as it is broken: its source range, the end of its visible text (trailing spaces and the
// paragraph separator excluded) and its paragraph.
struct BrokenLine {
    size_t start = 0;
    size_t end = 0;
    size_t contentEnd = 0;
    size_t paragraph = 0;
    bool firstInParagraph = false;
    bool lastInParagraph = false;
};

// Orders runs from left to right by their levels (rule L2 of the bidirectional algorithm).
void reorder(std::vector<ShapedRun> &runs) {
    uint8_t highest = 0;
    uint8_t lowestOdd = UINT8_MAX;
    for (const auto &run : runs) {
        highest = std::max(highest, run.level);
        if (run.isRightToLeft()) {
            lowestOdd = std::min(lowestOdd, run.level);
        }
    }
    for (int level = highest; level >= lowestOdd; --level) {
        for (size_t start = 0; start < runs.size();) {
            if (runs[start].level < level) {
                ++start;
                continue;
            }
            size_t end = start;
            while (end < runs.size() && runs[end].level >= level) {
                ++end;
            }
            std::reverse(
                runs.begin() + static_cast<ptrdiff_t>(start), runs.begin() + static_cast<ptrdiff_t>(end)
            );
            start = end;
        }
    }
}

// Rounds to the nearest whole number, with values a rounding error below a half rounded up like the
// half itself, so moving text by whole pixels never changes how it rounds.
double snapped(double value) {
    return std::floor(value + 0.5 + 1e-6);
}

uint32_t divideBy255(uint32_t value) {
    return (value + 128 + ((value + 128) >> 8)) >> 8;
}

struct Ink {
    uint32_t blue = 0;
    uint32_t green = 0;
    uint32_t red = 0;
    uint32_t alpha = 0;

    explicit Ink(Color color) {
        const auto unit = [](double value) { return std::clamp(value, 0.0, 1.0); };
        const double opacity = unit(color.alpha);
        const auto level = [&](double value) { return static_cast<uint32_t>(value * 255 + 0.5); };
        blue = level(unit(color.blue) * opacity);
        green = level(unit(color.green) * opacity);
        red = level(unit(color.red) * opacity);
        alpha = level(opacity);
    }
};

// A region of a canvas being drawn.
struct Target {
    std::vector<uint8_t> pixels;
    PixelRect region;

    // Draws a glyph whose bitmap origin is at (x, y) of the canvas.
    void draw(const GlyphBitmap &bitmap, double x, double y, const Ink &ink) {
        const double left = x + bitmap.left - static_cast<double>(region.x);
        const double top = y + bitmap.top - static_cast<double>(region.y);
        const auto width = static_cast<double>(region.width);
        const auto height = static_cast<double>(region.height);
        if (left >= width || top >= height || left + bitmap.width <= 0 || top + bitmap.height <= 0) {
            return;
        }
        const int firstColumn = static_cast<int>(std::max(0.0, -left));
        const int firstRow = static_cast<int>(std::max(0.0, -top));
        const int lastColumn = static_cast<int>(std::min<double>(bitmap.width, width - left));
        const int lastRow = static_cast<int>(std::min<double>(bitmap.height, height - top));
        if (bitmap.color) {
            for (int row = firstRow; row < lastRow; ++row) {
                const uint8_t *source =
                    bitmap.pixels.data() + (ptrdiff_t(row) * bitmap.width + firstColumn) * 4;
                uint8_t *pixel =
                    pixels.data() +
                    (static_cast<size_t>(top + row) * region.width + static_cast<size_t>(left + firstColumn)) * 4;
                for (int column = firstColumn; column < lastColumn; ++column, source += 4, pixel += 4) {
                    const uint32_t v0 = divideBy255(source[0] * ink.alpha);
                    const uint32_t v1 = divideBy255(source[1] * ink.alpha);
                    const uint32_t v2 = divideBy255(source[2] * ink.alpha);
                    const uint32_t v3 = divideBy255(source[3] * ink.alpha);
                    if (pixel[3] == 0) {
                        pixel[0] = static_cast<uint8_t>(v0);
                        pixel[1] = static_cast<uint8_t>(v1);
                        pixel[2] = static_cast<uint8_t>(v2);
                        pixel[3] = static_cast<uint8_t>(v3);
                    } else {
                        const uint32_t remaining = 255 - v3;
                        pixel[0] = static_cast<uint8_t>(v0 + divideBy255(pixel[0] * remaining));
                        pixel[1] = static_cast<uint8_t>(v1 + divideBy255(pixel[1] * remaining));
                        pixel[2] = static_cast<uint8_t>(v2 + divideBy255(pixel[2] * remaining));
                        pixel[3] = static_cast<uint8_t>(v3 + divideBy255(pixel[3] * remaining));
                    }
                }
            }
            return;
        }
        const uint8_t inkB = static_cast<uint8_t>(ink.blue);
        const uint8_t inkG = static_cast<uint8_t>(ink.green);
        const uint8_t inkR = static_cast<uint8_t>(ink.red);
        const uint8_t inkA = static_cast<uint8_t>(ink.alpha);
        for (int row = firstRow; row < lastRow; ++row) {
            const uint8_t *source = bitmap.pixels.data() + ptrdiff_t(row) * bitmap.width + firstColumn;
            uint8_t *pixel =
                pixels.data() +
                (static_cast<size_t>(top + row) * region.width + static_cast<size_t>(left + firstColumn)) * 4;
            for (int column = firstColumn; column < lastColumn; ++column, ++source, pixel += 4) {
                const uint32_t coverage = *source;
                if (coverage == 0) {
                    continue;
                }
                if (pixel[3] == 0) {
                    if (coverage == 255) {
                        pixel[0] = inkB;
                        pixel[1] = inkG;
                        pixel[2] = inkR;
                        pixel[3] = inkA;
                    } else {
                        pixel[0] = static_cast<uint8_t>(divideBy255(ink.blue * coverage));
                        pixel[1] = static_cast<uint8_t>(divideBy255(ink.green * coverage));
                        pixel[2] = static_cast<uint8_t>(divideBy255(ink.red * coverage));
                        pixel[3] = static_cast<uint8_t>(divideBy255(ink.alpha * coverage));
                    }
                    continue;
                }
                const uint32_t v0 = divideBy255(ink.blue * coverage);
                const uint32_t v1 = divideBy255(ink.green * coverage);
                const uint32_t v2 = divideBy255(ink.red * coverage);
                const uint32_t v3 = divideBy255(ink.alpha * coverage);
                const uint32_t remaining = 255 - v3;
                pixel[0] = static_cast<uint8_t>(v0 + divideBy255(pixel[0] * remaining));
                pixel[1] = static_cast<uint8_t>(v1 + divideBy255(pixel[1] * remaining));
                pixel[2] = static_cast<uint8_t>(v2 + divideBy255(pixel[2] * remaining));
                pixel[3] = static_cast<uint8_t>(v3 + divideBy255(pixel[3] * remaining));
            }
        }
    }
};
} // namespace

struct TextLayout::Storage {
    std::u16string text;
    std::vector<TextAttributes> attributes;
    std::vector<AttributeRun> runs;
    std::vector<uint8_t> flags;
    std::vector<LineMetrics> metrics;
    std::vector<Line> lines;
    // Keeps the faces the lines' glyphs point to.
    std::vector<std::shared_ptr<const Face>> faces;
    Size size;
    bool overflowing = false;
    bool truncated = false;
    std::thread::id owner = std::this_thread::get_id();

    // The width of the text before every offset, each paragraph measured in logical order. Released
    // when the layout is complete.
    std::vector<double> positions;

    size_t runAt(size_t index) const {
        auto found =
            std::upper_bound(runs.begin(), runs.end(), index, [](size_t value, const AttributeRun &run) {
                return value < run.start;
            });
        return found == runs.begin() ? 0 : static_cast<size_t>(found - runs.begin() - 1);
    }

    const TextAttributes &attributesAt(size_t index) const {
        return *runs[runAt(index)].attributes;
    }

    bool isGraphemeBoundary(size_t index) const {
        return index <= text.size() && (flags[index] & GraphemeBoundary);
    }

    double measure(size_t start, size_t end) const {
        return start < end ? positions[end] - positions[start] : 0;
    }

    size_t trimmedEnd(size_t start, size_t end) const {
        while (end > start && (isTrailingSpace(text[end - 1]) || isSeparator(text[end - 1]))) {
            --end;
        }
        return end;
    }

    size_t nextBoundary(size_t index, size_t end) const {
        do {
            ++index;
        } while (index < end && !(flags[index] & GraphemeBoundary));
        return std::min(index, end);
    }

    size_t previousBoundary(size_t index, size_t start) const {
        do {
            --index;
        } while (index > start && !(flags[index] & GraphemeBoundary));
        return index;
    }

    Paragraph shapeParagraph(size_t start, size_t contentsEnd) {
        Paragraph paragraph;
        paragraph.start = start;
        paragraph.contentsEnd = contentsEnd;
        switch (attributesAt(start).paragraphStyle.baseWritingDirection) {
            case WritingDirection::Natural:
                paragraph.baseLevel = -1;
                break;
            case WritingDirection::LeftToRight:
                paragraph.baseLevel = 0;
                break;
            case WritingDirection::RightToLeft:
                paragraph.baseLevel = 1;
                break;
        }
        const std::u16string_view characters(text.data() + start, contentsEnd - start);
        const auto levels = detail::freetype::bidirectionalLevels(characters, paragraph.baseLevel);
        for (size_t index = runAt(start); index < runs.size() && runs[index].start < contentsEnd; ++index) {
            const size_t from = std::max(start, runs[index].start);
            const size_t to = std::min(contentsEnd, runs[index].end);
            if (from < to) {
                detail::freetype::shape(
                    text,
                    flags,
                    from,
                    to,
                    levels.data() + (from - start),
                    *runs[index].attributes,
                    index,
                    paragraph.runs
                );
            }
        }
        // Widths land on the first unit of each composed character, then add up.
        double position = 0;
        std::vector<Cell> cells;
        for (const auto &run : paragraph.runs) {
            cells.clear();
            appendCells(run, 0, cells);
            for (const auto &cell : cells) {
                positions[cell.start] = position;
                position += cell.right - cell.left;
                for (size_t index = cell.start + 1; index <= cell.end; ++index) {
                    positions[index] = position;
                }
            }
        }
        return paragraph;
    }

    // The composed characters of a run whose glyphs start at `x`, in logical order. A ligature's
    // width is divided evenly among its characters.
    void appendCells(const ShapedRun &run, double x, std::vector<Cell> &cells) const {
        const size_t first = cells.size();
        const size_t count = run.glyphs.size();
        const bool rightToLeft = run.isRightToLeft();
        for (size_t index = 0; index < count;) {
            const size_t cluster = run.glyphs[index].cluster;
            double width = 0;
            size_t next = index;
            while (next < count && run.glyphs[next].cluster == cluster) {
                width += run.glyphs[next].advance;
                ++next;
            }
            // Clusters ascend from left to right, or descend in right-to-left runs.
            size_t end = run.end;
            if (rightToLeft) {
                end = index > 0 ? run.glyphs[index - 1].cluster : run.end;
            } else if (next < count) {
                end = run.glyphs[next].cluster;
            }
            size_t parts = 0;
            for (size_t offset = cluster; offset < end; offset = nextBoundary(offset, end)) {
                ++parts;
            }
            const size_t firstPart = cells.size();
            size_t part = 0;
            for (size_t offset = cluster; offset < end; ++part) {
                const size_t partEnd = nextBoundary(offset, end);
                const double step = width / static_cast<double>(parts);
                const double left = rightToLeft ? x + width - step * double(part + 1) : x + step * double(part);
                cells.push_back({offset, partEnd, left, left + step, rightToLeft});
                offset = partEnd;
            }
            if (rightToLeft) {
                std::reverse(cells.begin() + static_cast<ptrdiff_t>(firstPart), cells.end());
            }
            x += width;
            index = next;
        }
        if (rightToLeft) {
            std::reverse(cells.begin() + static_cast<ptrdiff_t>(first), cells.end());
        }
    }

    void appendRuns(std::vector<ShapedRun> &line, const Paragraph &paragraph, size_t start, size_t end) const {
        for (const auto &run : paragraph.runs) {
            if (run.start >= end) {
                break;
            }
            if (run.end > start) {
                line.push_back(detail::freetype::cut(run, text, start, end, *runs[run.attributes].attributes));
            }
        }
    }

    // The ellipsis in the attributes of a run, set in the paragraph's direction.
    void appendEllipsis(std::vector<ShapedRun> &line, const Paragraph &paragraph, size_t run) const {
        static const std::vector<uint8_t> boundaries = detail::freetype::textFlags(ellipsis);
        const auto level = static_cast<uint8_t>(paragraph.baseLevel);
        detail::freetype::shape(
            ellipsis, boundaries, 0, ellipsis.size(), &level, *runs[run].attributes, run, line
        );
    }

    static double widthOf(const std::vector<ShapedRun> &line) {
        double width = 0;
        for (const auto &run : line) {
            width += run.width();
        }
        return width;
    }

    // True when cutting `paragraph` to [start, end) needs no reshaping at either edge.
    static bool isRangeSafeToBreak(const Paragraph &paragraph, size_t start, size_t end) {
        for (const auto &run : paragraph.runs) {
            if (run.start >= end) {
                break;
            }
            if (run.end > start) {
                if (start > run.start && !detail::freetype::isSafeToBreak(run, start)) {
                    return false;
                }
                if (end < run.end && !detail::freetype::isSafeToBreak(run, end)) {
                    return false;
                }
            }
        }
        return true;
    }

    // Places runs given in logical order from the line's origin.
    Line place(std::vector<ShapedRun> line, bool keepsCells) {
        Line result;
        size_t totalGlyphs = 0;
        for (const auto &run : line) {
            totalGlyphs += run.glyphs.size();
        }
        result.glyphs.reserve(totalGlyphs);
        if (keepsCells) {
            result.cells.reserve(totalGlyphs);
        }
        reorder(line);
        for (const auto &run : line) {
            placeRun(run, result.width, result, keepsCells);
            result.width += run.width();
        }
        return result;
    }

    void placeRun(const ShapedRun &run, double x, Line &line, bool keepsCells) {
        if (keepsCells) {
            appendCells(run, x, line.cells);
        }
        const Face *face = run.face.get();
        if (std::ranges::none_of(faces, [&](const auto &known) { return known.get() == face; })) {
            faces.push_back(run.face);
        }
        const double pointSize = runs[run.attributes].attributes->font.pointSize();
        for (const auto &glyph : run.glyphs) {
            line.glyphs.push_back(
                {face, glyph.index, static_cast<uint32_t>(run.attributes), x + glyph.x, glyph.y}
            );
            line.inkAbove = std::max(line.inkAbove, face->metrics().inkAbove * pointSize + glyph.y);
            line.inkBelow = std::max(line.inkBelow, face->metrics().inkBelow * pointSize - glyph.y);
            x += glyph.advance;
        }
    }

    // The spaces that end a line, past the edge its paragraph's text runs toward: they have carets
    // but take no width.
    void placeTrailingSpaces(const Paragraph &paragraph, size_t start, size_t end, Line &line) {
        std::vector<ShapedRun> spaces;
        appendRuns(spaces, paragraph, start, end);
        double left = 0;
        double right = line.width;
        for (const auto &run : spaces) {
            const double width = run.width();
            left -= width;
            appendCells(run, paragraph.baseLevel ? left : right, line.cells);
            right += width;
        }
    }

    // Widens a line's word spaces to fill `width`.
    void justify(std::vector<ShapedRun> &line, double width) const {
        size_t spaces = 0;
        const auto isSpace = [&](const auto &glyph) { return text[glyph.cluster] == ' '; };
        for (const auto &run : line) {
            spaces += static_cast<size_t>(std::ranges::count_if(run.glyphs, isSpace));
        }
        const double extra = width - widthOf(line);
        if (spaces == 0 || extra <= 0) {
            return;
        }
        for (auto &run : line) {
            for (auto &glyph : run.glyphs) {
                glyph.advance += isSpace(glyph) ? extra / static_cast<double>(spaces) : 0;
            }
        }
    }

    // The ascent, descent and leading of the attributes [start, end) shows, or of the ones at
    // `start` for an empty range. Fallback faces do not change them, so lines keep an even rhythm.
    void lineMetrics(size_t start, size_t end, LineMetrics &metric) const {
        metric.ascent = 0;
        metric.descent = 0;
        double leading = -INFINITY;
        const size_t first = runAt(start);
        const size_t last = std::max(end, start + 1);
        for (size_t index = first; index < runs.size(); ++index) {
            if (runs[index].start >= last && index != first) {
                break;
            }
            const Font &font = runs[index].attributes->font;
            metric.ascent = std::max(metric.ascent, font.ascender());
            metric.descent = std::max(metric.descent, -font.descender());
            leading = std::max(leading, font.leading());
        }
        metric.leading = std::isfinite(leading) ? leading : 0;
    }

    // The end of the line that starts at `start` and fits `available` points: the last break
    // opportunity that fits, else the last composed character that does (at least one).
    size_t breakLine(size_t start, size_t contentsEnd, double available, LineBreakMode mode) const {
        const uint8_t opportunity =
            mode == LineBreakMode::CharWrapping ? GraphemeBoundary : LineBreakOpportunity;
        size_t lastOpportunity = 0;
        size_t lastCharacter = 0;
        for (size_t index = start; index < contentsEnd;) {
            index = nextBoundary(index, contentsEnd);
            if (measure(start, trimmedEnd(start, index)) > available + tolerance) {
                return lastOpportunity ? lastOpportunity
                       : lastCharacter ? lastCharacter
                                       : index;
            }
            if (isLineSeparator(text[index - 1])) {
                return index;
            }
            lastCharacter = index;
            if (flags[index] & opportunity) {
                lastOpportunity = index;
            }
        }
        return contentsEnd;
    }

    // The line [start, end) of a paragraph truncated to `width` with an ellipsis; `marksEnd` keeps the
    // whole text and adds the ellipsis after it when both fit.
    std::vector<ShapedRun> truncate(
        const Paragraph &paragraph, size_t start, size_t end, double width, LineBreakMode mode, bool marksEnd
    ) const {
        const size_t ellipsisRun = runAt(mode == LineBreakMode::TruncatingHead ? start : end - 1);
        // The ellipsis between the text before `head` and the text from `tail`.
        const auto assemble = [&](size_t head, size_t tail) {
            std::vector<ShapedRun> line;
            if (head > start) {
                appendRuns(line, paragraph, start, head);
            }
            appendEllipsis(line, paragraph, ellipsisRun);
            if (tail < end) {
                appendRuns(line, paragraph, tail, end);
            }
            return line;
        };
        if (marksEnd) {
            auto line = assemble(end, end);
            if (widthOf(line) <= width + tolerance) {
                return line;
            }
        }
        std::vector<ShapedRun> mark;
        appendEllipsis(mark, paragraph, ellipsisRun);
        const double budget = width - widthOf(mark);
        const auto prefixEnd = [&](double limit) {
            size_t result = start;
            for (size_t index = start; index < end;) {
                index = nextBoundary(index, end);
                if (measure(start, trimmedEnd(start, index)) > limit + tolerance) {
                    break;
                }
                result = index;
            }
            return trimmedEnd(start, result);
        };
        const auto suffixStart = [&](size_t low, double limit) {
            size_t result = end;
            while (result > low) {
                const size_t index = previousBoundary(result, low);
                if (measure(index, end) > limit + tolerance) {
                    break;
                }
                result = index;
            }
            // No space follows the ellipsis.
            while (result < end && isTrailingSpace(text[result])) {
                ++result;
            }
            return result;
        };
        size_t head = start;
        size_t tail = end;
        if (mode == LineBreakMode::TruncatingHead) {
            tail = suffixStart(start, budget);
        } else if (mode == LineBreakMode::TruncatingMiddle) {
            head = prefixEnd(budget / 2);
            tail = suffixStart(head, budget - measure(start, head));
        } else {
            head = prefixEnd(budget);
        }
        auto line = assemble(head, tail);
        // Letters shaped apart from their neighbors can be a little wider than they were measured.
        while (widthOf(line) > width + tolerance && (head > start || tail < end)) {
            if (tail < end) {
                tail = nextBoundary(tail, end);
            } else {
                head = previousBoundary(head, start);
            }
            line = assemble(head, tail);
        }
        return line;
    }

    void append(const LineMetrics &metric, Line line) {
        size.width = std::max(size.width, metric.width);
        size.height = std::max(size.height, metric.baseline.y + metric.descent);
        metrics.push_back(metric);
        lines.push_back(std::move(line));
    }

    void requireOwner() const {
        if (std::this_thread::get_id() != owner) {
            throw std::logic_error("TextLayout platform queries require the creating thread");
        }
    }

    void draw(const Line &line, double originX, double originY, double scale, Target &target) const {
        // Baselines sit on whole pixels, so the letters of a line share crisp edges.
        const double baseline = snapped(originY * scale);
        struct BatchContext {
            Target *target;
            const Ink *ink;
        };
        const auto blitGlyph = [](const GlyphBitmap &bitmap, const Face::GlyphDrawItem &item, void *ctx) {
            auto *batch = static_cast<BatchContext *>(ctx);
            batch->target->draw(bitmap, item.column, item.y, *batch->ink);
        };
        Face::GlyphDrawItem batch[64];
        size_t batchCount = 0;
        const Face *batchFace = nullptr;
        double batchPixelSize = 0;
        size_t inkRun = SIZE_MAX;
        Ink ink({});
        double pixelSize = 0;
        const auto flushBatch = [&]() {
            if (batchCount > 0) {
                BatchContext ctx{&target, &ink};
                batchFace->drawCachedGlyphs(
                    std::span<const Face::GlyphDrawItem>(batch, batchCount), batchPixelSize, blitGlyph, &ctx
                );
                batchCount = 0;
            }
        };
        for (const auto &glyph : line.glyphs) {
            if (glyph.attributes != inkRun) {
                flushBatch();
                inkRun = glyph.attributes;
                const auto &style = *runs[inkRun].attributes;
                ink = Ink(style.foregroundColor);
                pixelSize = style.font.pointSize() * scale;
            }
            if (ink.alpha == 0) {
                continue;
            }
            const double x = (originX + glyph.x) * scale;
            const double y = baseline - snapped(glyph.y * scale);
            if (pixelSize > Face::maximumCachedPixelSize) {
                flushBatch();
                const int clip[4] = {
                    static_cast<int>(target.region.x),
                    static_cast<int>(target.region.y),
                    static_cast<int>(target.region.width),
                    static_cast<int>(target.region.height)
                };
                if (std::abs(x) < 1e9 && std::abs(y) < 1e9) {
                    if (const auto bitmap = glyph.face->glyphInClip(glyph.index, pixelSize, x, y, clip)) {
                        target.draw(*bitmap, 0, 0, ink);
                    }
                }
                continue;
            }
            // Outlines start at quarter pixels, which keeps letters evenly spaced; color bitmaps at
            // whole ones.
            double column = 0;
            int phase = 0;
            if (glyph.face->hasColorGlyphs()) {
                column = snapped(x);
            } else {
                const double quarters = snapped(x * 4);
                column = std::floor(quarters / 4);
                phase = static_cast<int>(quarters - column * 4);
            }
            if (batchCount == 64 || (batchCount > 0 && (glyph.face != batchFace || pixelSize != batchPixelSize))) {
                flushBatch();
            }
            batchFace = glyph.face;
            batchPixelSize = pixelSize;
            batch[batchCount++] = {glyph.index, phase, column, y};
        }
        flushBatch();
    }
};

TextLayout::TextLayout(std::shared_ptr<const Storage> storage) : storage_(std::move(storage)) {}

TextLayout::~TextLayout() = default;

bool TextLayout::isSupported() {
    return true;
}

std::shared_ptr<const TextLayout>
TextLayout::create(const AttributedString &string, const LayoutConstraints &constraints) {
    if (!detail::isValidConstraints(constraints.size)) {
        return nullptr;
    }
    auto storage = std::make_shared<Storage>();
    storage->attributes.reserve(string.runs().size());
    for (const auto &run : string.runs()) {
        if (run.text.empty()) {
            continue;
        }
        if (run.text.size() > detail::maximumRunBytes || !detail::isValidAttributes(run.attributes)) {
            return nullptr;
        }
        AttributeRun value;
        value.start = storage->text.size();
        if (!appendUTF16(run.text, storage->text)) {
            return nullptr;
        }
        value.end = storage->text.size();
        storage->attributes.push_back(run.attributes);
        value.attributes = &storage->attributes.back();
        storage->runs.push_back(value);
    }
    const std::u16string &text = storage->text;
    const size_t length = text.size();
    if (length == 0) {
        storage->flags.assign(1, GraphemeBoundary);
        return std::shared_ptr<const TextLayout>(new TextLayout(std::move(storage)));
    }
    if (length > INT32_MAX) {
        return nullptr;
    }
    storage->flags = detail::freetype::textFlags(text);
    storage->positions.resize(length + 1);

    // Break every paragraph into lines in the width.
    const double width = constraints.size.width;
    std::vector<Paragraph> paragraphs;
    std::vector<BrokenLine> broken;
    for (size_t start = 0; start < length;) {
        size_t contentsEnd = start;
        while (contentsEnd < length && !isSeparator(text[contentsEnd])) {
            ++contentsEnd;
        }
        size_t paragraphEnd = contentsEnd;
        if (paragraphEnd < length) {
            const bool isPair = text[paragraphEnd] == '\r' && paragraphEnd + 1 < length &&
                                text[paragraphEnd + 1] == '\n';
            paragraphEnd += isPair ? 2 : 1;
        }
        const auto &style = storage->attributesAt(start).paragraphStyle;
        paragraphs.push_back(storage->shapeParagraph(start, contentsEnd));
        bool first = true;
        size_t lineStart = start;
        do {
            const double indent = first ? style.firstLineHeadIndent : style.headIndent;
            const double available = std::max(0.0, width - indent);
            size_t lineEnd = contentsEnd;
            if (lineStart < contentsEnd) {
                lineEnd = storage->breakLine(lineStart, contentsEnd, available, style.lineBreakMode);
                // Letters shaped apart from the next line can be a little wider than measured.
                for (int attempt = 0; attempt < 4 && lineEnd < contentsEnd; ++attempt) {
                    const size_t contentEnd = storage->trimmedEnd(lineStart, lineEnd);
                    if (Storage::isRangeSafeToBreak(paragraphs.back(), lineStart, contentEnd)) {
                        break;
                    }
                    std::vector<ShapedRun> runs;
                    storage->appendRuns(runs, paragraphs.back(), lineStart, contentEnd);
                    const double excess = Storage::widthOf(runs) - available;
                    if (excess <= tolerance) {
                        break;
                    }
                    lineEnd = storage->breakLine(
                        lineStart,
                        contentsEnd,
                        storage->measure(lineStart, contentEnd) - std::max(excess, 0.001),
                        style.lineBreakMode
                    );
                }
            }
            BrokenLine line;
            line.start = lineStart;
            line.lastInParagraph = lineEnd == contentsEnd;
            line.end = line.lastInParagraph ? paragraphEnd : lineEnd;
            line.contentEnd = storage->trimmedEnd(lineStart, lineEnd);
            line.paragraph = paragraphs.size() - 1;
            line.firstInParagraph = first;
            broken.push_back(line);
            lineStart = lineEnd;
            first = false;
        } while (lineStart < contentsEnd);
        start = paragraphEnd;
    }

    // Stack the lines into vertical line fragments: a line is as tall as its ascent, descent and
    // leading, scaled by the line height multiple and limited to the paragraph's line heights; the
    // line spacing follows every line, and paragraphs add their spacing after and before.
    const size_t count = broken.size();
    std::vector<LineMetrics> stacked(count);
    double top = 0;
    for (size_t index = 0; index < count; ++index) {
        const BrokenLine &line = broken[index];
        const auto &style = storage->attributesAt(line.start).paragraphStyle;
        if (index > 0 && line.firstInParagraph) {
            top += style.paragraphSpacingBefore;
        }
        LineMetrics &metric = stacked[index];
        storage->lineMetrics(line.start, line.contentEnd, metric);
        double height = metric.ascent + metric.descent + metric.leading;
        if (style.lineHeightMultiple > 0) {
            height *= style.lineHeightMultiple;
        }
        if (style.minimumLineHeight > 0) {
            height = std::max(height, style.minimumLineHeight);
        }
        if (style.maximumLineHeight > 0) {
            height = std::min(height, style.maximumLineHeight);
        }
        metric.baseline.y = top + height - metric.descent - metric.leading;
        top += height + style.lineSpacing;
        if (line.lastInParagraph) {
            top += style.paragraphSpacing;
        }
    }
    size_t visible = 0;
    for (size_t index = 0; index < count; ++index) {
        if (constraints.maximumNumberOfLines && visible == constraints.maximumNumberOfLines) {
            break;
        }
        if (visible > 0 &&
            stacked[index].baseline.y + stacked[index].descent > constraints.size.height + tolerance) {
            break;
        }
        ++visible;
    }
    const bool leftOver = broken[visible - 1].end < length;
    storage->overflowing = leftOver;
    for (size_t index = 0; index < visible; ++index) {
        const BrokenLine &line = broken[index];
        Paragraph &paragraph = paragraphs[line.paragraph];
        const auto &style = storage->attributesAt(line.start).paragraphStyle;
        const double indent = line.firstInParagraph ? style.firstLineHeadIndent : style.headIndent;
        const double flush = flushFactor(style.alignment);
        LineMetrics metric = stacked[index];
        metric.location = line.start;
        metric.length = line.end - line.start;
        std::vector<ShapedRun> runs;
        if (index + 1 < visible || !leftOver ||
            (!truncates(style.lineBreakMode) && style.lineBreakMode != LineBreakMode::Clipping)) {
            const bool wholeParagraph =
                line.firstInParagraph && line.lastInParagraph && line.contentEnd == paragraph.contentsEnd;
            if (wholeParagraph) {
                runs = std::move(paragraph.runs);
            } else {
                storage->appendRuns(runs, paragraph, line.start, line.contentEnd);
            }
            if (style.alignment == TextAlignment::Justified && !line.lastInParagraph) {
                storage->justify(runs, width - indent);
            }
            Line placed = storage->place(std::move(runs), true);
            const size_t spacesEnd = std::min(line.end, paragraph.contentsEnd);
            if (!wholeParagraph && line.contentEnd < spacesEnd) {
                storage->placeTrailingSpaces(paragraph, line.contentEnd, spacesEnd, placed);
            }
            metric.width = placed.width;
            metric.baseline.x = indent + std::max(0.0, width - indent - placed.width) * flush;
            storage->append(metric, std::move(placed));
            storage->overflowing |= metric.width > width + tolerance;
            continue;
        }
        // The last visible line shows the rest of its paragraph, clipped or truncated to the width.
        const size_t restEnd = std::max(paragraph.contentsEnd, line.start + 1);
        const double restWidth = storage->measure(line.start, paragraph.contentsEnd);
        const bool tailMarksHiddenText =
            style.lineBreakMode == LineBreakMode::TruncatingTail && paragraph.contentsEnd < length;
        const bool isTruncated =
            truncates(style.lineBreakMode) && (restWidth > width || tailMarksHiddenText);
        if (isTruncated) {
            runs = storage->truncate(
                paragraph,
                line.start,
                std::max(line.start, paragraph.contentsEnd),
                width,
                style.lineBreakMode,
                restWidth <= width
            );
        } else {
            storage->appendRuns(runs, paragraph, line.start, paragraph.contentsEnd);
        }
        Line placed = storage->place(std::move(runs), !isTruncated);
        storage->lineMetrics(line.start, restEnd, metric);
        metric.width = placed.width;
        metric.length = restEnd - line.start;
        metric.truncated = isTruncated;
        // A leading-aligned line keeps its indent; the others align the shown line in the width.
        metric.baseline.x = flush == 0 ? indent : std::max(0.0, width - placed.width) * flush;
        storage->append(metric, std::move(placed));
        storage->truncated = isTruncated;
        storage->overflowing |= metric.width > width + tolerance;
    }
    // A final paragraph separator starts an empty trailing line.
    const size_t limit = constraints.maximumNumberOfLines;
    if (!leftOver && isSeparator(text[length - 1]) && (limit == 0 || visible < limit)) {
        const auto &font = storage->attributesAt(length - 1).font;
        LineMetrics metric;
        metric.location = length;
        metric.ascent = font.ascender();
        metric.descent = -font.descender();
        metric.leading = font.leading();
        metric.baseline = {0, top + metric.ascent};
        if (metric.baseline.y + metric.descent <= constraints.size.height + tolerance) {
            storage->append(metric, {});
        } else {
            storage->overflowing = true;
        }
    }
    storage->positions = {};
    return std::shared_ptr<const TextLayout>(new TextLayout(std::move(storage)));
}

Size TextLayout::size() const {
    return storage_->size;
}

const std::vector<LineMetrics> &TextLayout::lines() const {
    return storage_->metrics;
}

bool TextLayout::isOverflowing() const {
    return storage_->overflowing;
}

bool TextLayout::isTruncated() const {
    return storage_->truncated;
}

size_t TextLayout::utf16Length() const {
    return storage_->text.size();
}

std::optional<HitTestResult> TextLayout::hitTest(Point point) const {
    storage_->requireOwner();
    if (!std::isfinite(point.x) || !std::isfinite(point.y) || storage_->metrics.empty()) {
        return std::nullopt;
    }
    size_t chosen = 0;
    double distance = INFINITY;
    for (size_t index = 0; index < storage_->metrics.size(); ++index) {
        const auto &line = storage_->metrics[index];
        const double top = line.baseline.y - line.ascent;
        const double bottom = line.baseline.y + line.descent;
        const double candidate = std::max({top - point.y, point.y - bottom, 0.0});
        if (candidate < distance) {
            chosen = index;
            distance = candidate;
        }
    }
    const auto &line = storage_->metrics[chosen];
    if (line.truncated) {
        return std::nullopt;
    }
    const double x = point.x - line.baseline.x;
    // The nearest edge of the character under the point.
    size_t offset = line.location;
    double nearest = INFINITY;
    for (const auto &cell : storage_->lines[chosen].cells) {
        const double away = std::max({cell.left - x, x - cell.right, 0.0});
        if (away < nearest) {
            nearest = away;
            offset = std::abs(x - cell.leading()) <= std::abs(x - cell.trailing()) ? cell.start : cell.end;
        }
    }
    return HitTestResult{offset, chosen, distance == 0 && x >= 0 && x <= line.width};
}

std::optional<CaretOffsets> TextLayout::caretOffsets(size_t lineIndex, size_t utf16Offset) const {
    storage_->requireOwner();
    if (lineIndex >= storage_->metrics.size() || !storage_->isGraphemeBoundary(utf16Offset)) {
        return std::nullopt;
    }
    const auto &line = storage_->metrics[lineIndex];
    if (line.truncated || utf16Offset < line.location || utf16Offset > line.location + line.length) {
        return std::nullopt;
    }
    const auto &cells = storage_->lines[lineIndex].cells;
    const double origin = line.baseline.x;
    if (cells.empty()) {
        return CaretOffsets{origin, origin};
    }
    // The first character that starts at or after the offset; the one before it ends there.
    const auto after = std::ranges::lower_bound(cells, utf16Offset, {}, &Cell::start);
    if (after == cells.end()) {
        const double end = cells.back().trailing();
        return CaretOffsets{origin + end, origin + end};
    }
    const double primary = after->leading();
    const double secondary = after == cells.begin() ? primary : (after - 1)->trailing();
    return CaretOffsets{origin + primary, origin + secondary};
}

bool TextLayout::isCreatingThread() const {
    return std::this_thread::get_id() == storage_->owner;
}

std::optional<PixelSize> TextLayout::canvasPixelSize(Size canvasSize, double scale) {
    return detail::canvasPixelSize(canvasSize, scale);
}

std::shared_ptr<const Bitmap> TextLayout::rasterize(Size canvasSize, double scale, Point offset) const {
    storage_->requireOwner();
    const auto pixels = detail::canvasPixelSize(canvasSize, scale);
    if (!pixels) {
        return nullptr;
    }
    return rasterize(canvasSize, scale, offset, {0, 0, pixels->width, pixels->height});
}

std::shared_ptr<const Bitmap>
TextLayout::rasterize(Size canvasSize, double scale, Point offset, PixelRect region) const {
    storage_->requireOwner();
    const auto pixels = detail::canvasPixelSize(canvasSize, scale);
    if (!pixels || !std::isfinite(offset.x) || !std::isfinite(offset.y) || region.width == 0 ||
        region.height == 0 || region.x > pixels->width || region.width > pixels->width - region.x ||
        region.y > pixels->height || region.height > pixels->height - region.y) {
        return nullptr;
    }
    const double width = static_cast<double>(region.width);
    const double height = static_cast<double>(region.height);
    if (width > detail::maximumBitmapExtent || height > detail::maximumBitmapExtent ||
        width * height > detail::maximumBitmapPixels) {
        return nullptr;
    }
    Target target{std::vector<uint8_t>(region.width * region.height * 4), region};
    // Only the lines whose ink can reach the region.
    const double regionTop = static_cast<double>(region.y) / scale;
    const double regionBottom = static_cast<double>(region.y + region.height) / scale;
    const double pad = 2 / scale;
    for (size_t index = 0; index < storage_->lines.size(); ++index) {
        const auto &line = storage_->lines[index];
        const auto &metric = storage_->metrics[index];
        const double baseline = offset.y + metric.baseline.y;
        if (baseline + line.inkBelow + pad < regionTop || baseline - line.inkAbove - pad > regionBottom) {
            continue;
        }
        storage_->draw(line, offset.x + metric.baseline.x, baseline, scale, target);
    }
    return std::make_shared<const Bitmap>(region.width, region.height, scale, std::move(target.pixels));
}
} // namespace typeset
