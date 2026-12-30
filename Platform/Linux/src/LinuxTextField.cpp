#include "UiUiLinux/LinuxTextField.h"
#include "UiUi/Application/Window.h"
#include "UiUi/Text/StringLayout/StringLayout.h"
#include "UiUi/Views/ImageView/ImageView.h"
#include "UiUi/Views/Label/Label.h"
#include "UiUiLinux/EventLoop.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace uiui {
namespace {
constexpr double kCaretWidth = 2;
constexpr double kImagePadding = 8;
constexpr double kClickDistance = 5;
constexpr auto kBlinkInterval = std::chrono::milliseconds(530);
// As GTK does: a caret nobody types at stops waking the process.
constexpr double kBlinkDuration = 10;

bool isContinuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}

size_t floorToCharacter(std::string_view text, size_t offset) {
    offset = std::min(offset, text.size());
    while (offset > 0 && offset < text.size() && isContinuation(text[offset])) {
        --offset;
    }
    return offset;
}

size_t ceilToCharacter(std::string_view text, size_t offset) {
    offset = std::min(offset, text.size());
    while (offset < text.size() && isContinuation(text[offset])) {
        ++offset;
    }
    return offset;
}

// Text layouts count UTF-16 units: a four-byte character is two of them, every other is one.
size_t toUtf16(std::string_view text, size_t offset) {
    size_t units = 0;
    for (const char byte : text.substr(0, offset)) {
        units += isContinuation(byte) ? 0 : static_cast<unsigned char>(byte) >= 0xF0 ? 2 : 1;
    }
    return units;
}

size_t fromUtf16(std::string_view text, size_t units) {
    size_t offset = 0;
    while (offset < text.size() && units > 0) {
        const size_t width = static_cast<unsigned char>(text[offset]) >= 0xF0 ? 2 : 1;
        units -= std::min(units, width);
        offset = ceilToCharacter(text, offset + 1);
    }
    return offset;
}

enum class CharacterClass { Space, Punctuation, Word };

CharacterClass classAt(std::string_view text, size_t offset) {
    const auto byte = static_cast<unsigned char>(text[offset]);
    if (byte == ' ' || text.substr(offset, 2) == "\u00A0" || text.substr(offset, 3) == "\u3000") {
        return CharacterClass::Space;
    }
    const bool isWord = byte >= 0x80 || byte == '_' || (byte >= '0' && byte <= '9') ||
                        ((byte | 0x20) >= 'a' && (byte | 0x20) <= 'z');
    return isWord ? CharacterClass::Word : CharacterClass::Punctuation;
}

// One line: what breaks lines becomes a space, and other control characters go.
std::string singleLine(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (size_t index = 0; index < text.size(); ++index) {
        const auto byte = static_cast<unsigned char>(text[index]);
        if (byte == '\r' && index + 1 < text.size() && text[index + 1] == '\n') {
            continue;
        }
        if (byte == '\n' || byte == '\r' || byte == '\t') {
            result += ' ';
        } else if (byte >= 0x20 && byte != 0x7F) {
            result += text[index];
        }
    }
    return result;
}
} // namespace

// The views, in drawing order.
struct LinuxTextField::Parts {
    std::shared_ptr<ImageView> image = std::make_shared<ImageView>();
    // Cuts off text scrolled out of the field.
    std::shared_ptr<View> clip = std::make_shared<View>();
    std::shared_ptr<View> selection = std::make_shared<View>();
    std::shared_ptr<Label> placeholder = std::make_shared<Label>();
    std::shared_ptr<Label> label = std::make_shared<Label>();
    std::shared_ptr<View> underline = std::make_shared<View>();
    std::shared_ptr<View> caret = std::make_shared<View>();
    std::unique_ptr<wayland::Timer> blinkTimer;
    bool attached = false;
};

// The displayed text laid out, for measuring; the label draws the same string in the same font.
struct LinuxTextField::Line {
    std::string text;
    std::shared_ptr<const StringLayout> layout;
    double width = 0;
    double ascent = 0;
    mutable std::optional<size_t> cachedCaretOffset;
    mutable std::optional<double> cachedCaretX;

