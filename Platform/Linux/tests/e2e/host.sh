echo "UiUi in a panel: LinuxHost, IPR on Vulkan"
start back uiui-probe window
# Resident GPU memory in KiB, each DRM client once.
memory() { local v=pid_$1; cat /proc/${!v}/fdinfo/* 2>/dev/null | awk '/^drm-client-id/ {id = $2} /^drm-(resident|total)-(system|vram|local|gtt|stolen)/ && !seen[id, $1]++ && /resident/ {n += $2} END {print n + 0}'; }
start probe uiui-host menu-hidden; sleep .3; unshown=$(memory probe)
# The first frame compiles the shaders: the sandbox has no cache, and a busy machine takes seconds.
say probe show .5
for _ in $(seq 50); do [[ $(stat probe presents) == [1-9]* ]] && break; done; sleep .3
from[probe]=0
saw probe "built scale=1\.50 dark=0 width=0" "controllers are built with the final traits"
say probe stats
saw probe "stats glass=active client=0 .*scale=1\.50 .*images=[2-9]" "compositor glass, UiUi's own hidden, 1.5x traits"
glassed() { hyprctl repl "return hl.plugin.lumen_glass.stats().$1" | tail -1 | tr -d '"'; }
expect "one card in the plugin" "$(glassed active_cards) == 1"
grim $O/panel.png; grim -s 6 -g "26,26 40x40" $O/corner.png
expect "the scroll view is on screen" "$([[ $(pixel 208 470) == 3366cc ]]; echo $((!$?)))"
rest probe "panel at rest" 3

echo "input"
inject move 100 70 click; saw probe "button pressed" "a click presses the button"
inject move 200 460 wheel 2; sleep .5; say probe stats; saw probe "offset=[1-9][0-9.]*" "the wheel scrolls"
before=$(recent probe | sed -n 's/.*offset=\([0-9]*\).*/\1/p')
inject move 201 460 finger 8 10; sleep 1.2; say probe stats
after=$(recent probe | sed -n 's/.*offset=\([0-9]*\).*/\1/p'); echo "        $before, then $after points"
expect "and so do two fingers" "$after > $before + 40"
sleep 2.5; rest probe "after the momentum" 2

echo "glass"
say probe "move 10" .6; never probe "failed" "no error"; say probe stats; saw probe "glass=active client=0" "moving glass stays the compositor's"
say probe "fade 0.5" .6; say probe stats; saw probe "glass=active client=0" "so does fading glass"
say probe "fade 1" .6
say probe backdrop .3; say probe stats; saw probe "glass=idle client=1" "glass over content is UiUi's"
expect "and not the plugin's" "$(glassed active_surfaces) == 0"
say probe no-backdrop .3; say probe stats; saw probe "glass=active client=0" "and goes back"
hyprctl plugin unload ~/.local/lib/lumen-glass.so > /dev/null; sleep .4
say probe stats; saw probe "glass=unavailable client=1" "without the plugin all glass is UiUi's"
hyprctl plugin load ~/.local/lib/lumen-glass.so > /dev/null; hyprctl eval 'hl.plugin.lumen_glass.configure({ enabled = true })' > /dev/null; sleep .6
say probe stats; saw probe "glass=active client=0" "until it is back"
say probe dark .4; grim $O/dark.png; never probe "failed" "dark appearance"

echo "hide and show"
shown=$(memory probe); say probe hide .4; hidden=$(memory probe); echo "        GPU memory: $unshown KiB never shown, $shown KiB shown, $hidden KiB hidden"
say probe stats; saw probe "images=0" "hidden: no swapchain"
expect "less video memory" "$hidden < $shown"
rest probe "hidden panel" 2
say probe show .5; say probe stats; saw probe "glass=active client=0 .*images=[2-9]" "shown again"
inject move 101 70 click; saw probe "button pressed" "and works"

echo "Korean into the first responder"
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .6
inject move 200 360 click; inject type 'a<Hangul>gksrmf'; say probe field
saw probe "field text=\[a한\] preedit=\[글\]" "a clicked field takes Latin and Hangul"
inject type '<BS><BS>'; say probe field; saw probe "text=\[a한\] preedit=\[ㄱ\]" "Backspace edits the syllable"
inject type '<BS><BS>'; say probe field; saw probe "text=\[a\] preedit=\[\]" "then committed text"
kill $ime
say probe quit .4; saw probe "exit 0" "clean exit"
never probe "failed|rror" "without errors"
