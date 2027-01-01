#include "Seat.h"
#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace uiui::wayland {
namespace {
// Wayland messages are limited to 4096 bytes; text-input-v3 allows 4000 of text.
constexpr size_t kMaximumSurroundingBytes = 4000;
// The oldest an event is taken to be. A busy client still learns how long a button was down.
constexpr int32_t kMaximumEventAge = 10'000;

LinuxSurface::State *stateOf(wl_surface *surface) {
    // Null when the surface was destroyed while the event was on its way.
    return surface ? static_cast<LinuxSurface::State *>(wl_surface_get_user_data(surface)) : nullptr;
}

uint32_t buttonBit(uint32_t button) {
    switch (button) {
        case BTN_LEFT:
            return 1 << 0;
        case BTN_RIGHT:
            return 1 << 1;
        case BTN_MIDDLE:
            return 1 << 2;
        default:
            return button >= BTN_SIDE && button <= BTN_TASK ? 1u << (3 + button - BTN_SIDE) : 0;
    }
}

bool isContinuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}

// The largest slice of valid UTF-8 around the selection that fits a request.
TextInputState::Surrounding clipped(const TextInputState::Surrounding &full) {
    const auto length = static_cast<uint32_t>(full.text.size());
    TextInputState::Surrounding result = full;
    result.cursor = std::min(full.cursor, length);
    result.anchor = std::min(full.anchor, length);
    if (full.text.size() <= kMaximumSurroundingBytes) {
        return result;
    }
    // A selection longer than the limit cannot be reported whole; the caret's end is kept.
    const uint32_t low = std::min(result.cursor, result.anchor);
    const uint32_t high = std::max(result.cursor, result.anchor);
    const bool fits = high - low <= kMaximumSurroundingBytes;
    const uint32_t middle = fits ? low + (high - low) / 2 : result.cursor;
    const auto half = static_cast<uint32_t>(kMaximumSurroundingBytes / 2);
    uint32_t begin = middle > half ? middle - half : 0;
    uint32_t end = std::min(length, begin + static_cast<uint32_t>(kMaximumSurroundingBytes));
    begin = end - static_cast<uint32_t>(kMaximumSurroundingBytes);
    while (begin < end && isContinuation(full.text[begin])) {
        ++begin;
    }
    while (end > begin && end < length && isContinuation(full.text[end])) {
        --end;
    }
    result.text = full.text.substr(begin, end - begin);
    result.cursor = std::clamp(result.cursor, begin, end) - begin;
    result.anchor = std::clamp(result.anchor, begin, end) - begin;
    return result;
}
} // namespace

struct Seat::Listeners {
    static Seat &self(void *data) {
        return *static_cast<Seat *>(data);
    }

    // wl_seat

    static void capabilities(void *data, wl_seat *, uint32_t capabilities) {
        self(data).capabilities(capabilities);
    }

    static void seatName(void *, wl_seat *, const char *) {}

    static constexpr wl_seat_listener seat{&capabilities, &seatName};

    // wl_pointer

    static void
    enter(void *data, wl_pointer *, uint32_t serial, wl_surface *surface, wl_fixed_t x, wl_fixed_t y) {
        auto &seat = self(data);
        seat.pointerSerial_ = serial;
        seat.pointerFocus_ = stateOf(surface);
        seat.pointerLocation_ = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
        seat.applyCursor();
        seat.sendPointer(PointerInput::Kind::Enter, 0, 0);
    }

    static void leave(void *data, wl_pointer *, uint32_t serial, wl_surface *) {
        auto &seat = self(data);
        seat.pointerSerial_ = serial;
        seat.pendingPointer_ = {};
        seat.buttons_ = 0;
        seat.sendPointer(PointerInput::Kind::Leave, 0, 0);
        seat.pointerFocus_ = nullptr;
    }

    static void motion(void *data, wl_pointer *, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
        auto &seat = self(data);
        seat.pendingPointer_.motion = Point{wl_fixed_to_double(x), wl_fixed_to_double(y)};
        seat.pendingPointer_.time = time;
        seat.frameWithoutEvent();
    }

