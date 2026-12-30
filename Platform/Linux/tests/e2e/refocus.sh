echo "Korean after the keyboard went to another window and came back"
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .8
start one uiui-host window; sleep 1; hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
say one focus .3; INTO=one inject type '<Hangul>gks'; say one field; saw one "preedit=\[한\]" "Hangul in the first window"
start two uiui-host window; sleep 1; say two focus .3
say one field; saw one "text=\[한\] preedit=\[\].*active=0" "which keeps its syllable"
INTO=two inject type 'rmf'; say two field; saw two "text=\[\] preedit=\[글\]" "in the second"
say two quit .6; saw two "exit 0" "which closes"
say one clear; INTO=one inject type 'gksrmf'; say one field; saw one "text=\[한\] preedit=\[글\]" "and in the first again"
kill $ime
