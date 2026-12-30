#pragma once

#include "UiUiLinux/Geometry.h"
#include "UiUiLinux/InputEvents.h"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace uiui::wayland {

class EventLoop;

// What an input method needs to know about the focused text. Offsets count UTF-8 bytes.
struct TextInputState {
    struct Surrounding {
        // Committed text only, without the preedit. Any length: the host sends the part around the cursor.
        std::string text;
        uint32_t cursor = 0;
        // Equal to `cursor` without a selection.
        uint32_t anchor = 0;
        bool operator==(const Surrounding &) const = default;
    };

    // The values are zwp_text_input_v3.content_purpose's.
    enum class Purpose : uint32_t {
        Normal = 0,
        Digits = 2,
        Number = 3,
        Phone = 4,
        URL = 5,
        Email = 6,
        Password = 8,
        PIN = 9,
        Terminal = 13,
    };

    // Unset when the view cannot report its text; hanja conversion of committed words then is unavailable.
    std::optional<Surrounding> surrounding;
    // The caret in surface coordinates: where the hanja bar opens.
    Rect cursorRectangle;
    Purpose purpose = Purpose::Normal;
    bool multiline = false;
    bool operator==(const TextInputState &) const = default;
};

// A view that edits text. A UiUi responder that also derives from this gets input-method text whenever it is
// the first responder (LinuxHost). Calls arrive in the order text-input-v3 defines for one `done` event:
// the old preedit is gone, then deleteSurroundingText, commitText, setPreedit.
class TextInputClient {
    public:
    virtual ~TextInputClient() = default;
    virtual TextInputState textInputState() const = 0;

    // Replaces the uncommitted text at the caret; empty removes it. The caret range is in bytes of `text`,
    // unset when the input method hides the caret. Preedit replaces a selection.
    virtual void setPreedit(std::string_view text, std::optional<std::pair<uint32_t, uint32_t>> caret) = 0;

    // Inserts at the caret, replacing a selection. Also receives text from plain key presses.
    virtual void commitText(std::string_view text) = 0;

    // Removes bytes before and after the caret, never splitting a code point.
    virtual void deleteSurroundingText(uint32_t before, uint32_t after) = 0;

    // The input method went away in the middle of a composition (the window lost the focus) and will not
    // commit it. Drops the preedit; a view that keeps the unfinished syllable commits it instead.
    virtual void endComposition() {
        setPreedit({}, std::nullopt);
    }

    // ---- From LinuxHost only ----

    // Whether key presses reach this client: it is the first responder, and its surface is shown and has the
    // keyboard. This is when a caret blinks. The loop, for its timer, stays valid until the client resigns.
    virtual void textInputDidBecomeActive(EventLoop &) {}

    virtual void textInputDidResignActive() {}

    // A key the input method passed on, before the scene sees it, with its keysym (Home, Delete) and
    // modifiers. Returning true consumes it. Its text otherwise arrives through commitText.
    virtual bool handleTextKey(const KeyInput &) {
        return false;
    }
};

} // namespace uiui::wayland