    // The caret's position at an offset; nothing inside a composed character.
    std::optional<double> caretX(size_t offset) const {
        if (text.empty() || !layout) {
            return 0;
        }
        if (cachedCaretOffset && *cachedCaretOffset == offset) {
            return cachedCaretX;
        }
        const auto offsets = layout->typesetLayout().caretOffsets(0, toUtf16(text, offset));
        const auto result = offsets ? std::optional(offsets->primary) : std::nullopt;
        cachedCaretOffset = offset;
        cachedCaretX = result;
        return result;
    }

    double x(size_t offset) const {
        return caretX(offset).value_or(width);
    }

    size_t offsetAt(double x) const {
        if (text.empty() || !layout) {
            return 0;
        }
        const auto hit = layout->typesetLayout().hitTest({x, ascent});
        return hit ? fromUtf16(text, hit->utf16Offset) : text.size();
    }
};

LinuxTextField::LinuxTextField() : textColor_(Color::label()), parts_(std::make_unique<Parts>()) {
    auto &parts = *parts_;
    parts.clip->setClipsToBounds(true);
    parts.image->setTintColor(Color::secondaryLabel());
    parts.image->setContentGravity(ipr::ContentGravity::ResizeAspect);
    setPlaceholderColor(std::nullopt);
    parts.label->setLineBreakMode(LineBreakMode::Clipping);
    parts.caret->layer()->setCornerRadius(kCaretWidth / 2);
    for (const auto &view : std::initializer_list<std::shared_ptr<View>>{parts.image, parts.clip}) {
        view->setUserInteractionEnabled(false);
    }
    for (const auto &view : {parts.selection, parts.underline, parts.caret}) {
        view->setHidden(true);
    }
    parts.image->setHidden(true);
    setFont(Font::systemFont(17));
}

LinuxTextField::~LinuxTextField() = default;

// ---- Configuration ----

void LinuxTextField::setText(std::string text) {
    preedit_.clear();
    preeditCaret_.reset();
    text_ = singleLine(text);
    caret_ = anchor_ = text_.size();
    contentDidChange();
}

std::string LinuxTextField::displayText() const {
    return preedit_.empty() ? text_ : text_.substr(0, caret_) + preedit_ + text_.substr(caret_);
}

void LinuxTextField::setPlaceholder(std::string placeholder) {
    parts_->placeholder->setText(std::move(placeholder));
}

void LinuxTextField::setFont(Font font) {
    font_ = std::move(font);
    parts_->placeholder->setFont(font_);
    parts_->label->setFont(font_);
    line_.reset();
    setNeedsLayout();
}

void LinuxTextField::setTextColor(Color color) {
    textColor_ = std::move(color);
    parts_->label->setTextColor(textColor_);
}

void LinuxTextField::setPlaceholderColor(std::optional<Color> color) {
    parts_->placeholder->setTextColor(color ? std::move(*color) : Color::placeholderText());
}

void LinuxTextField::setLeadingImage(std::shared_ptr<const Image> image) {
    parts_->image->setHidden(!image);
    parts_->image->setImage(std::move(image));
    setNeedsLayout();
}

void LinuxTextField::setContentInsets(EdgeInsets insets) {
    insets_ = insets;
    setNeedsLayout();
}

void LinuxTextField::setPurpose(wayland::TextInputState::Purpose purpose) {
    purpose_ = purpose;
}

void LinuxTextField::setOnChange(Handler handler) {
    onChange_ = std::move(handler);
}

void LinuxTextField::setOnSubmit(Handler handler) {
    onSubmit_ = std::move(handler);
}

void LinuxTextField::setOnCancel(Handler handler) {
    onCancel_ = std::move(handler);
}

// ---- Geometry ----

const LinuxTextField::Line &LinuxTextField::line() const {
    if (!line_) {
        line_ = std::make_unique<Line>();
        line_->text = displayText();
        TextAttributes attributes;
        attributes.font = font_;
        line_->layout = StringLayout::create(AttributedString(line_->text, attributes), traitCollection());
        if (line_->layout && !line_->layout->lines().empty()) {
            line_->width = line_->layout->lines().front().width;
            line_->ascent = line_->layout->lines().front().baseline.y;
        }
        // A line's width leaves out trailing spaces, which the caret stands behind.
        line_->width = std::max(line_->width, line_->caretX(line_->text.size()).value_or(0));
    }
    return *line_;
}

