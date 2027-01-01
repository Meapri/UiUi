#!/usr/bin/env bash
# run.sh BUILD OUTDIR [SCENE...]   every scene in its own sandbox, E2E_JOBS of them side by side
#
# The scenes wait fixed times for what they check. All at once, a dozen compositors starve each other of them.
here=$(dirname "$(realpath "$0")"); build=$1; out=$2; shift 2
# The host scenes need a build inside UiUi (see ../CMakeLists.txt).
[ $# -gt 0 ] || set -- window layer glass ime $([ -x "$build/tests/uiui-host" ] && echo host host-window textfield reopen reopen-exclusive refocus controls session_lock session_lock-monitors session_lock-ends)
for s in "$@"; do
    while (( $(jobs -rp | wc -l) >= ${E2E_JOBS:-3} )); do wait -n; done
    mkdir -p "$out/$s"; bash "$here/sandbox.sh" "$build" "$out/$s" "$s.sh" > "$out/$s/result.txt" 2>&1 & p+=($!)
done
code=0; i=0
for s in "$@"; do wait "${p[i++]}" || code=1; echo "== $s"; grep -v '^dbus-daemon' "$out/$s/result.txt"; done
exit $code
