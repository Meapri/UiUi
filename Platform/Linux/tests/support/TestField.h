#pragma once

#include "UiUiLinux/TextInputClient.h"
#include <algorithm>
#include <string>

namespace uiui::wayland::testing {

// The smallest text field: one line, a caret, no selection.
class TestField : public TextInputClient {
    public:
    std::string text;
    std::string preedit;
    size_t caret = 0;

    TextInputState textInputState() const override {
        const auto position = static_cast<uint32_t>(caret);
        return {
            .surrounding = TextInputState::Surrounding{text, position, position},
            .cursorRectangle = {20 + 8.0 * static_cast<double>(caret), 20, 1, 18},
        };
    }

    void setPreedit(std::string_view value, std::optional<std::pair<uint32_t, uint32_t>>) override {
        preedit = value;
    }

    void commitText(std::string_view value) override {
        text.insert(caret, value);
        caret += value.size();
    }

    void deleteSurroundingText(uint32_t before, uint32_t after) override {
        const size_t begin = caret - std::min<size_t>(before, caret);
        text.erase(begin, caret - begin + after);
        caret = begin;
    }

    void deleteBackward() {
        size_t begin = caret;
        while (begin > 0 && (static_cast<unsigned char>(text[--begin]) & 0xC0) == 0x80) {
        }
        text.erase(begin, caret - begin);
        caret = begin;
    }
};

} // namespace uiui::wayland::testing
