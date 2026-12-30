echo "uiui-kitgallery: every control by mouse, light and dark"
hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
start probe uiui-kitgallery --stats --light; sleep 1.2; X=140 Y=40 # centered on 1280x800
expect "a floating window of 1000x720" "$([[ $(hyprctl clients -j | tr -d ' \n') == *'"at":[140,40],"size":[1000,720]'* ]]; echo $((!$?)))"
shot() { grim -g "$X,$Y 1000x720" "$O/$1.png"; }
at() { echo "$((X + $1)) $((Y + $2))"; }
# Holds a drag from one point to another while the picture is taken.
drag() { # NAME X1 Y1 X2 Y2
    local steps="" i; for i in 1 2 3 4 5 6; do steps+=" move $(at $(($2 + ($4 - $2) * i / 6)) $(($3 + ($5 - $3) * i / 6)))"; done
    /tmp/bin/uiui-inject move $(at $2 $3) press left sleep 120 $steps sleep 700 release left & local job=$!
    sleep .75; shot "$1"; wait $job; sleep .5
}
frames() { stat probe presents; }
shot gallery-light
drag gallery-switch-drag 60 460 76 460
drag gallery-slider-drag 744 460 830 460
drag gallery-tabbar-drag 169 365 230 365
drag gallery-segment-drag 620 365 690 365
drag gallery-lens-drag 260 196 150 150
inject move $(at 546 244) click; sleep .15; shot gallery-merging; sleep .8; shot gallery-merged
# Not the same point again: a new virtual pointer that has not moved enters at -1,-1.
inject move $(at 548 246) click; sleep .9; shot gallery-apart
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .6
inject move $(at 200 554) click; inject move $(at 400 610); inject type '<Hangul>dkssudgktpdy<Space>flsnrtm'
say probe field; saw probe "text=\[안녕하세요 리눅\] preedit=\[스\]" "Hangul in the text field"
shot gallery-korean-input
inject type '<Enter>'; kill $ime
inject move $(at 936 40) click; inject move $(at 990 710); sleep .8; shot gallery-dark
inject move $(at 872 40) click; sleep .8; shot gallery-light-again
say probe quit .4; expect "clean exit" "$(! kill -0 $pid_probe 2>/dev/null; echo $((!$?)))"
never probe "failed|rror" "without errors"
