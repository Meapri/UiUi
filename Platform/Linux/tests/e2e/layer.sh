echo "wlr-layer-shell"
start back uiui-probe window
start probe uiui-probe osd
from[probe]=0
saw probe "size 280x64 scale 1\.5000 pixels 420x96" "tight 280x64 surface, 420x96 pixels"
hyprctl layers > $O/layers.txt; cat $O/layers.txt
expect "bottom center overlay named os-osd" "$(grep -c 'xywh: 500 640 280 64.*namespace: os-osd' $O/layers.txt) == 1"

echo "input region"
say probe "region none"; INTO=back inject move 640 670 click
never probe "pointer" "an empty region lets the pointer through"
saw back "pointer press 640\.0,670\.0" "the window below gets the click"
say probe "region 100 0 80.5 32"; mark back; inject move 620 650 click
saw probe "pointer press 120\.0,10\.0" "inside the region the layer gets it"
INTO=back inject move 520 650 click
saw back "pointer press 520\.0,650\.0" "left of the region the window gets it"
saw back "pointer enter|pointer motion" "and hovers"
INTO=back inject move 620 690 click; saw back "pointer press" "below the region too"
inject move 680.4 650 click; saw probe "pointer press 180\.4" "a fractional edge grows to the next point"
INTO=back inject move 681.5 650 click; saw back "pointer press" "and no further"
commits=$(stat probe presents); say probe "region all"; expect "changing the region draws nothing" "$(stat probe presents) == commits"
inject move 520 690 click; saw probe "pointer press 20\.0,50\.0" "the whole surface again"

echo "resize, hide and show"
say probe "resize 320 80"; saw probe "size 320x80 scale 1\.5000 pixels 480x120" "new tight size"
expect "resized in place" "$(hyprctl layers | grep -c 'xywh: 480 624 320 80') == 1"
say probe hide .4; saw probe "hidden attached=0 bytes=0" "hidden: no swapchain, no pixel memory"
expect "unmapped" "$([[ $(pixel 640 660) == 3060a0 ]]; echo $((!$?)))"
INTO=back inject move 641 670 click; saw back "pointer press" "nothing is left to click on"
rest probe "hidden layer" 2
say probe show .4; saw probe "size 320x80 scale 1\.5000 pixels 480x120" "shown again at its size"
expect "mapped again" "$(stat probe presents) > commits"
inject move 640 661 click; saw probe "pointer press" "and takes input"
for _ in 1 2 3 4 5; do say probe hide .03; say probe show .03; done; sleep .3
inject move 640 662 click; saw probe "pointer press" "after hiding and showing five times in a row"
rest probe "layer at rest" 3

echo "frames"
updates=$(stat probe updates); say probe "tick 20" .7; after=$(stat probe updates); presents=$(stat probe presents)
echo "        $((after - updates)) updates"
expect "a pending gesture ticks 20 times" "$after - $updates >= 19 && $after - $updates <= 22"
before=$(stat probe presents); say probe "animate 30" .8; after=$(stat probe presents)
expect "30 frames are 30 presents" "$after - $before == 30"
rest probe "after the animation" 2

echo "the output goes away"
start bar uiui-probe bar
from[bar]=0; saw bar "size 1280x40 scale 1\.5000 pixels 1920x60" "stretched bar"
expect "reserved space moves the window" "$(hyprctl clients | grep -c 'at: 0,40') == 1"
say probe quit .3; saw probe "exit 0" "clean exit"
expect "the surface is gone" "$(hyprctl layers | grep -c os-osd) == 0"
hyprctl output create headless > /dev/null; sleep .5; mark bar
hyprctl output remove "$(hyprctl monitors | sed -n 's/^Monitor \([^ ]*\).*/\1/p' | head -1)" > /dev/null; sleep .8
saw bar "closed by the compositor" "the layer is told"
say bar show .6; saw bar "size .* scale" "and maps on the output that is left"
say bar quit .3; saw bar "exit 0" "clean exit"
