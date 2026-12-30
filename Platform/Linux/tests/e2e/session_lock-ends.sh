echo "unlocked by the Return key, and exits at once"
start enter uiui-lock; say enter lock 2; say enter arm
expect "locked" "$(locked) == 1"
INTO=enter inject type '<Enter>'; sleep .5
saw enter "unlocked by Return locked=0" "Return"; saw enter "^exit 0" "clean exit"
expect "the session is open" "$(locked) == 0"

echo "whatever goes wrong, it stays locked"
start lost uiui-lock; say lost lock 2; expect "locked" "$(locked) == 1"
say lost abandon .4; saw lost "abandoned" "the lock is destroyed without unlocking"
expect "still locked" "$(locked) == 1"
say lost quit .4; saw lost "^exit 0" "no protocol error"; expect "still locked without the client" "$(locked) == 1"
hyprctl eval 'hl.config({ misc = { allow_session_lock_restore = true } })' > /dev/null
start killed uiui-lock; say killed lock 2; from[killed]=0; saw killed "^locked after" "a new client takes the lock over"
kill -9 $pid_killed; sleep .4; expect "still locked after it was killed" "$(locked) == 1"
start last uiui-lock; say last lock 2; say last unlock .4; expect "and the next one unlocks" "$(locked) == 0"
say last quit .4; saw last "^exit 0" "clean exit"
