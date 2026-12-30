#include "Source/Application/Internal/DefaultWritingDirection.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>

namespace uiui::detail {
bool defaultWritingDirectionIsRightToLeft() {
    // The order in which the C library picks the locale of messages.
    for (const char *variable : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char *value = std::getenv(variable);
        if (!value || !*value) {
            continue;
        }
        const std::string_view locale(value);
        const auto language = locale.substr(0, locale.find_first_of("_.@"));
        constexpr std::array<std::string_view, 11> rightToLeft{
            "ar", "ckb", "dv", "fa", "he", "iw", "ps", "sd", "ug", "ur", "yi"
        };
        return std::ranges::find(rightToLeft, language) != rightToLeft.end();
    }
    return false;
}
} // namespace uiui::detail
