#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

// Card records of lumen_glass_surface_v1.replace: eight little-endian words, as in the compositor plugin's
// compositor/DESIGN.hpp. Free of Wayland so tests can check it alone.
namespace uiui::wayland {

// The values are lumen_glass_surface_v1.profile's.
enum class GlassProfile : uint32_t { Clear = 0, Regular = 1, Sheet = 2 };

// The ink drawn on the glass; the compositor guards contrast for it.
enum class GlassInk : uint32_t { Neutral = 0, Light = 1, Dark = 2 };

struct GlassCard {
    // Nonzero, unique on the surface and stable while the card lives.
    uint32_t id = 0;
    // Surface-local points.
    double x = 0;
    double y = 0;
    double width = 0;
    double height = 0;
    double cornerRadius = 0;
    // The exponent of the corner's superellipse, 2 (a circle) to 8. Unset is the profile's: 2 for Clear,
    // else 4.
    std::optional<double> cornerPower;
    GlassProfile profile = GlassProfile::Regular;
    GlassInk ink = GlassInk::Neutral;
    // Fades the glass without rebuilding it. At or below 0.01 the card is left out.
    double opacity = 1;
    bool operator==(const GlassCard &) const = default;
};

namespace glasswire {
inline constexpr std::size_t maxCards = 64;
inline constexpr std::size_t cardBytes = 32;
inline constexpr double maxExtent = 32'768;
// Cards at or below it are left out.
inline constexpr double minimumOpacity = 0.01;

using Words = std::array<uint32_t, 8>;

inline int32_t fixed(double value) {
    return static_cast<int32_t>(std::lround(value * 256.0));
}

// Word 7: ink in bits 0..7, 255 * (1 - opacity) in bits 8..15, clamped to 254.
inline uint32_t styleWord(GlassInk ink, double opacity) {
    const long inverse = std::lround((1.0 - std::clamp(opacity, 0.0, 1.0)) * 255.0);
    return static_cast<uint32_t>(ink) | static_cast<uint32_t>(std::min(inverse, 254L)) << 8;
}

// nullopt for a card the compositor would refuse; one bad card would refuse the whole list.
inline std::optional<Words> encode(const GlassCard &card) {
    for (const double value : {card.x, card.y, card.width, card.height, card.cornerRadius}) {
        if (!std::isfinite(value) || std::abs(value) > maxExtent) {
            return std::nullopt;
        }
    }
    if (card.id == 0 || !(card.opacity > minimumOpacity) || card.profile > GlassProfile::Sheet ||
        card.ink > GlassInk::Dark) {
        return std::nullopt;
    }
    const int32_t width = fixed(card.width);
    const int32_t height = fixed(card.height);
    if (width <= 0 || height <= 0) {
        return std::nullopt;
    }
    const int32_t radius = std::clamp(fixed(card.cornerRadius), 0, std::min(width, height) / 2);
    const double power = card.cornerPower.value_or(card.profile == GlassProfile::Clear ? 2 : 4);
    if (!(power == 0 || (power >= 2 && power <= 8))) {
        return std::nullopt;
    }
    return Words{
        card.id,
        static_cast<uint32_t>(fixed(card.x)),
        static_cast<uint32_t>(fixed(card.y)),
        static_cast<uint32_t>(width),
        static_cast<uint32_t>(height),
        static_cast<uint32_t>(radius),
        static_cast<uint32_t>(fixed(power)),
        styleWord(card.ink, card.opacity),
    };
}

inline void store(const Words &words, uint8_t *out) {
    for (const uint32_t word : words) {
        for (int shift = 0; shift < 32; shift += 8) {
            *out++ = static_cast<uint8_t>(word >> shift);
        }
    }
}
} // namespace glasswire
} // namespace uiui::wayland
