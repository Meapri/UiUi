#pragma once

#include "LinuxSurfaceState.h"
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

namespace uiui::wayland {

template <auto release> struct XkbDeleter {
    template <typename T> void operator()(T *object) const {
        release(object);
    }
};

template <typename T, auto release> using Xkb = std::unique_ptr<T, XkbDeleter<release>>;

// The pointer, keyboard, touch screen and input method of the first wl_seat, routed to the surface that has
// each one's focus.
class Seat {
    public:
    Seat(WaylandApp::Impl &app, wl_seat *seat);
    ~Seat();
    Seat(const Seat &) = delete;
    Seat &operator=(const Seat &) = delete;

    // Called once every global is known; also when the text input manager appears late.
    void bindExtensions();
    // The surface is going away: it gets no further events.
    void forget(LinuxSurface::State &surface);
    void cursorDidChange(LinuxSurface::State &surface);
    void textClientDidChange(LinuxSurface::State &surface);
    void textStateDidChange(LinuxSurface::State &surface);
    // The surface got its first buffer, or is about to lose its last one. It may keep the input method's focus
    // through both.
    void surfaceDidMap(LinuxSurface::State &surface);
    void surfaceWillUnmap(LinuxSurface::State &surface);

    wl_seat *seat() const {
        return seat_;
    }

    // The serial of the last press, for xdg_toplevel.move and resize.
    uint32_t pressSerial() const {
        return pressSerial_;
    }

    private:
    struct Listeners;

    // One wl_pointer.frame.
    struct PendingPointer {
        std::optional<Point> motion;
        Point axis;
        Point notches;
        bool hasAxis = false;
        bool stopped = false;
        bool inverted = false;
        std::optional<ScrollInput::Source> source;
        uint32_t time = 0;
    };

    // One zwp_text_input_v3.done.
    struct PendingText {
        std::string preedit;
        int32_t cursorBegin = 0;
        int32_t cursorEnd = 0;
        std::string commit;
        uint32_t deleteBefore = 0;
        uint32_t deleteAfter = 0;
    };

    void capabilities(uint32_t capabilities);
    void releasePointer();
    void releaseKeyboard();
    void releaseTouch();

    double eventTime(uint32_t milliseconds);
    void sendPointer(PointerInput::Kind kind, uint32_t button, uint32_t time);
    void flushMotion(uint32_t time);
    // A button goes down that was never released: whoever took the release, the old press is over.
    void abandonPress();
    // Before wl_seat 5 every pointer event is a frame of its own.
    void frameWithoutEvent();
    void pointerFrame();
    void applyCursor();

    void keymap(int fd, uint32_t size);
    void key(uint32_t time, uint32_t keycode, bool pressed);
    void sendKey(uint32_t keycode, bool pressed, bool repeats, double time);
    std::string composedText(xkb_keycode_t code, xkb_keysym_t sym, bool pressed);
    void stopRepeat();

    void textFocus(LinuxSurface::State *surface);
    // The client keeps what was being composed and is no longer the input method's.
    void endTextSession();
    // Takes back the last enable. A compositor activates the input method only when this state changes, so
    // it must not outlive the session.
    void disableText();
    // Sends the client's current state; `enable` starts over with a new client.
    void syncText(bool enable, bool byInputMethod);
    void applyText(uint32_t serial);
    void commitTextInput();

    WaylandApp::Impl &app_;
    wl_seat *seat_ = nullptr;
    uint32_t version_ = 0;

    wl_pointer *pointer_ = nullptr;
    wp_cursor_shape_device_v1 *cursorDevice_ = nullptr;
    LinuxSurface::State *pointerFocus_ = nullptr;
    uint32_t pointerSerial_ = 0;
    uint32_t pressSerial_ = 0;
    Point pointerLocation_;
    uint32_t buttons_ = 0;
    PendingPointer pendingPointer_;

    wl_keyboard *keyboard_ = nullptr;
    LinuxSurface::State *keyboardFocus_ = nullptr;
    Xkb<xkb_context, xkb_context_unref> xkb_;
    Xkb<xkb_keymap, xkb_keymap_unref> keymap_;
    Xkb<xkb_state, xkb_state_unref> xkbState_;
    Xkb<xkb_compose_table, xkb_compose_table_unref> composeTable_;
    Xkb<xkb_compose_state, xkb_compose_state_unref> composeState_;
    uint32_t modifiers_ = 0;
    int32_t repeatRate_ = 25;
    int32_t repeatDelay_ = 600;
    uint32_t repeatingKey_ = 0;
    Timer repeatTimer_;

    wl_touch *touch_ = nullptr;

    struct Contact {
        int32_t id = 0;
        LinuxSurface::State *surface = nullptr;
        Point location;
    };

    std::vector<Contact> contacts_;

    zwp_text_input_v3 *textInput_ = nullptr;
    LinuxSurface::State *textFocus_ = nullptr;
    // The client the input method is enabled for.
    TextInputClient *textClient_ = nullptr;
    // What the compositor heard last: enable or disable.
    bool textEnabled_ = false;
    std::optional<TextInputState> sentText_;
    PendingText pendingText_;
    bool hasPreedit_ = false;
    // zwp_text_input_v3.commit requests so far, which `done` counts back.
    uint32_t textSerial_ = 0;
    wl_callback *textSync_ = nullptr;
};

} // namespace uiui::wayland
