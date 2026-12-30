echo "Korean input through the real hanul-ime"
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .8
start probe uiui-probe window
say probe text .3
inject type 'ab'; say probe field; saw probe "field text=\[ab\] preedit=\[\]" "Latin text passes through"
inject type '<Hangul>g'; say probe field; saw probe "text=\[ab\] preedit=\[ㅎ\]" "ㅎ is preedit"
inject type 'k'; say probe field; saw probe "preedit=\[하\]" "하"
inject type 's'; say probe field; saw probe "text=\[ab\] preedit=\[한\]" "한"
inject type 'r'; say probe field; saw probe "text=\[ab한\] preedit=\[ㄱ\]" "the next syllable commits it"
inject type 'mf'; say probe field; saw probe "text=\[ab한\] preedit=\[글\]" "글"
inject type '<BS>'; say probe field; saw probe "text=\[ab한\] preedit=\[그\]" "Backspace takes one jamo"
inject type 'f<Space>dlqfur'; say probe field; saw probe "text=\[ab한글 입\] preedit=\[력\]" "words"
inject type '.'; say probe field; saw probe "text=\[ab한글 입력\.\] preedit=\[\]" "punctuation commits"
inject type 'gksrmf<Hanja>' ; inject type '1' ; say probe field
saw probe "field text=\[ab한글 입력\.한(契|勿|訖|㐹|契)\] preedit=\[\]" "hanja replaces committed text (surrounding text and delete_surrounding_text)"
grep '^field' $O/probe.log | tail -1
inject type 'rk'; say probe field; saw probe "preedit=\[가\]" "composing"
say probe no-text; say probe field; inject type 'x'
saw probe "key 45 text=\[x\]" "without a text view keys arrive as they are"
say probe text .2; inject type 'sk<Space>'; say probe field; saw probe "나 *\] preedit=\[\]" "and it works again afterwards"
# Without the pings Hyprland sends to every window (see window.sh).
hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
rest probe "focused text field" 3
kill $ime