ipr::Rect LinuxTextField::textRect() const {
    const auto size = bounds().size;
    double left = insets_.left;
    if (const auto &image = parts_->image->image()) {
        left += image->size().width + kImagePadding;
    }
    const double height = std::ceil(font_.lineHeight());
    const double free = size.height - insets_.top - insets_.bottom - height;
    return {left, insets_.top + free / 2, std::max(0.0, size.width - left - insets_.right), height};
}

// Relative to the start of the text, before scrolling.
ipr::Rect LinuxTextField::caretRectInText() const {
    size_t offset = caret_;
    if (!preedit_.empty()) {
        offset += preeditCaret_ ? preeditCaret_->second : preedit_.size();
    }
    const auto &current = line();
    return {current.x(ceilToCharacter(current.text, offset)), 0, kCaretWidth, std::ceil(font_.lineHeight())};
}

ipr::Rect LinuxTextField::caretRect() const {
    const auto area = textRect();
    const auto caret = caretRectInText();
    return {area.origin.x + caret.origin.x - scroll_, area.origin.y, caret.size.width, caret.size.height};
}

ipr::Size LinuxTextField::sizeThatFits(ipr::Size availableSize) const {
    return {availableSize.width, std::ceil(font_.lineHeight()) + insets_.top + insets_.bottom + 16};
}

size_t LinuxTextField::boundaryBefore(size_t offset, Step step) const {
    if (step == Step::Line || offset == 0) {
        return 0;
    }
    const auto previous = [&](size_t from) {
        do {
            from = floorToCharacter(text_, from - 1);
        } while (from > 0 && !line().caretX(from));
        return from;
    };
    if (step == Step::Character) {
        return previous(offset);
    }
    size_t result = offset;
    while (result > 0 && classAt(text_, floorToCharacter(text_, result - 1)) == CharacterClass::Space) {
        result = previous(result);
    }
    if (result > 0) {
        const auto kind = classAt(text_, floorToCharacter(text_, result - 1));
        while (result > 0 && classAt(text_, floorToCharacter(text_, result - 1)) == kind) {
            result = previous(result);
        }
    }
    return result;
}

size_t LinuxTextField::boundaryAfter(size_t offset, Step step) const {
    if (step == Step::Line || offset >= text_.size()) {
        return text_.size();
    }
    const auto next = [&](size_t from) {
        do {
            from = ceilToCharacter(text_, from + 1);
        } while (from < text_.size() && !line().caretX(from));
        return from;
    };
    if (step == Step::Character) {
        return next(offset);
    }
    size_t result = offset;
    while (result < text_.size() && classAt(text_, result) == CharacterClass::Space) {
        result = next(result);
    }
    if (result < text_.size()) {
        const auto kind = classAt(text_, result);
        while (result < text_.size() && classAt(text_, result) == kind) {
            result = next(result);
        }
    }
    return result;
}

// What a click there means: a caret position, or the word or line under the pointer.
std::pair<size_t, size_t> LinuxTextField::unitAt(double x) const {
    if (dragStep_ == Step::Line || text_.empty()) {
        return {0, text_.size()};
    }
    const double inText = x - textRect().origin.x + scroll_;
    const size_t nearest = line().offsetAt(inText);
    if (dragStep_ == Step::Character) {
        return {nearest, nearest};
    }
    // The nearest boundary can be the far side of the character under the pointer.
    size_t begin = nearest == text_.size() || (nearest > 0 && inText < line().x(nearest))
                       ? boundaryBefore(nearest, Step::Character)
                       : nearest;
    const auto kind = classAt(text_, begin);
    size_t end = begin;
    while (end < text_.size() && classAt(text_, end) == kind) {
        end = boundaryAfter(end, Step::Character);
    }
    while (begin > 0 && classAt(text_, floorToCharacter(text_, begin - 1)) == kind) {
        begin = boundaryBefore(begin, Step::Character);
    }
    return {begin, end};
}

// ---- Editing ----

void LinuxTextField::setSelection(size_t anchor, size_t caret) {
    const bool hadPreedit = !preedit_.empty();
    endComposition();
    const size_t nextAnchor = floorToCharacter(text_, anchor);
    const size_t nextCaret = floorToCharacter(text_, caret);
    if (hadPreedit || anchor_ != nextAnchor || caret_ != nextCaret) {
        anchor_ = nextAnchor;
        caret_ = nextCaret;
        setNeedsLayout();
    }
    wakeCaret();
}

