//
//  Typeset's Linux backend.
//

#pragma once

#include "Typeset/Font.h"
#include "Typeset/Platform/Linux/FontFace.h"
#include <memory>
#include <optional>

namespace typeset {
// A Fontconfig request with the faces it resolved to when the font was made.
struct Font::Storage {
    double pointSize = 17;
    FontWeight weight = FontWeight::Regular;
    detail::freetype::FaceRequest request;
    std::optional<double> leading;
    // Digits of one width (the `tnum` feature).
    bool tabularFigures = false;
    std::shared_ptr<const detail::freetype::FaceSet> faces;

    // A font of this storage, for the functions below.
    static Font font(std::shared_ptr<const Storage> storage) {
        return Font(std::move(storage));
    }
};

namespace detail::freetype {
// The storage of a font, which `platformFont()` exposes.
inline const Font::Storage &linuxFont(const Font &font) {
    return *static_cast<const Font::Storage *>(font.platformFont());
}

// The same font with digits of one width, for values that change in place such as clocks and
// percentages. Sizes, weights and italics made from it keep them.
Font withTabularFigures(const Font &font);

// The system's fixed-width font.
Font monospacedSystemFont(double pointSize, FontWeight weight = FontWeight::Regular);
} // namespace detail::freetype
} // namespace typeset
