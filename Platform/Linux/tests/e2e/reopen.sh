kind=${kind:-menu}
echo "Korean every time the $kind panel opens"
/tmp/hanul-ime 2> $O/ime.log & ime=$!; sleep .8
start back uiui-probe window
say back text
INTO=back inject type '<Hangul>gk'; say back field; saw back "preedit=\[하\]" "Hangul in the window behind"
INTO=back inject type '<BS><BS>'
start probe uiui-host $kind; sleep 1.2; say probe focus .3
for round in 1 2 3; do
    say probe clear; inject type 'gksrmf'; say probe field
    saw probe "text=\[한\] preedit=\[글\].*active=1" "open $round: Hangul"
    # Hidden in the middle of a syllable, which stays as text.
    say probe hide .4; say probe field; saw probe "text=\[한글\] preedit=\[\].*active=0" "closed: the syllable is text"
    INTO=back inject type 'gk'; say back field; saw back "preedit=\[하\]" "the window behind composes"
    INTO=back inject type '<BS><BS>'
    say probe show .5
done
echo "hidden and shown at once"
printf 'clear\nhide\nshow\n' >&"$fd_probe"; sleep .6
inject type 'gksrmf'; say probe field; saw probe "text=\[한\] preedit=\[글\].*active=1" "Hangul"
kill $ime
say probe quit .4; saw probe "exit 0" "clean exit"; never probe "failed|rror" "without errors"
