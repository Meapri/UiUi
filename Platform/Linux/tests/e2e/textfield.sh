echo "LinuxTextField through the real hanul-ime"
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .8
start probe uiui-host window; sleep 1
hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
inject move 200 360 click; say probe field; saw probe "active=[01]" "the field answers"
inject type 'a<Hangul>gksrmf'; saw probe "changed \[a한글\]" "a change includes the syllable being composed"
grim -s 3 -g "20,340 380x40" $O/composing.png
say probe field; saw probe "text=\[a한\] preedit=\[글\].*active=1 blinks=1" "Latin, then Hangul, with a blinking caret"
inject type '<BS><BS>'; say probe field; saw probe "text=\[a한\] preedit=\[ㄱ\]" "Backspace edits the syllable"
inject type 'mf<Enter>'; saw probe "submitted \[a한글\]" "Return ends the syllable and submits"
inject type '<BS>'; say probe field; saw probe "text=\[a한\] preedit=\[\]" "Backspace removes a committed syllable"
inject type 'dlq'; inject move 34 360 click; say probe field
saw probe "text=\[a한입\] preedit=\[\] selection=[01]-[01] " "a click keeps the unfinished syllable"
inject type 'sk'; say probe field; saw probe "preedit=\[나\]" "and the next one starts where it was clicked"
inject type '<Esc>'; saw probe "cancelled" "Escape"
inject move 380 360 click click sleep 40; say probe field; saw probe "selection=[0-9]+-[1-9]" "a double click selects"
grim -s 3 -g "20,340 380x40" $O/selection.png
inject type 'gksrmf<Hanja>1'; say probe field; saw probe "text=\[.*(韓契|한글|韓㐎|契|勿|訖|㐹)" "hanja conversion reaches the text"
echo "        $(recent probe | tail -1)"
echo "at rest"
sleep 11; say probe field; saw probe "active=1 blinks=0" "ten seconds later the caret stands still"
rest probe "focused field" 3
kill $ime
say probe quit .4; saw probe "exit 0" "clean exit"; never probe "failed|rror" "without errors"
