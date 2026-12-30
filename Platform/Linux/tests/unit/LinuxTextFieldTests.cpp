// LinuxTextField without a compositor: the calls LinuxHost and the input method make, in their order.
#include "Check.h"
#include "UiUi/Application/WindowScene.h"
#include "UiUi/Views/Label/Label.h"
#include "UiUiLinux/EventLoop.h"
#include "UiUiLinux/LinuxTextField.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <stdexcept>

using namespace uiui;
using wayland::ModifierControl;
using wayland::ModifierShift;

namespace {
struct Fixture {
    wayland::EventLoop loop;
    std::shared_ptr<WindowScene> scene = std::make_shared<WindowScene>();
    std::shared_ptr<Window> window = std::make_shared<Window>();
    std::shared_ptr<View> other = std::make_shared<View>();
    std::shared_ptr<LinuxTextField> field = std::make_shared<LinuxTextField>();
    uint64_t contact = 0;
    double time = 1;

    Fixture() {
        scene->setBounds({0, 0, 400, 200});
        scene->addWindow(window);
        window->setFrame({0, 0, 400, 200});
        window->makeKeyAndVisible();
        field->setFrame({20, 30, 200, 40});
        window->addSubview(field);
        layout();
    }

    ~Fixture() {
        if (field->isActive()) {
            field->textInputDidResignActive();
        }
    }

    void layout() {
        window->layoutIfNeeded();
    }

    void focus() {
        CHECK(field->becomeFirstResponder());
        field->textInputDidBecomeActive(loop);
    }

    // As Seat applies one `done`.
    void done(std::string_view commit, std::string_view preedit) {
        if (!commit.empty() || preedit.empty()) {
            field->setPreedit({}, std::nullopt);
        }
        if (!commit.empty()) {
            field->commitText(commit);
        }
        if (!preedit.empty()) {
            const auto end = static_cast<uint32_t>(preedit.size());
            field->setPreedit(preedit, std::pair{end, end});
        }
        layout();
    }

    bool key(uint32_t keysym, uint32_t modifiers = 0) {
        wayland::KeyInput input;
        input.keysym = keysym;
        input.pressed = true;
        input.modifiers = modifiers;
        const bool consumed = field->handleTextKey(input);
        layout();
        return consumed;
    }

    void send(PointerPhase phase, double x, uint32_t modifiers = 0) {
        TouchesFrame frame;
        frame.timestamp = time += 0.03;
        frame.modifierFlags = static_cast<KeyModifierFlags>(modifiers);
        TouchContact touch;
        touch.identifier = phase == PointerPhase::Began ? ++contact : contact;
        touch.phase = phase;
        touch.kind = PointerKind::Mouse;
        touch.location = {x, 50};
        frame.contacts.push_back(touch);
        scene->sendEvent(frame);
        layout();
    }

    void click(double x, uint32_t modifiers = 0) {
        send(PointerPhase::Began, x, modifiers);
        send(PointerPhase::Ended, x, modifiers);
    }

    // The caret's place in the window for an offset.
    double x(size_t offset) {
        const auto anchor = field->anchor();
        const auto caret = field->caret();
        field->setSelection(offset, offset);
        const double result = 20 + field->caretRect().origin.x;
        field->setSelection(anchor, caret);
        return result;
    }