    static void
    button(void *data, wl_pointer *, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
        auto &seat = self(data);
        seat.flushMotion(time);
        const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
        if (pressed && (seat.buttons_ & buttonBit(button))) {
            seat.abandonPress();
        }
        if (pressed) {
            seat.pressSerial_ = serial;
            seat.buttons_ |= buttonBit(button);
        } else {
            seat.buttons_ &= ~buttonBit(button);
        }
        seat.sendPointer(pressed ? PointerInput::Kind::Press : PointerInput::Kind::Release, button, time);
    }

    static void axis(void *data, wl_pointer *, uint32_t time, uint32_t axis, wl_fixed_t value) {
        auto &seat = self(data);
        auto &pending = seat.pendingPointer_;
        (axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? pending.axis.y : pending.axis.x) +=
            wl_fixed_to_double(value);
        pending.hasAxis = true;
        pending.time = time;
        seat.frameWithoutEvent();
    }

    static void frame(void *data, wl_pointer *) {
        self(data).pointerFrame();
    }

    static void axisSource(void *data, wl_pointer *, uint32_t source) {
        self(data).pendingPointer_.source =
            source == WL_POINTER_AXIS_SOURCE_FINGER       ? ScrollInput::Source::Finger
            : source == WL_POINTER_AXIS_SOURCE_CONTINUOUS ? ScrollInput::Source::Continuous
                                                          : ScrollInput::Source::Wheel;
    }

    static void axisStop(void *data, wl_pointer *, uint32_t time, uint32_t) {
        auto &pending = self(data).pendingPointer_;
        pending.stopped = true;
        pending.time = time;
    }

    static void notches(void *data, uint32_t axis, double count) {
        auto &pending = self(data).pendingPointer_;
        (axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? pending.notches.y : pending.notches.x) += count;
        pending.hasAxis = true;
    }

    static void axisDiscrete(void *data, wl_pointer *, uint32_t axis, int32_t discrete) {
        notches(data, axis, discrete);
    }

    static void axisValue120(void *data, wl_pointer *, uint32_t axis, int32_t value) {
        notches(data, axis, value / 120.0);
    }

    static void axisDirection(void *data, wl_pointer *, uint32_t, uint32_t direction) {
        self(data).pendingPointer_.inverted = direction == WL_POINTER_AXIS_RELATIVE_DIRECTION_INVERTED;
    }

    static constexpr wl_pointer_listener pointer{
        .enter = &enter,
        .leave = &leave,
        .motion = &motion,
        .button = &button,
        .axis = &axis,
        .frame = &frame,
        .axis_source = &axisSource,
        .axis_stop = &axisStop,
        .axis_discrete = &axisDiscrete,
        .axis_value120 = &axisValue120,
        .axis_relative_direction = &axisDirection,
#ifdef WL_POINTER_WARP_SINCE_VERSION
        .warp = nullptr,
#endif
    };

    // wl_keyboard

