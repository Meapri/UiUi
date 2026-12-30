echo "A lock screen on ext-session-lock-v1: LinuxHost, IPR on Vulkan, with the real input method running"
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .8
start back uiui-probe window
say back text; INTO=back inject type '<Hangul>gk'; say back field; saw back "preedit=\[하\]" "a window composes Hangul"
desktop=$(pixel 640 60)
expect "the session is open" "$(locked) == 0"

echo "lock"
# Every request it sends goes to the log as well.
WAYLAND_DEBUG=client start probe uiui-lock
# The first frame compiles the shaders: the sandbox has no cache.
say probe lock 2.5
from[probe]=0
saw probe "ready session-lock=1" "Hyprland has ext_session_lock_manager_v1"
saw probe "acquired 1" "the lock is acquired"
saw probe "^locked after [0-9]+ ms" "the compositor confirms it: $(recent probe | grep '^locked')"
# After 5 s Hyprland confirms a lock without lock screens too.
expect "because of the lock screen, not its timeout" "$(recent probe | sed -n 's/^locked after \([0-9]*\) ms/\1/p') < 4000"
expect "hyprctl agrees" "$(locked) == 1"
say probe stats; saw probe "stats .*mapped=1 size=1280x800 pixels=1920x1200 scale=1\.50 client=1" "the whole output at 1.5x, with UiUi's glass"
grim $O/locked.png
shown="$(pixel 40 60) $(pixel 120 60)"; expect "the wallpaper covers the window: $shown" "$([[ $shown == 1[9a]4[cd]e[56]\ e[56]4[cd]1[9a] ]]; echo $((!$?)))"
expect "and shows through the glass, refracted" "$([[ $(pixel 520 500) != "$(pixel 520 700)" && $(pixel 520 500) != "$(pixel 600 500)" ]]; echo $((!$?)))"
expect "one frame for a still scene" "$(stat probe presents) <= 3"

echo "at rest"
frames=$(stat probe presents); rest probe "locked" 3
expect "0 frames" "$(stat probe presents) == $frames"

echo "keyboard"
say probe focus .3; say probe stats; saw probe "active=1" "a password field has the keyboard"
inject type 'gksrmf'
saw probe "key sym=67 text=\[g\] caps=0" "keys arrive raw, though the input method was composing Hangul"
say probe field; saw probe "field .*text=\[gksrmf\] preedit=\[\]" "and fill the field without it"
inject type 'a<Caps>a<Caps>a'
expect "Caps Lock is a modifier: $(recent probe | grep '^key sym=[46]1' | tr '\n' ' ')" "$([[ $(recent probe | grep '^key sym=[46]1' | tr '\n' ' ') == 'key sym=61 text=[a] caps=0 key sym=41 text=[A] caps=1 key sym=61 text=[a] caps=0 ' ]]; echo $((!$?)))"
inject type '<Esc><Hangul><Enter>'
saw probe "key sym=ff1b " "Escape"; saw probe "key sym=ff0d " "Return"; saw probe "key sym=ff31 " "even the Hangul key"
say back field; saw back "text=\[\] preedit=\[\]" "and nothing reaches the window behind"
from[probe]=0
expect "a text input exists" "$(recent probe | grep -c 'zwp_text_input_manager_v3.*get_text_input') == 1"
never probe "zwp_text_input_v3[@#][0-9]+\.(enable|set_|commit)" "and was never enabled"
inject move 640 470 click; say probe stats; saw probe "active=1" "the pointer works too"
say probe unfocus .3; rest probe "at rest again" 2

echo "unlock"
say probe unlock .5; saw probe "unlock returned locked=0" "unlock"
expect "hyprctl agrees" "$(locked) == 0"
expect "the desktop is back" "$([[ $(pixel 640 60) == "$desktop" ]]; echo $((!$?)))"
INTO=back inject type '<Hangul>gk'; INTO=back inject type '<Hangul>gk'; say back field
saw back "preedit=\[하\]" "and composes Hangul"
say probe quit .5; saw probe "^exit 0" "clean exit"
from[probe]=0; never probe "failed|rror|warning|still attached" "without errors"

kill $ime
if grep -E '^(WARN|ERR|CRIT).*[Ll]ock' "$XDG_RUNTIME_DIR"/hypr/*/hyprland.log | grep .; then bad "Hyprland's log" "warns about a lock"; else ok "Hyprland has no warning about a lock"; fi