void LinuxTextField::selectAll() {
    endComposition();
    setSelection(0, text_.size());
}

void LinuxTextField::moveCaret(size_t offset, bool extends) {
    setSelection(extends ? anchor_ : offset, offset);
}

void LinuxTextField::erase(size_t begin, size_t end) {
    text_.erase(begin, end - begin);
    caret_ = anchor_ = begin;
}

void LinuxTextField::eraseSelection() {
    if (hasSelection()) {
        erase(std::min(anchor_, caret_), std::max(anchor_, caret_));
    }
}

void LinuxTextField::contentDidChange() {
    line_.reset();
    setNeedsLayout();
    wakeCaret();
}

void LinuxTextField::displayedTextDidChange() {
    contentDidChange();
    if (changePending_ || !onChange_) {
        return;
    }
    // One key can end a syllable and begin another: three calls of the input method, and one change.
    changePending_ = true;
    if (!loop_) {
        notifyChange();
        return;
    }
    loop_->post([weak = weak_from_this()] {
        if (const auto view = weak.lock()) {
            static_cast<LinuxTextField &>(*view).notifyChange();
        }
    });
}

void LinuxTextField::notifyChange() {
    if (std::exchange(changePending_, false) && onChange_) {
        // The handler may replace itself.
        const auto handler = onChange_;
        handler(*this);
    }
}

// ---- wayland::TextInputClient ----

wayland::TextInputState LinuxTextField::textInputState() const {
    wayland::TextInputState state;
    state.surrounding = wayland::TextInputState::Surrounding{
        text_, static_cast<uint32_t>(caret_), static_cast<uint32_t>(anchor_)
    };
    state.purpose = purpose_;
    const auto caret = caretRect();
    if (const auto origin = convertPointToView(caret.origin, window())) {
        state.cursorRectangle = {origin->x, origin->y, caret.size.width, caret.size.height};
    }
    return state;
}

void LinuxTextField::setPreedit(
    std::string_view text, std::optional<std::pair<uint32_t, uint32_t>> caret
) {
    if (text.empty() && preedit_.empty()) {
        return;
    }
    if (!text.empty()) {
        eraseSelection();
    }
    preedit_ = singleLine(text);
    preeditCaret_ = caret;
    displayedTextDidChange();
}

void LinuxTextField::commitText(std::string_view text) {
    const auto inserted = singleLine(text);
    if (inserted.empty() && preedit_.empty()) {
        return;
    }
    preedit_.clear();
    preeditCaret_.reset();
    eraseSelection();
    text_.insert(caret_, inserted);
    caret_ = anchor_ = caret_ + inserted.size();
    displayedTextDidChange();
}

void LinuxTextField::deleteSurroundingText(uint32_t before, uint32_t after) {
    const size_t low = std::min(anchor_, caret_);
    const size_t high = std::max(anchor_, caret_);
    const size_t end = ceilToCharacter(text_, high + std::min<size_t>(after, text_.size() - high));
    const size_t begin = floorToCharacter(text_, low - std::min<size_t>(before, low));
    if (begin == low && end == high) {
        return;
    }
    text_.erase(high, end - high);
    text_.erase(begin, low - begin);
    anchor_ -= low - begin;
    caret_ -= low - begin;
    displayedTextDidChange();
}

void LinuxTextField::endComposition() {
    if (!preedit_.empty()) {
        commitText(std::string(preedit_));
    }
}

void LinuxTextField::textInputDidBecomeActive(wayland::EventLoop &loop) {
    loop_ = &loop;
    parts_->blinkTimer = std::make_unique<wayland::Timer>(loop, [this] { blink(); });
    wakeCaret();
    setNeedsLayout();
}

void LinuxTextField::textInputDidResignActive() {
    endComposition();
    parts_->blinkTimer.reset();
    loop_ = nullptr;
    caretOn_ = false;
    updateCaretVisibility();
}