    bool selects(size_t anchor, size_t caret) const {
        return field->anchor() == anchor && field->caret() == caret;
    }
};

void composesHangul() {
    Fixture test;
    test.focus();
    const double empty = test.field->caretRect().origin.x;
    test.done({}, "ㅎ");
    CHECK(test.field->text().empty() && test.field->displayText() == "ㅎ");
    const double jamo = test.field->caretRect().origin.x;
    CHECK(jamo > empty + 5);
    test.done({}, "한");
    test.done("한", "ㄱ");
    test.done({}, "글");
    CHECK(test.field->text() == "한" && test.field->preedit() == "글");
    CHECK(test.field->displayText() == "한글");
    CHECK(test.field->caretRect().origin.x > jamo + 10);
    const auto state = test.field->textInputState();
    CHECK(state.surrounding && state.surrounding->text == "한" && state.surrounding->cursor == 3);
    CHECK(state.cursorRectangle.x > 20 + jamo && state.cursorRectangle.y >= 30 && state.cursorRectangle.y < 70);
    test.done("글", {});
    CHECK(test.field->text() == "한글" && test.field->preedit().empty() && test.selects(6, 6));

    // Between two syllables, and back to nothing.
    CHECK(test.key(XKB_KEY_Left) && test.selects(3, 3));
    test.done({}, "ㅇ");
    CHECK(test.field->displayText() == "한ㅇ글");
    test.done({}, {});
    CHECK(test.field->displayText() == "한글" && test.selects(3, 3));
}

void keepsAnAbandonedSyllable() {
    Fixture test;
    test.focus();
    test.done({}, "가");
    test.field->endComposition();
    CHECK(test.field->text() == "가" && test.field->preedit().empty());
    test.done({}, "나");
    // The input method's late empty preedit changes nothing.
    test.click(test.x(0));
    test.field->setPreedit({}, std::nullopt);
    CHECK(test.field->text() == "가나" && test.selects(0, 0));
    test.done({}, "다");
    test.field->textInputDidResignActive();
    CHECK(test.field->text() == "다가나" && test.field->preedit().empty());
}

void editsByCharacter() {
    Fixture test;
    test.focus();
    // A family of three joined by ZWJ and a letter with a combining accent are one character each.
    const std::string family = "👨‍👩‍👧";
    test.field->commitText("a" + family + "e\u0301한");
    const size_t end = test.field->text().size();
    CHECK(test.key(XKB_KEY_BackSpace) && test.field->text().size() == end - 3);
    CHECK(test.key(XKB_KEY_BackSpace) && test.field->text() == "a" + family);
    CHECK(test.key(XKB_KEY_Left) && test.selects(1, 1));
    CHECK(test.key(XKB_KEY_Delete) && test.field->text() == "a");
    CHECK(test.key(XKB_KEY_BackSpace) && test.key(XKB_KEY_BackSpace) && test.field->text().empty());

    test.field->setText("안녕 세상, hello");
    CHECK(test.key(XKB_KEY_BackSpace, ModifierControl) && test.field->text() == "안녕 세상, ");
    CHECK(test.key(XKB_KEY_Home) && test.selects(0, 0));
    CHECK(test.key(XKB_KEY_Right, ModifierControl) && test.selects(6, 6));
    CHECK(test.key(XKB_KEY_Right, ModifierControl | ModifierShift) && test.selects(6, 13));
    test.done({}, "ㄱ");
    CHECK(test.field->displayText() == "안녕ㄱ, ");
    test.done({}, {});
    CHECK(test.key(XKB_KEY_End) && test.selects(8, 8));
    CHECK(test.key(XKB_KEY_a, ModifierControl) && test.selects(0, 8));
    CHECK(test.key(XKB_KEY_Left) && test.selects(0, 0));
    CHECK(!test.key(XKB_KEY_a) && !test.key(XKB_KEY_Tab) && !test.key(XKB_KEY_Left, wayland::ModifierLogo));

    test.field->setText("one\r\ntwo\tx");
    CHECK(test.field->text() == "one two x");
}

void deletesAroundTheCaret() {
    Fixture test;
    test.focus();
    test.field->setText("가나다라");
    test.field->setSelection(6, 6);
    test.field->deleteSurroundingText(3, 0);
    CHECK(test.field->text() == "가다라" && test.selects(3, 3));
    // Never half a character, and never past the ends.
    test.field->deleteSurroundingText(1, 1);
    CHECK(test.field->text() == "라" && test.selects(0, 0));
    test.field->deleteSurroundingText(100, 100);
    CHECK(test.field->text().empty());
}

void spacesMoveTheCaret() {
    Fixture test;
    test.focus();
    test.field->commitText("가");
    const double letter = test.field->caretRect().origin.x;
    test.field->commitText(" ");
    const double space = test.field->caretRect().origin.x;
    test.field->commitText(" ");
    CHECK(space > letter + 2 && test.field->caretRect().origin.x > space + 2);
}

void selectsWithTheMouse() {
    Fixture test;
    test.field->setText("하나 둘셋 four");
    test.layout();
    test.click(test.x(3) + 1);
    CHECK(test.field->isFirstResponder() && test.selects(3, 3));
    test.click(test.x(10) + 1, ModifierShift);
    CHECK(test.selects(3, 10));
    test.time += 2;
    // The right half of a word's last character is still that word.
    const double inside = test.x(13) - 2;
    test.click(inside);
    CHECK(test.selects(13, 13));
    test.click(inside);
    CHECK(test.selects(7, 13));
    test.click(inside);
    CHECK(test.selects(0, 18));
    test.time += 2;
    test.send(PointerPhase::Began, test.x(10));
    test.send(PointerPhase::Moved, test.x(3));
    CHECK(test.selects(10, 3));
    test.send(PointerPhase::Moved, test.x(16));
    CHECK(test.selects(10, 16));
    test.send(PointerPhase::Ended, test.x(16));
}

void scrollsToTheCaret() {
    Fixture test;
    test.focus();
    test.field->commitText("아주 길어서 이 입력란에 다 들어가지 않는 한국어 문장");
    test.layout();
    auto caret = test.field->caretRect();
    CHECK(caret.origin.x + caret.size.width <= 200 - 14 + 0.01 && caret.origin.x > 150);
    test.key(XKB_KEY_Home);
    CHECK(test.field->caretRect().origin.x == 14);
}

void callsBack() {
    Fixture test;
    test.focus();
    std::vector<std::string> log;
    test.field->setOnChange([&](LinuxTextField &field) { log.push_back(field.displayText()); });
    test.done({}, "한");
    test.loop.iterate(std::chrono::seconds(0));
    test.done("한", "ㄱ");
    test.loop.iterate(std::chrono::seconds(0));
    CHECK((log == std::vector<std::string>{"한", "한ㄱ"}));
    CHECK(!test.key(XKB_KEY_Return) && !test.key(XKB_KEY_Escape));
    test.field->setOnSubmit([&](LinuxTextField &field) { log.push_back("submit " + field.text()); });
    test.field->setOnCancel([&](LinuxTextField &) { log.push_back("cancel"); });
    CHECK(test.key(XKB_KEY_Return) && test.key(XKB_KEY_Escape));
    CHECK((log == std::vector<std::string>{"한", "한ㄱ", "한ㄱ", "submit 한ㄱ", "cancel"}));
    test.field->setText("quiet");
    test.loop.iterate(std::chrono::seconds(0));
    CHECK(log.size() == 5);
}

Label &placeholderOf(const std::shared_ptr<View> &view) {
    for (const auto &child : view->allSubviews()) {
        for (const auto &inner : child->allSubviews()) {
            const auto label = std::dynamic_pointer_cast<Label>(inner);
            if (label && label->text() == "Search") {
                return *label;
            }
        }
    }
    throw std::runtime_error("no placeholder");
}

void colorsThePlaceholder() {
    Fixture test;
    test.field->setPlaceholder("Search");
    test.layout();
    auto &label = placeholderOf(test.field);
    CHECK(label.textColor() == Color::placeholderText());
    test.field->setPlaceholderColor(Color::secondaryLabel());
    CHECK(label.textColor() == Color::secondaryLabel());
    // Neither the text's color nor the font touches it.
    test.field->setTextColor(Color(1, 0, 0, 1));
    test.field->setFont(Font::systemFont(20));
    test.layout();
    CHECK(label.textColor() == Color::secondaryLabel());
    test.field->setPlaceholderColor(std::nullopt);
    CHECK(label.textColor() == Color::placeholderText());
}

void blinksOnlyWhenActive() {
    Fixture test;
    CHECK(!test.field->isCaretBlinking());
    test.focus();
    CHECK(test.field->isCaretBlinking());
    const auto fires = test.loop.stats().timerFires;
    test.loop.iterate(std::chrono::milliseconds(700));
    CHECK(test.loop.stats().timerFires == fires + 1);
    test.field->textInputDidResignActive();
    CHECK(!test.field->isCaretBlinking() && !test.field->isActive());
    test.field->textInputDidBecomeActive(test.loop);
    CHECK(test.field->isCaretBlinking());
    test.window->setHidden(true);
    test.loop.iterate(std::chrono::milliseconds(700));
    CHECK(!test.field->isCaretBlinking());
    test.window->setHidden(false);
    test.field->commitText("a");
    CHECK(test.field->isCaretBlinking());
}
} // namespace

int main() {
    composesHangul();
    keepsAnAbandonedSyllable();
    editsByCharacter();
    deletesAroundTheCaret();
    spacesMoveTheCaret();
    selectsWithTheMouse();
    scrollsToTheCaret();
    callsBack();
    colorsThePlaceholder();
    blinksOnlyWhenActive();
    std::printf("%d failures\n", failures);
    return failures;
}
