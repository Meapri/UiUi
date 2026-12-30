echo "Hovering, fading, scrolling and dragging over compositor glass"
start back uiui-probe window
start probe uiui-host controls; sleep 1.5
glassed() { hyprctl repl "return hl.plugin.lumen_glass.stats().$1" | tail -1 | tr -d '"'; }
# The panel is at 8,8. Glass: the card, three rows of the list (only the first is in it), the card below.
say probe controls; saw probe "glass=ccuuc" "a row scrolled out of the list leaves the card below it alone"
expect "three cards in the plugin" "$(glassed active_cards) == 3"

# The injected mouse leaves the surface when it goes away, so it stays for as long as it is looked at.
hold() { mark probe; /tmp/bin/uiui-inject "$@" sleep 60000 & mouse=$!; }
drop() { kill $mouse; wait $mouse 2>/dev/null; }

echo "hover"
hold move 700 400 move 200 40 sleep 30 move 210 45 sleep 30 move 200 300 sleep 30 move 200 40; sleep .4
hovers=$(recent probe | grep -o 'hover .*' | tr '\n' ' ')
expect "the cursor enters a view, moves, leaves and comes back: $hovers" "$([[ $hovers == "hover began hover ended hover began " ]]; echo $((!$?)))"
say probe controls; saw probe "pointers=0 draws=0" "UiUi draws no pointer"
rest probe "hovering at rest" 1
say probe hide .3; saw probe "hover cancelled" "hiding ends the hover"
say probe show .6; saw probe "hover began" "shown again under the cursor"
drop

echo "drag a slider"
hold move 198 78 press left sleep 60 move 215 78 sleep 60 move 230 78; sleep .7
say probe controls; saw probe "glass=ccuuc lift=1\.0 value=0\.[56]" "the lifted droplet leaves every card to the compositor"
expect "still three" "$(glassed active_cards) == 3"
grim -s 3 -g "28,28 380x180" $O/slider.png
drop; sleep .9; say probe controls; saw probe "glass=ccuuc lift=0\.0" "and so does lowering it"

echo "segments"
for n in 1 2 0; do
    inject move $((105 + n * 113)) 156 click; sleep .5; say probe controls; saw probe "segment=$n" "segment $n"
done
# What IPR cannot draw it reports, and draws as a checkerboard instead.
if grep "^IPR " $O/probe.log | head -3 | grep .; then bad "segments on glass" "content not drawn"; else ok "every frame of the labels' crossfade is drawn"; fi
grim -s 3 -g "28,28 380x180" $O/segments.png

echo "scroll"
say probe "offset 140" .3; say probe controls; saw probe "glass=cucuc" "the next row takes the place of the first"
say probe "offset 0" .3

echo "fade"
say probe "fade 0.5" .5; expect "a translucent card" "$(glassed active_cards) == 3"
say probe "fade 0" .5; say probe controls; saw probe "glass=ucuuc" "faded out it is handed back"
expect "and gone from the plugin" "$(glassed active_cards) == 2"
say probe "fade 1" .5; say probe controls; saw probe "glass=ccuuc" "and it returns"
rest probe "at rest" 1
say probe quit .4; saw probe "exit 0" "clean exit"; never probe "failed|rror" "without errors"