    static void keymap(void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
        if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
            self(data).keymap(fd, size);
        }
        close(fd);
    }

    static void keyboardEnter(void *data, wl_keyboard *, uint32_t, wl_surface *surface, wl_array *) {
        auto &seat = self(data);
        seat.keyboardFocus_ = stateOf(surface);
        if (seat.keyboardFocus_) {
            seat.keyboardFocus_->delegate.surfaceKeyboardFocus(*seat.keyboardFocus_->owner, true);
        }
    }

    static void keyboardLeave(void *data, wl_keyboard *, uint32_t, wl_surface *) {
        auto &seat = self(data);
        seat.stopRepeat();
        if (seat.composeState_) {
            xkb_compose_state_reset(seat.composeState_.get());
        }
        if (auto *surface = std::exchange(seat.keyboardFocus_, nullptr)) {
            surface->delegate.surfaceKeyboardFocus(*surface->owner, false);
        }
    }

    static void key(void *data, wl_keyboard *, uint32_t, uint32_t time, uint32_t key, uint32_t state) {
        self(data).key(time, key, state != WL_KEYBOARD_KEY_STATE_RELEASED);
    }

    static void modifiers(
        void *data,
        wl_keyboard *,
        uint32_t,
        uint32_t depressed,
        uint32_t latched,
        uint32_t locked,
        uint32_t group
    ) {
        auto &seat = self(data);
        if (!seat.xkbState_) {
            return;
        }
        auto *state = seat.xkbState_.get();
        xkb_state_update_mask(state, depressed, latched, locked, 0, 0, group);
        const auto active = [&](const char *name, Modifier modifier) -> uint32_t {
            return xkb_state_mod_name_is_active(state, name, XKB_STATE_MODS_EFFECTIVE) > 0
                       ? uint32_t(modifier)
                       : 0u;
        };
        seat.modifiers_ = active(XKB_MOD_NAME_SHIFT, ModifierShift) |
                          active(XKB_MOD_NAME_CTRL, ModifierControl) | active(XKB_MOD_NAME_ALT, ModifierAlt) |
                          active(XKB_MOD_NAME_LOGO, ModifierLogo) |
                          active(XKB_MOD_NAME_CAPS, ModifierCapsLock);
    }

    static void repeatInfo(void *data, wl_keyboard *, int32_t rate, int32_t delay) {
        auto &seat = self(data);
        seat.repeatRate_ = rate;
        seat.repeatDelay_ = delay;
        if (rate <= 0) {
            seat.stopRepeat();
        }
    }

    static constexpr wl_keyboard_listener keyboard{
        &keymap, &keyboardEnter, &keyboardLeave, &key, &modifiers, &repeatInfo
    };

    // wl_touch

    static void sendTouch(Seat &seat, const Contact &contact, TouchInput::Phase phase, uint32_t time) {
        if (contact.surface) {
            contact.surface->delegate.surfaceTouch(
                *contact.surface->owner,
                {contact.id, phase, contact.location, seat.modifiers_, seat.eventTime(time)}
            );
        }
    }

    static void down(
        void *data,
        wl_touch *,
        uint32_t serial,
        uint32_t time,
        wl_surface *surface,
        int32_t id,
        wl_fixed_t x,
        wl_fixed_t y
    ) {
        auto &seat = self(data);
        seat.pressSerial_ = serial;
        seat.contacts_.push_back({id, stateOf(surface), {wl_fixed_to_double(x), wl_fixed_to_double(y)}});
        sendTouch(seat, Contact(seat.contacts_.back()), TouchInput::Phase::Began, time);
    }

    static void up(void *data, wl_touch *, uint32_t, uint32_t time, int32_t id) {
        auto &seat = self(data);
        const auto found = std::ranges::find(seat.contacts_, id, &Contact::id);
        if (found != seat.contacts_.end()) {
            const Contact contact = *found;
            seat.contacts_.erase(found);
            sendTouch(seat, contact, TouchInput::Phase::Ended, time);
        }
    }

    static void touchMotion(void *data, wl_touch *, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
        auto &seat = self(data);
        const auto found = std::ranges::find(seat.contacts_, id, &Contact::id);
        if (found != seat.contacts_.end()) {
            found->location = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
            sendTouch(seat, Contact(*found), TouchInput::Phase::Moved, time);
        }
    }

    static void touchFrame(void *, wl_touch *) {}

    static void cancel(void *data, wl_touch *) {
        auto &seat = self(data);
        for (const auto &contact : std::exchange(seat.contacts_, {})) {
            sendTouch(seat, contact, TouchInput::Phase::Cancelled, 0);
        }
    }

    static void shape(void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t) {}

    static void orientation(void *, wl_touch *, int32_t, wl_fixed_t) {}

    static constexpr wl_touch_listener touch{
        &down, &up, &touchMotion, &touchFrame, &cancel, &shape, &orientation
    };

    // zwp_text_input_v3

    static void textEnter(void *data, zwp_text_input_v3 *, wl_surface *surface) {
        self(data).textFocus(stateOf(surface));
    }

    static void textLeave(void *data, zwp_text_input_v3 *, wl_surface *) {
        self(data).textFocus(nullptr);
    }

    static void preedit(void *data, zwp_text_input_v3 *, const char *text, int32_t begin, int32_t end) {
        auto &pending = self(data).pendingText_;
        pending.preedit = text ? text : "";
        pending.cursorBegin = begin;
        pending.cursorEnd = end;
    }

    static void commit(void *data, zwp_text_input_v3 *, const char *text) {
        self(data).pendingText_.commit = text ? text : "";
    }

    static void deleteText(void *data, zwp_text_input_v3 *, uint32_t before, uint32_t after) {
        self(data).pendingText_.deleteBefore = before;
        self(data).pendingText_.deleteAfter = after;
    }

    static void done(void *data, zwp_text_input_v3 *, uint32_t serial) {
        self(data).applyText(serial);
    }

    static constexpr zwp_text_input_v3_listener textInput{
        .enter = &textEnter,
        .leave = &textLeave,
        .preedit_string = &preedit,
        .commit_string = &commit,
        .delete_surrounding_text = &deleteText,
        .done = &done,
#ifdef ZWP_TEXT_INPUT_V3_ACTION_SINCE_VERSION
        .action = nullptr,
        .language = nullptr,
        .preedit_hint = nullptr,
#endif
    };

    static void textSynced(void *data, wl_callback *callback, uint32_t) {
        auto &seat = self(data);
        wl_callback_destroy(callback);
        seat.textSync_ = nullptr;
        seat.syncText(false, true);
    }

    static constexpr wl_callback_listener textSync{&textSynced};
};

