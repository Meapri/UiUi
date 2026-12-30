#pragma once

#include "UiUi/Images/Image.h"
#include <cstdint>
#include <memory>
#include <span>

namespace uiui {

// An SVG drawn sharply for one display scale, fitted into `size` points with its proportions kept.
// Image::fromData also reads SVG, but only at the file's own size. nullptr when the data is not an SVG.
std::shared_ptr<const Image> svgImage(std::span<const uint8_t> data, ipr::Size size, double displayScale);

} // namespace uiui