bool LinuxTextField::handleTextKey(const wayland::KeyInput &key) {
    if (!key.pressed || (key.modifiers & (wayland::ModifierAlt | wayland::ModifierLogo))) {
        return false;
    }
    const bool shift = key.modifiers & wayland::ModifierShift;
    const bool control = key.modifiers & wayland::ModifierControl;
    const Step step = control ? Step::Word : Step::Character;
    const auto call = [this](const Handler &handler) {
        if (!handler) {
            return false;
        }
        endComposition();
        // What was typed before Return comes first.
        notifyChange();
        const auto copy = handler;
        copy(*this);
        return true;
    };
    switch (key.keysym) {
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            return call(onSubmit_);
        case XKB_KEY_Escape:
            return call(onCancel_);
        case XKB_KEY_BackSpace:
        case XKB_KEY_Delete:
        case XKB_KEY_KP_Delete: {
            endComposition();
            const size_t length = text_.size();
            if (hasSelection()) {
                eraseSelection();
            } else if (key.keysym == XKB_KEY_BackSpace) {
                erase(boundaryBefore(caret_, step), caret_);
            } else {
                erase(caret_, boundaryAfter(caret_, step));
            }
            if (text_.size() != length) {
                displayedTextDidChange();
            }
            return true;
        }
        case XKB_KEY_Left:
        case XKB_KEY_KP_Left:
            endComposition();
            moveCaret(
                hasSelection() && !shift && !control ? std::min(anchor_, caret_)
                                                     : boundaryBefore(caret_, step),
                shift
            );
            return true;
        case XKB_KEY_Right:
        case XKB_KEY_KP_Right:
            endComposition();
            moveCaret(
                hasSelection() && !shift && !control ? std::max(anchor_, caret_)
                                                     : boundaryAfter(caret_, step),
                shift
            );
            return true;
        case XKB_KEY_Home:
        case XKB_KEY_KP_Home:
            endComposition();
            moveCaret(0, shift);
            return true;
        case XKB_KEY_End:
        case XKB_KEY_KP_End:
            endComposition();
            moveCaret(text_.size(), shift);
            return true;
        case XKB_KEY_a:
        case XKB_KEY_A:
            if (control) {
                selectAll();
            }
            return control;
        default:
            return false;
    }
}

// ---- Pointer ----

void LinuxTextField::placeCaret(const Touches &touches, const Event &event, bool begins) {
    const auto touch = touches.empty() ? nullptr : touches.front();
    const auto location = touch ? touch->locationInView(shared_from_this()) : std::nullopt;
    if (!location) {
        return;
    }
    if (begins) {
        endComposition();
        const bool shift = static_cast<uint32_t>(event.modifierFlags()) & wayland::ModifierShift;
        // Taps are counted for fingers, 45 points apart. Another letter is another click.
        const bool repeats = !shift && touch->tapCount() > 1 && std::abs(location->x - clickX_) <= kClickDistance;
        clicks_ = repeats ? clicks_ + 1 : 1;
        clickX_ = location->x;
        dragStep_ = clicks_ >= 3 ? Step::Line : clicks_ == 2 ? Step::Word : Step::Character;
        dragged_ = shift ? std::pair{anchor_, anchor_} : unitAt(location->x);
    }
    const auto unit = unitAt(location->x);
    if (unit.first < dragged_.first) {
        setSelection(dragged_.second, unit.first);
    } else {
        setSelection(dragged_.first, std::max(dragged_.second, unit.second));
    }
}

void LinuxTextField::touchesBegan(const Touches &touches, const Event &event) {
    becomeFirstResponder();
    placeCaret(touches, event, true);
}

void LinuxTextField::touchesMoved(const Touches &touches, const Event &event) {
    placeCaret(touches, event, false);
}

void LinuxTextField::touchesEnded(const Touches &, const Event &) {}

void LinuxTextField::touchesCancelled(const Touches &, const Event &) {}

// ---- Appearance ----