Seat::Seat(WaylandApp::Impl &app, wl_seat *seat)
    : app_(app), seat_(seat), version_(wl_seat_get_version(seat)),
      xkb_(xkb_context_new(XKB_CONTEXT_NO_FLAGS)),
      repeatTimer_(app.loop, [this] { sendKey(repeatingKey_, true, true, monotonicSeconds()); }) {
    wl_seat_add_listener(seat_, &Listeners::seat, this);
    const char *locale = nullptr;
    for (const char *name : {"LC_ALL", "LC_CTYPE", "LANG"}) {
        if (const char *value = std::getenv(name); !locale && value && *value) {
            locale = value;
        }
    }
    if (xkb_) {
        composeTable_.reset(
            xkb_compose_table_new_from_locale(xkb_.get(), locale ? locale : "C", XKB_COMPOSE_COMPILE_NO_FLAGS)
        );
    }
    if (composeTable_) {
        composeState_.reset(xkb_compose_state_new(composeTable_.get(), XKB_COMPOSE_STATE_NO_FLAGS));
    }
}

Seat::~Seat() {
    textFocus(nullptr); // What was being composed stays as text.
    if (textSync_) {
        wl_callback_destroy(textSync_);
    }
    if (textInput_) {
        zwp_text_input_v3_destroy(textInput_);
    }
    releasePointer();
    releaseKeyboard();
    releaseTouch();
    if (version_ >= WL_SEAT_RELEASE_SINCE_VERSION) {
        wl_seat_release(seat_);
    } else {
        wl_seat_destroy(seat_);
    }
}

void Seat::bindExtensions() {
    if (app_.textInput && !textInput_) {
        textInput_ = zwp_text_input_manager_v3_get_text_input(app_.textInput, seat_);
        zwp_text_input_v3_add_listener(textInput_, &Listeners::textInput, this);
    }
    if (app_.cursorShape && pointer_ && !cursorDevice_) {
        cursorDevice_ = wp_cursor_shape_manager_v1_get_pointer(app_.cursorShape, pointer_);
    }
}

