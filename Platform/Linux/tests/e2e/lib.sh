# Sourced by the sandbox before a scene.
O=/tmp/out; pass=0; fail=0
start() { # NAME BINARY ARGS...   commands go to its stdin through `say`
    local n=$1; shift; mkfifo "/tmp/$n.in"; "$([ -x "/tmp/bin/$1" ] && echo "/tmp/bin/$1" || echo "/tmp/$1")" "${@:2}" < "/tmp/$n.in" > "$O/$n.log" 2>&1 & eval "pid_$n=$!"
    eval "exec {fd_$n}>/tmp/$n.in"; sleep .5
}
say() { local v=fd_$1; mark "$1"; echo "$2" >&"${!v}"; sleep "${3:-.2}"; }
inject() { mark "${INTO:-probe}"; /tmp/bin/uiui-inject "$@"; sleep .1; }
# `saw` looks at the lines since the last `say` or `inject`.
declare -A from
mark() { from[$1]=$(wc -l < "$O/$1.log"); }
recent() { tail -n +$(( ${from[$1]:-0} + 1 )) "$O/$1.log"; }
ok() { echo "  ok    $1"; pass=$((pass + 1)); }
bad() { echo "  FAIL  $1   $2"; fail=$((fail + 1)); }
expect() { if (( $2 )); then ok "$1"; else bad "$1" "($2)"; fi; }
saw() { if recent "$1" | grep -qE -- "$2"; then ok "$3"; else bad "$3" "wanted /$2/, got: $(recent "$1" | tail -n 6 | tr '\n' ';')"; fi; }
never() { if recent "$1" | grep -qE -- "$2"; then bad "$3" "found: $(recent "$1" | grep -E -- "$2" | head -3 | tr '\n' ';')"; else ok "$3"; fi; }
stat() { say "$1" stats; recent "$1" | sed -n "s/.*[ ]$2=\([0-9]*\).*/\1/p" | tail -1; } # NAME FIELD
# Context switches of the process and its CPU ticks, as the kernel counts them.
switches() { local v=pid_$1; awk '/ctxt_switches/ {n += $2} END {print n}' /proc/${!v}/task/*/status; }
ticks() { local v=pid_$1; awk '{print $14 + $15}' "/proc/${!v}/stat"; }
rest() { # NAME LABEL SECONDS   the process must not run at all
    sleep .5; local s=$(switches "$1") t=$(ticks "$1"); sleep "${3:-2}"
    local ds=$(( $(switches "$1") - s )) dt=$(( $(ticks "$1") - t ))
    if (( ds == 0 && dt == 0 )); then ok "$2: 0 wakeups, 0 CPU ticks in ${3:-2} s"; else bad "$2" "$ds wakeups, $dt ticks in ${3:-2} s"; fi
}
pixel() { # X Y   the output's color there, in points, as RRGGBB
    grim -t ppm -g "$1,$2 1x1" - | tail -c 3 | od -An -tx1 | tr -d ' \n'
}
locked() { hyprctl locked -j | grep -q true && echo 1 || echo 0; }
finish() {
    kill -0 "$HPID" 2>/dev/null && ok "the compositor is still alive" || bad "the compositor died" ""
    echo "$pass passed, $fail failed"; cp "$XDG_RUNTIME_DIR"/hypr/*/hyprland.log $O/ 2>/dev/null; kill "$HPID" 2>/dev/null; exit $((fail > 0))
}
