//
//  UiUi's Linux system symbols.
//

#pragma once

#include <cstdint>
#include <span>

namespace uiui::detail {
// The bundled symbols as a resource archive in static storage. The Linux resource location returns
// it from `platformEmbeddedResource("UiUi.resources")`, where `Image::systemNamed` finds it:
//
//     std::span<const uint8_t> platformEmbeddedResource(std::string_view name) {
//         return name == "UiUi.resources" ? linuxSystemResourceArchive() : std::span<const uint8_t>{};
//     }
std::span<const uint8_t> linuxSystemResourceArchive();
} // namespace uiui::detail