void Seat::capabilities(uint32_t capabilities) {
    if (!(capabilities & WL_SEAT_CAPABILITY_POINTER)) {
        releasePointer();
    } else if (!pointer_) {
        pointer_ = wl_seat_get_pointer(seat_);
        wl_pointer_add_listener(pointer_, &Listeners::pointer, this);
        bindExtensions();
    }
    if (!(capabilities & WL_SEAT_CAPABILITY_KEYBOARD)) {
        releaseKeyboard();
    } else if (!keyboard_) {
        keyboard_ = wl_seat_get_keyboard(seat_);
        wl_keyboard_add_listener(keyboard_, &Listeners::keyboard, this);
    }
    if (!(capabilities & WL_SEAT_CAPABILITY_TOUCH)) {
        releaseTouch();
    } else if (!touch_) {
        touch_ = wl_seat_get_touch(seat_);
        wl_touch_add_listener(touch_, &Listeners::touch, this);
    }
}

void Seat::releasePointer() {
    if (!pointer_) {
        return;
    }
    if (cursorDevice_) {
        wp_cursor_shape_device_v1_destroy(std::exchange(cursorDevice_, nullptr));
    }
    sendPointer(PointerInput::Kind::Leave, 0, 0);
    pointerFocus_ = nullptr;
    buttons_ = 0;
    pendingPointer_ = {};
    if (version_ >= WL_POINTER_RELEASE_SINCE_VERSION) {
        wl_pointer_release(pointer_);
    } else {
        wl_pointer_destroy(pointer_);
    }
    pointer_ = nullptr;
}

void Seat::releaseKeyboard() {
    if (!keyboard_) {
        return;
    }
    Listeners::keyboardLeave(this, keyboard_, 0, nullptr);
    if (version_ >= WL_KEYBOARD_RELEASE_SINCE_VERSION) {
        wl_keyboard_release(keyboard_);
    } else {
        wl_keyboard_destroy(keyboard_);
    }
    keyboard_ = nullptr;
}

void Seat::releaseTouch() {
    if (!touch_) {
        return;
    }
    Listeners::cancel(this, touch_);
    if (version_ >= WL_TOUCH_RELEASE_SINCE_VERSION) {
        wl_touch_release(touch_);
    } else {
        wl_touch_destroy(touch_);
    }
    touch_ = nullptr;
}

void Seat::forget(LinuxSurface::State &surface) {
    if (pointerFocus_ == &surface) {
        pointerFocus_ = nullptr;
        buttons_ = 0;
        pendingPointer_ = {};
    }
    if (keyboardFocus_ == &surface) {
        stopRepeat();
        keyboardFocus_ = nullptr;
    }
    std::erase_if(contacts_, [&](const Contact &contact) { return contact.surface == &surface; });
    if (textFocus_ == &surface) {
        textFocus(nullptr);
    }
}

// An event's time in seconds. Wayland sends the low 32 bits of milliseconds on a clock it leaves open;
// compositors use CLOCK_MONOTONIC, and any other clock falls back to now.
double Seat::eventTime(uint32_t milliseconds) {
    const double now = monotonicSeconds();
    if (milliseconds == 0) {
        return now;
    }
    const auto nowMilliseconds = static_cast<uint64_t>(now * 1000);
    const auto age = static_cast<int32_t>(static_cast<uint32_t>(nowMilliseconds) - milliseconds);
    if (age < 0 || age >= kMaximumEventAge) {
        return now;
    }
    return static_cast<double>(nowMilliseconds - static_cast<uint32_t>(age)) / 1000;
}

void Seat::sendPointer(PointerInput::Kind kind, uint32_t button, uint32_t time) {
    if (pointerFocus_) {
        pointerFocus_->delegate.surfacePointer(
            *pointerFocus_->owner, {kind, pointerLocation_, button, buttons_, modifiers_, eventTime(time)}
        );
    }
}

void Seat::flushMotion(uint32_t time) {
    if (const auto motion = std::exchange(pendingPointer_.motion, std::nullopt)) {
        pointerLocation_ = *motion;
        sendPointer(PointerInput::Kind::Motion, 0, time);
    }
}

