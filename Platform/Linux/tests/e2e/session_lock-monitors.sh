echo "A lock screen, its monitors and a second client"
start probe uiui-lock; say probe lock 2.5; expect "locked" "$(locked) == 1"
echo "monitors"
hyprctl output create headless SECOND > /dev/null; sleep 1.5; say probe stats
saw probe "stats output=SECOND shown=1 mapped=1 .*scale=1\.50" "a monitor plugged in while locked gets a lock screen"
hyprctl output remove SECOND > /dev/null; sleep .6
saw probe "closed SECOND" "and loses it when it is unplugged"; say probe stats
saw probe "stats output=SECOND shown=0 mapped=0" "without a surface left"
hyprctl output create headless SECOND > /dev/null; sleep 1; say probe stats
saw probe "stats output=SECOND shown=1 mapped=1" "again"
hyprctl output remove SECOND > /dev/null; sleep .6
expect "locked all along" "$(locked) == 1"

echo "a second client"
start other uiui-lock; say other lock 1
from[other]=0; saw other "finished locked=0" "is refused"
say other unlock; expect "and cannot unlock" "$(locked) == 1"
say other quit .4; saw other "exit 0" "clean exit"; expect "still locked" "$(locked) == 1"

say probe unlock .5; expect "unlocked" "$(locked) == 0"; say probe quit .5; saw probe "^exit 0" "clean exit"
