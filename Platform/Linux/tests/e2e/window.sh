echo "xdg-shell window"
start probe uiui-probe window
from[probe]=0
saw probe "capabilities layer=1 fractional=1 cursor=1 text=1 .*glass=1" "every protocol is bound"
saw probe "size 1280x800 scale 1\.5000 pixels 1920x1200" "1.5x: 1280x800 points are 1920x1200 pixels"
expect "the first buffer already has the final scale" "$(recent probe | grep -c '^size') == 1"
saw probe "state activated=1" "activated"
hyprctl clients > $O/clients.txt
expect "title and app id" "$(grep -c 'title: 프로브 Probe' $O/clients.txt) == 1 && $(grep -c 'class: uiui-probe' $O/clients.txt) == 1"
expect "drawn at native resolution" "$([[ $(pixel 200 600) == 3060a0 ]]; echo $((!$?)))"

inject move 300.5 200.25
saw probe "pointer (enter|motion) 300\.5,200\.2.* fresh=1" "pointer position with a fraction and a current time"
inject press left; saw probe "pointer press .* button=0x110 buttons=1" "left press"
inject press left press right release left release right
saw probe "pointer press .* button=0x111 buttons=3" "two buttons held"
saw probe "pointer release .* button=0x111 buttons=0" "both released"
inject wheel 2; saw probe "scroll wheel delta=30.0 notches=2.00 stopped=0" "wheel notches"
inject finger 6 5; saw probe "scroll finger delta=6.0" "smooth trackpad scroll"
saw probe "scroll finger delta=0.0 .*stopped=1" "the lifted fingers end it"
inject type 'aB'
saw probe "key 30 text=\[a\] pressed=1 repeats=0 modifiers=0" "key with its text"
saw probe "key 48 text=\[B\] pressed=1 repeats=0 modifiers=1" "Shift"
inject hold 45 700
repeats=$(recent probe | grep -c "key 45 text=\[x\] pressed=1 repeats=1")
echo "        $repeats repeats in 450 ms after the 250 ms delay at 31 Hz"
expect "key repeat follows the compositor's rate and delay" "$repeats >= 12 && $repeats <= 16"
say probe "cursor"; say probe redraw

say probe "animate 30" 1
expect "30 animation frames take 30 presents" "$(stat probe presents) >= 30"
hyprctl dispatch 'hl.dsp.window.float({ action = "toggle" })' > /dev/null; sleep .3
mark probe; hyprctl dispatch 'hl.dsp.window.resize({ x = 500, y = 333, exact = true })' > $O/resize.txt; sleep .4
saw probe "size 500x333 scale 1\.5000 pixels 750x500" "resize: 333 points round to 500 pixels"

# Hyprland pings windows every 1.5 s to find hung ones; that answer is the protocol's, not the loop's.
hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
rest probe "window at rest" 3

mark probe; hyprctl dispatch 'hl.dsp.window.close()' > $O/close.txt; sleep .5
saw probe "close requested" "close request"
saw probe "hidden attached=0 bytes=0" "the swapchain is gone"
saw probe "exit 0" "clean exit"