void Seat::abandonPress() {
    buttons_ = 0;
    // As a compositor does that takes the pointer for itself: the press is cancelled.
    sendPointer(PointerInput::Kind::Leave, 0, 0);
    sendPointer(PointerInput::Kind::Enter, 0, 0);
}

void Seat::frameWithoutEvent() {
    if (version_ < WL_POINTER_FRAME_SINCE_VERSION) {
        pointerFrame();
    }
}

void Seat::pointerFrame() {
    flushMotion(pendingPointer_.time);
    const auto pending = std::exchange(pendingPointer_, {});
    if (!pointerFocus_ || (!pending.hasAxis && !pending.stopped)) {
        return;
    }
    ScrollInput scroll;
    scroll.location = pointerLocation_;
    scroll.delta = pending.axis;
    scroll.notches = pending.notches;
    scroll.source = pending.source.value_or(ScrollInput::Source::Wheel);
    scroll.inverted = pending.inverted;
    scroll.modifiers = modifiers_;
    scroll.time = eventTime(pending.time);
    // An axis stops by itself while the other one moves on; the scroll ends when nothing moves.
    scroll.stopped = pending.stopped && pending.axis == Point{};
    pointerFocus_->delegate.surfaceScroll(*pointerFocus_->owner, scroll);
}

void Seat::applyCursor() {
    if (!pointer_ || !pointerFocus_) {
        return;
    }
    if (pointerFocus_->cursor == CursorShape::Hidden) {
        wl_pointer_set_cursor(pointer_, pointerSerial_, nullptr, 0, 0);
    } else if (cursorDevice_) {
        wp_cursor_shape_device_v1_set_shape(
            cursorDevice_, pointerSerial_, static_cast<uint32_t>(pointerFocus_->cursor)
        );
    }
}

void Seat::cursorDidChange(LinuxSurface::State &surface) {
    if (pointerFocus_ == &surface) {
        applyCursor();
    }
}

// ---- Keyboard ----

void Seat::keymap(int fd, uint32_t size) {
    stopRepeat();
    if (!xkb_ || size == 0) {
        return;
    }
    // Private since wl_seat 7.
    void *text = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (text == MAP_FAILED) {
        return;
    }
    // The size counts the terminating zero.
    const size_t length = strnlen(static_cast<const char *>(text), size);
    keymap_.reset(xkb_keymap_new_from_buffer(
        xkb_.get(),
        static_cast<const char *>(text),
        length,
        XKB_KEYMAP_FORMAT_TEXT_V1,
        XKB_KEYMAP_COMPILE_NO_FLAGS
    ));
    munmap(text, size);
    xkbState_.reset(keymap_ ? xkb_state_new(keymap_.get()) : nullptr);
}

