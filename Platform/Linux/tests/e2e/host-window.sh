echo "UiUi in a window: LinuxHost, IPR on Vulkan"
start probe uiui-host window; sleep 1.2
hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
from[probe]=0
saw probe "built scale=1\.50" "controllers are built with the final scale"
say probe stats; saw probe "glass=unavailable client=1 .*scale=1\.50 .*images=[2-9]" "a window draws its own glass"
grim $O/window.png; grim -s 6 -g "18,18 40x40" $O/corner.png
expect "opaque black where no view is" "$([[ $(pixel 700 650) == 000000 ]]; echo $((!$?)))"
expect "drawn at native resolution" "$([[ $(pixel 208 470) == 3366cc ]]; echo $((!$?)))"
inject move 100 70 click; saw probe "button pressed" "a click presses the button"
hyprctl dispatch 'hl.dsp.window.float({ action = "toggle" })' > /dev/null; sleep .2
for size in "700 600" "801 555" "640 480"; do set -- $size; hyprctl dispatch "hl.dsp.window.resize({ x = $1, y = $2, exact = true })" > /dev/null; sleep .1; done
sleep .3; say probe stats; saw probe "images=[2-9]" "three resizes in a row"
rest probe "window at rest" 3
mark probe; hyprctl dispatch 'hl.dsp.window.close()' > /dev/null; sleep .5
saw probe "close requested" "close request"; saw probe "exit 0" "clean exit"
