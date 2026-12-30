#pragma once

#include "UiUi/Images/Image.h"
#include "UiUi/Text/Font/Font.h"
#include "UiUi/Views/View/EdgeInsets.h"
#include "UiUi/Views/View/View.h"
#include "UiUiLinux/TextInputClient.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace uiui {
class ImageView;
class Label;

// A single line of editable text in a LinuxHost: a search field, a prompt, a name.
//
//     auto search = std::make_shared<LinuxTextField>();
//     search->setPlaceholder("앱 검색");
//     search->setLeadingImage(Image::systemNamed("magnifyingglass"));
//     search->setOnChange([](LinuxTextField &field) { filter(field.displayText()); });
//     search->setOnSubmit([](LinuxTextField &) { launchFirst(); });
//     parent->addSubview(search);
//     search->becomeFirstResponder();
//
// It draws no background: set a color and a corner radius, or put it into a glass VisualEffectView.
//
// Hangul comes from the input method (text-input-v3) as an underlined preedit. A composition the user walks
// away from, by a click or by leaving the window, stays as text.
//
// The mouse places the caret, drags a selection, and selects a word or everything with two or three clicks.
// Left, Right, Home and End move the caret, with Shift extending the selection and Control going by words.
//
// The caret blinks only while key presses reach the field, and stands still after ten seconds without
// input: from then on a focused field costs nothing. All offsets are UTF-8 bytes.
class LinuxTextField final : public View, public wayland::TextInputClient {
    public:
    using Handler = std::function<void(LinuxTextField &)>;

    LinuxTextField();
    ~LinuxTextField() override;

    // The committed text. Setting it puts the caret at the end and ends a composition; it does not call the
    // change handler.
    const std::string &text() const {
        return text_;
    }

    void setText(std::string text);

    // The text on screen, with the syllable being composed: what a search should look for.
    std::string displayText() const;

    const std::string &preedit() const {
        return preedit_;
    }

    void setPlaceholder(std::string placeholder);
    void setFont(Font font);
    void setTextColor(Color color);
    // Without one, the system's placeholder color. Over glass that is hard to read.
    void setPlaceholderColor(std::optional<Color> color);
    // A symbol before the text, drawn in the secondary label color.
    void setLeadingImage(std::shared_ptr<const Image> image);
    // Around the image and the text. 14 points at the sides by default.
    void setContentInsets(EdgeInsets insets);
    void setPurpose(wayland::TextInputState::Purpose purpose);

    // The caret, and the other end of the selection; equal without one.
    size_t caret() const {
        return caret_;
    }

    size_t anchor() const {
        return anchor_;
    }

    void setSelection(size_t anchor, size_t caret);
    void selectAll();

    // The text on screen changed by typing. Runs from the event loop, once for all that one key did.
    void setOnChange(Handler handler);
    // Return, and Escape. Without a handler the key goes on to the scene.
    void setOnSubmit(Handler handler);
    void setOnCancel(Handler handler);

    // Whether key presses reach the field.
    bool isActive() const {
        return loop_ != nullptr;
    }

    bool isCaretBlinking() const;

    // The caret in the field's coordinates.
    ipr::Rect caretRect() const;

    bool canBecomeFirstResponder() const override {
        return true;
    }

    void touchesBegan(const Touches &touches, const Event &event) override;
    void touchesMoved(const Touches &touches, const Event &event) override;
    void touchesEnded(const Touches &touches, const Event &event) override;
    void touchesCancelled(const Touches &touches, const Event &event) override;

    // As wide as offered, and the height of the text with the insets.
    ipr::Size sizeThatFits(ipr::Size availableSize) const override;

    // wayland::TextInputClient
    wayland::TextInputState textInputState() const override;
    void setPreedit(std::string_view text, std::optional<std::pair<uint32_t, uint32_t>> caret) override;
    void commitText(std::string_view text) override;
    void deleteSurroundingText(uint32_t before, uint32_t after) override;
    void endComposition() override;
    void textInputDidBecomeActive(wayland::EventLoop &loop) override;
    void textInputDidResignActive() override;
    bool handleTextKey(const wayland::KeyInput &key) override;

    protected:
    void layoutSubviews() override;
    void traitCollectionDidChange(const TraitCollection &previous) override;
    void tintColorDidChange() override;

    private:
    struct Parts;
    struct Line;

    enum class Step { Character, Word, Line };

    bool hasSelection() const {
        return caret_ != anchor_;
    }

    const Line &line() const;
    ipr::Rect textRect() const;
    ipr::Rect caretRectInText() const;
    // Boundaries in the committed text, while nothing is being composed.
    size_t boundaryBefore(size_t offset, Step step) const;
    size_t boundaryAfter(size_t offset, Step step) const;
    std::pair<size_t, size_t> unitAt(double x) const;
    void moveCaret(size_t offset, bool extends);
    void erase(size_t begin, size_t end);
    void eraseSelection();
    void placeCaret(const Touches &touches, const Event &event, bool begins);

    void contentDidChange();
    void displayedTextDidChange();
    void notifyChange();
    void updateColors();
    // Shows the caret at once and starts its blinking over.
    void wakeCaret();
    void blink();
    void updateCaretVisibility();
    bool isVisibleOnScreen() const;

    std::string text_;
    std::string preedit_;
    std::optional<std::pair<uint32_t, uint32_t>> preeditCaret_;
    size_t caret_ = 0;
    size_t anchor_ = 0;
    wayland::TextInputState::Purpose purpose_ = wayland::TextInputState::Purpose::Normal;
    Font font_;
    Color textColor_;
    EdgeInsets insets_{0, 14, 0, 14};
    Handler onChange_;
    Handler onSubmit_;
    Handler onCancel_;

    std::unique_ptr<Parts> parts_;
    mutable std::unique_ptr<Line> line_;
    double scroll_ = 0;
    // What a drag extends: the word or line first selected.
    std::pair<size_t, size_t> dragged_;
    Step dragStep_ = Step::Character;
    unsigned clicks_ = 0;
    double clickX_ = 0;

    wayland::EventLoop *loop_ = nullptr;
    bool caretOn_ = false;
    double lastActivity_ = 0;
    bool changePending_ = false;
};

} // namespace uiui