void Seat::key(uint32_t time, uint32_t keycode, bool pressed) {
    if (!keyboardFocus_) {
        return;
    }
    if (pressed) {
        // The newest key repeats. A modifier does not end the repetition of another key.
        if (keymap_ && repeatRate_ > 0 && xkb_keymap_key_repeats(keymap_.get(), keycode + 8)) {
            repeatingKey_ = keycode;
            repeatTimer_.start(
                std::chrono::milliseconds(repeatDelay_), Nanoseconds(1'000'000'000 / repeatRate_)
            );
        }
    } else if (keycode == repeatingKey_) {
        stopRepeat();
    }
    sendKey(keycode, pressed, false, eventTime(time));
}

void Seat::stopRepeat() {
    repeatTimer_.stop();
    repeatingKey_ = 0;
}

std::string Seat::composedText(xkb_keycode_t code, xkb_keysym_t sym, bool pressed) {
    const auto text = [](auto &&write) {
        char buffer[64];
        const int length = write(buffer, sizeof(buffer));
        return length > 0 ? std::string(buffer, strnlen(buffer, sizeof(buffer))) : std::string();
    };
    std::string result;
    const bool composes = pressed && composeState_ &&
                          xkb_compose_state_feed(composeState_.get(), sym) == XKB_COMPOSE_FEED_ACCEPTED;
    const auto status = composes ? xkb_compose_state_get_status(composeState_.get()) : XKB_COMPOSE_NOTHING;
    if (status == XKB_COMPOSE_COMPOSING || status == XKB_COMPOSE_CANCELLED) {
        return {};
    }
    if (status == XKB_COMPOSE_COMPOSED) {
        result = text([&](char *buffer, size_t size) {
            return xkb_compose_state_get_utf8(composeState_.get(), buffer, size);
        });
        xkb_compose_state_reset(composeState_.get());
    } else if (modifiers_ & (ModifierControl | ModifierLogo)) {
        // Not the control character Control makes of a letter.
        result = text([&](char *buffer, size_t size) { return xkb_keysym_to_utf8(sym, buffer, size); });
    } else {
        result = text([&](char *buffer, size_t size) {
            return xkb_state_key_get_utf8(xkbState_.get(), code, buffer, size);
        });
    }
    const auto first = result.empty() ? '\0' : static_cast<unsigned char>(result.front());
    return first < 0x20 || first == 0x7F ? std::string() : result;
}

void Seat::sendKey(uint32_t keycode, bool pressed, bool repeats, double time) {
    if (!keyboardFocus_) {
        return;
    }
    KeyInput input;
    input.keycode = keycode;
    input.pressed = pressed;
    input.repeats = repeats;
    input.modifiers = modifiers_;
    input.time = time;
    if (xkbState_) {
        const xkb_keycode_t code = keycode + 8;
        input.keysym = xkb_state_key_get_one_sym(xkbState_.get(), code);
        input.text = composedText(code, input.keysym, pressed);
    }
    keyboardFocus_->delegate.surfaceKey(*keyboardFocus_->owner, input);
}

// ---- Input method ----

void Seat::commitTextInput() {
    zwp_text_input_v3_commit(textInput_);
    ++textSerial_;
}

void Seat::disableText() {
    if (textInput_ && std::exchange(textEnabled_, false)) {
        zwp_text_input_v3_disable(textInput_);
        commitTextInput();
    }
}

void Seat::endTextSession() {
    pendingText_ = {};
    sentText_.reset();
    auto *client = std::exchange(textClient_, nullptr);
    if (std::exchange(hasPreedit_, false) && client) {
        client->endComposition();
    }
    disableText();
}

void Seat::surfaceDidMap(LinuxSurface::State &surface) {
    if (textFocus_ == &surface && !textClient_) {
        syncText(true, false);
    }
}

void Seat::surfaceWillUnmap(LinuxSurface::State &surface) {
    if (textFocus_ == &surface) {
        endTextSession();
    }
}

void Seat::textFocus(LinuxSurface::State *surface) {
    endTextSession();
    textFocus_ = surface;
    if (surface) {
        syncText(true, false);
    }
}

void Seat::textClientDidChange(LinuxSurface::State &surface) {
    if (textFocus_ != &surface || textClient_ == surface.textInput) {
        return;
    }
    // The old client is not told: it may be gone, and it drops its preedit when it loses the focus.
    hasPreedit_ = false;
    pendingText_ = {};
    syncText(true, false);
}

void Seat::textStateDidChange(LinuxSurface::State &surface) {
    if (textFocus_ == &surface && textClient_) {
        syncText(false, false);
    }
}

void Seat::syncText(bool enable, bool byInputMethod) {
    if (!textInput_ || !textFocus_) {
        return;
    }
    if (enable) {
        // A hidden surface can still have the focus for a moment.
        textClient_ = textFocus_->shown ? textFocus_->textInput : nullptr;
        sentText_.reset();
        if (!textClient_) {
            disableText();
            return;
        }
        zwp_text_input_v3_enable(textInput_);
        textEnabled_ = true;
    }
    if (!textClient_) {
        return;
    }
    auto state = textClient_->textInputState();
    if (state.surrounding) {
        state.surrounding = clipped(*state.surrounding);
    }
    if (sentText_ == state) {
        return;
    }
    const auto &sent = sentText_;
    if (state.surrounding && (!sent || sent->surrounding != state.surrounding)) {
        zwp_text_input_v3_set_surrounding_text(
            textInput_,
            state.surrounding->text.c_str(),
            static_cast<int32_t>(state.surrounding->cursor),
            static_cast<int32_t>(state.surrounding->anchor)
        );
        zwp_text_input_v3_set_text_change_cause(
            textInput_,
            byInputMethod ? ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_INPUT_METHOD : ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER
        );
    }
    if (!sent || sent->purpose != state.purpose || sent->multiline != state.multiline) {
        const bool secret = state.purpose == TextInputState::Purpose::Password ||
                            state.purpose == TextInputState::Purpose::PIN;
        uint32_t hint = ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE;
        if (state.multiline) {
            hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_MULTILINE;
        }
        if (secret) {
            hint |=
                ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA;
        }
        zwp_text_input_v3_set_content_type(textInput_, hint, static_cast<uint32_t>(state.purpose));
    }
    if (!sent || sent->cursorRectangle != state.cursorRectangle) {
        const auto &caret = state.cursorRectangle;
        const double left = std::floor(caret.x);
        const double top = std::floor(caret.y);
        zwp_text_input_v3_set_cursor_rectangle(
            textInput_,
            static_cast<int32_t>(left),
            static_cast<int32_t>(top),
            static_cast<int32_t>(std::ceil(caret.x + caret.width) - left),
            static_cast<int32_t>(std::ceil(caret.y + caret.height) - top)
        );
        // Since version 2 the rectangle applies with the surface's next commit.
        if (zwp_text_input_v3_get_version(textInput_) >= 2) {
            textFocus_->stateDirty = true;
        }
    }
    commitTextInput();
    sentText_ = std::move(state);
}

void Seat::applyText(uint32_t serial) {
    const auto pending = std::exchange(pendingText_, {});
    if (!textFocus_ || !textClient_) {
        return;
    }
    auto *surface = textFocus_;
    auto *client = textClient_;
    // The client may move the focus to another view in any of these calls.
    const auto current = [&] { return textFocus_ == surface && textClient_ == client; };
    const bool replaces = !pending.commit.empty() || pending.deleteBefore > 0 || pending.deleteAfter > 0;
    if (hasPreedit_ && (replaces || pending.preedit.empty())) {
        hasPreedit_ = false;
        client->setPreedit({}, std::nullopt);
    }
    if (current() && (pending.deleteBefore > 0 || pending.deleteAfter > 0)) {
        client->deleteSurroundingText(pending.deleteBefore, pending.deleteAfter);
    }
    if (current() && !pending.commit.empty()) {
        client->commitText(pending.commit);
    }
    if (current() && !pending.preedit.empty()) {
        std::optional<std::pair<uint32_t, uint32_t>> caret;
        if (pending.cursorBegin >= 0 && pending.cursorEnd >= 0) {
            const auto length = static_cast<uint32_t>(pending.preedit.size());
            caret.emplace(
                std::min(static_cast<uint32_t>(pending.cursorBegin), length),
                std::min(static_cast<uint32_t>(pending.cursorEnd), length)
            );
        }
        hasPreedit_ = true;
        client->setPreedit(pending.preedit, caret);
    }
    if (!current()) {
        return;
    }
    surface->requestFrame();
    if (serial == textSerial_) {
        syncText(false, true);
    } else if (!textSync_) {
        // The input method has not seen our last state yet, and the protocol forbids sending a newer one now.
        // After a round trip it has.
        textSync_ = wl_display_sync(app_.display);
        wl_callback_add_listener(textSync_, &Listeners::textSync, this);
    }
}

} // namespace uiui::wayland
