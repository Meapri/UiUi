// uiui-inject COMMAND...   plays a mouse and a keyboard into the sandboxed compositor.
//
//   move X Y | press BUTTON | release BUTTON | click      global logical points; left, right, middle
//   wheel NOTCHES | finger DY COUNT                       positive scrolls down; finger ends with axis_stop
//   type TEXT                                             us layout; <Hangul> <BS> <Enter> <Space> <Caps>
//   hold KEYCODE MS                                       evdev code
//   pointer                                               only plugs the mouse in
//   sleep MS
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <thread>

namespace {
wl_display *display;
wl_seat *seat;
zwlr_virtual_pointer_manager_v1 *pointers;
zwp_virtual_keyboard_manager_v1 *keyboards;
zwlr_virtual_pointer_v1 *pointer;
zwp_virtual_keyboard_v1 *keyboard;
xkb_state *state;

uint32_t now() {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void pause(int milliseconds) {
    wl_display_roundtrip(display);
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

void key(uint32_t code, bool down) {
    zwp_virtual_keyboard_v1_key(keyboard, now(), code, down ? 1 : 0);
    if (xkb_state_update_key(state, code + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP)) {
        zwp_virtual_keyboard_v1_modifiers(
            keyboard,
            xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED),
            xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED),
            xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED),
            0
        );
    }
    pause(8);
}

uint32_t codeOf(char c) {
    static constexpr std::pair<std::string_view, uint32_t> rows[] = {
        {"1234567890-=", 2}, {"qwertyuiop[]", 16}, {"asdfghjkl;'", 30}, {"zxcvbnm,./", 44}, {" ", 57}
    };
    for (const auto &[row, base] : rows) {
        if (const auto at = row.find(c); at != row.npos) {
            return base + static_cast<uint32_t>(at);
        }
    }
    return 0;
}

void type(std::string_view text) {
    static const std::map<std::string_view, uint32_t> names{
        {"Hangul", 100}, {"BS", 14}, {"Enter", 28}, {"Space", 57}, {"Hanja", 97}, {"Esc", 1}, {"Caps", 58}, {"Left", 105}
    };
    for (size_t index = 0; index < text.size(); ++index) {
        uint32_t code = 0;
        bool shift = false;
        if (text[index] == '<') {
            const auto end = text.find('>', index);
            code = names.at(text.substr(index + 1, end - index - 1));
            index = end;
        } else {
            shift = text[index] >= 'A' && text[index] <= 'Z';
            code = codeOf(shift ? static_cast<char>(text[index] + 32) : text[index]);
        }
        if (shift) {
            key(KEY_LEFTSHIFT, true);
        }
        key(code, true);
        key(code, false);
        if (shift) {
            key(KEY_LEFTSHIFT, false);
        }
    }
}

uint32_t button(std::string_view name) {
    return name == "right" ? BTN_RIGHT : name == "middle" ? BTN_MIDDLE : BTN_LEFT;
}

void press(std::string_view name, bool down) {
    zwlr_virtual_pointer_v1_button(
        pointer,
        now(),
        button(name),
        down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED
    );
    zwlr_virtual_pointer_v1_frame(pointer);
    pause(20);
}
} // namespace

int main(int argc, char **argv) {
    display = wl_display_connect(nullptr);
    if (!display) {
        return 1;
    }
    static constexpr wl_registry_listener listener{
        [](void *, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
            const auto bind = [&](auto *&target, const wl_interface &type) {
                if (std::strcmp(interface, type.name) == 0) {
                    target = static_cast<std::remove_reference_t<decltype(target)>>(
                        wl_registry_bind(registry, name, &type, 1)
                    );
                }
            };
            bind(seat, wl_seat_interface);
            bind(pointers, zwlr_virtual_pointer_manager_v1_interface);
            bind(keyboards, zwp_virtual_keyboard_manager_v1_interface);
        },
        [](void *, wl_registry *, uint32_t) {},
    };
    wl_registry_add_listener(wl_display_get_registry(display), &listener, nullptr);
    wl_display_roundtrip(display);

    const auto word = [&](int &index) { return std::string_view(++index < argc ? argv[index] : "0"); };
    const auto number = [&](int &index) { return std::atof(word(index).data()); };
    const auto needPointer = [&] {
        if (!pointer) {
            pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pointers, seat);
            pause(30);
        }
    };
    const auto needKeyboard = [&] {
        if (keyboard) {
            return;
        }
        auto *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        const xkb_rule_names names{
            .rules = "",
            .model = "",
            .layout = "us",
            .variant = "",
            .options = "korean:ralt_hangul,korean:rctrl_hanja"
        };
        auto *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        state = xkb_state_new(keymap);
        char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
        const size_t size = std::strlen(text) + 1;
        const int fd = memfd_create("keymap", MFD_CLOEXEC);
        [[maybe_unused]] const auto written = write(fd, text, size);
        keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(keyboards, seat);
        zwp_virtual_keyboard_v1_keymap(
            keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, static_cast<uint32_t>(size)
        );
        pause(50);
    };
    for (int index = 1; index < argc; ++index) {
        const std::string_view command = argv[index];
        if (command == "move") {
            needPointer();
            const double x = number(index);
            const double y = number(index);
            // The sandbox's output is 1280x800 points.
            zwlr_virtual_pointer_v1_motion_absolute(
                pointer, now(), static_cast<uint32_t>(x * 100), static_cast<uint32_t>(y * 100), 128000, 80000
            );
            zwlr_virtual_pointer_v1_frame(pointer);
            pause(20);
        } else if (command == "pointer") {
            needPointer();
        } else if (command == "press" || command == "release") {
            needPointer();
            press(word(index), command == "press");
        } else if (command == "click") {
            needPointer();
            press("left", true);
            press("left", false);
        } else if (command == "wheel") {
            needPointer();
            const double notches = number(index);
            zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
            zwlr_virtual_pointer_v1_axis_discrete(
                pointer,
                now(),
                WL_POINTER_AXIS_VERTICAL_SCROLL,
                wl_fixed_from_double(notches * 15),
                static_cast<int>(notches)
            );
            zwlr_virtual_pointer_v1_frame(pointer);
            pause(20);
        } else if (command == "finger") {
            needPointer();
            const double step = number(index);
            for (int count = static_cast<int>(number(index)); count > 0; --count) {
                zwlr_virtual_pointer_v1_axis(
                    pointer, now(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(step)
                );
                // Hyprland's axis request resets the source.
                zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_FINGER);
                zwlr_virtual_pointer_v1_frame(pointer);
                pause(12);
            }
            zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_FINGER);
            zwlr_virtual_pointer_v1_axis_stop(pointer, now(), WL_POINTER_AXIS_VERTICAL_SCROLL);
            zwlr_virtual_pointer_v1_frame(pointer);
            pause(20);
        } else if (command == "type") {
            needKeyboard();
            type(word(index));
        } else if (command == "hold") {
            needKeyboard();
            const auto code = static_cast<uint32_t>(number(index));
            key(code, true);
            pause(static_cast<int>(number(index)));
            key(code, false);
        } else if (command == "sleep") {
            pause(static_cast<int>(number(index)));
        } else {
            std::fprintf(stderr, "unknown command %s\n", argv[index]);
            return 2;
        }
    }
    pause(30);
    return 0;
}