void LinuxTextField::layoutSubviews() {
    auto &parts = *parts_;
    if (!parts.attached) {
        parts.attached = true;
        addSubview(parts.image);
        addSubview(parts.clip);
        parts.clip->addSubview(parts.selection);
        parts.clip->addSubview(parts.placeholder);
        parts.clip->addSubview(parts.label);
        parts.clip->addSubview(parts.underline);
        parts.clip->addSubview(parts.caret);
        updateColors();
    }
    const auto size = bounds().size;
    const auto area = textRect();
    if (const auto &image = parts.image->image()) {
        const auto drawn = image->size();
        const double middle = area.origin.y + area.size.height / 2;
        parts.image->setFrame({insets_.left, middle - drawn.height / 2, drawn.width, drawn.height});
    }
    const auto &current = line();
    const auto caret = caretRectInText();
    const double contentWidth = current.width + kCaretWidth;
    scroll_ = std::min(scroll_, caret.origin.x);
    scroll_ = std::max(scroll_, caret.origin.x + kCaretWidth - area.size.width);
    scroll_ = std::clamp(scroll_, 0.0, std::max(0.0, contentWidth - area.size.width));

    // The field's own animation context must not make the text slide.
    performWithoutAnimation([&] {
        parts.clip->setFrame({area.origin.x, 0, area.size.width, size.height});
        const double top = area.origin.y;
        const double height = area.size.height;
        parts.placeholder->setFrame({0, top, area.size.width, height});
        parts.placeholder->setHidden(!current.text.empty());
        if (parts.label->text() != current.text) {
            parts.label->setText(current.text);
        }
        parts.label->setFrame({-scroll_, top, std::ceil(current.width) + kCaretWidth, height});

        const auto place = [&](const std::shared_ptr<View> &view, size_t begin, size_t end, double y, double h) {
            const double left = current.x(begin);
            const double right = current.x(end);
            view->setHidden(begin == end);
            view->setFrame({std::min(left, right) - scroll_, y, std::abs(right - left), h});
        };
        place(parts.selection, std::min(anchor_, caret_), std::max(anchor_, caret_), top, height);
        place(
            parts.underline,
            caret_,
            caret_ + preedit_.size(),
            top + std::round(font_.ascender() + 2),
            1.5
        );
        parts.caret->setFrame({caret.origin.x - scroll_, top, kCaretWidth, height});
        updateCaretVisibility();
    });
}

void LinuxTextField::updateColors() {
    const auto tint = tintColor();
    parts_->caret->setBackgroundColor(tint);
    parts_->underline->setBackgroundColor(tint);
    parts_->selection->setBackgroundColor(tint.withAlphaComponent(0.25f));
}

void LinuxTextField::traitCollectionDidChange(const TraitCollection &previous) {
    View::traitCollectionDidChange(previous);
    const auto &current = traitCollection();
    if (previous.displayScale != current.displayScale ||
        previous.preferredContentSizeCategory != current.preferredContentSizeCategory ||
        previous.legibilityWeight != current.legibilityWeight ||
        previous.layoutDirection != current.layoutDirection) {
        line_.reset();
    }
    updateColors();
    setNeedsLayout();
}

void LinuxTextField::tintColorDidChange() {
    View::tintColorDidChange();
    updateColors();
}

// ---- Caret ----

bool LinuxTextField::isCaretBlinking() const {
    return parts_->blinkTimer && parts_->blinkTimer->isActive();
}

bool LinuxTextField::isVisibleOnScreen() const {
    bool inWindow = false;
    for (std::shared_ptr<const View> view = shared_from_this(); view; view = view->superview()) {
        if (view->isHidden() || view->alpha() == 0) {
            return false;
        }
        if (dynamic_cast<const Window *>(view.get()) != nullptr) {
            inWindow = true;
        }
    }
    return inWindow;
}

void LinuxTextField::wakeCaret() {
    if (!parts_->blinkTimer) {
        return;
    }
    caretOn_ = true;
    lastActivity_ = wayland::monotonicSeconds();
    parts_->blinkTimer->start(kBlinkInterval, kBlinkInterval);
    updateCaretVisibility();
}

void LinuxTextField::blink() {
    if (wayland::monotonicSeconds() - lastActivity_ > kBlinkDuration || !isVisibleOnScreen()) {
        // Until the next key or click.
        parts_->blinkTimer->stop();
        caretOn_ = true;
    } else {
        caretOn_ = !caretOn_;
    }
    updateCaretVisibility();
}

void LinuxTextField::updateCaretVisibility() {
    // The input method may hide the caret while it shows its own; a selection has none.
    const bool hides = !caretOn_ || hasSelection() || (!preedit_.empty() && !preeditCaret_);
    if (parts_->caret->isHidden() != hides) {
        parts_->caret->setHidden(hides);
    }
}

} // namespace uiui
