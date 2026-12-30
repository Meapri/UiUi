echo "uiui-kitgallery: launch, memory, rest"
hyprctl eval 'hl.config({ misc = { enable_anr_dialog = false } })' > /dev/null
launch() { # NAME   microseconds from exec to the first present
    local t0=$(date +%s%N); start $1 uiui-kitgallery --stats --light; sleep .7
    echo "        $1: first present $(( ($(sed -n 's/^presented //p' $O/$1.log) - t0 / 1000) / 1000 )) ms after exec, main ready at $(( ($(sed -n 's/^started //p' $O/$1.log) - t0 / 1000) / 1000 )) ms"
}
launch cold; say cold quit .5
for n in 1 2 3 4; do launch warm$n; say warm$n quit .3; done
launch probe; sleep 1
awk '/^VmRSS|^RssAnon|^RssFile|^RssShmem/ {printf "        %s %.1f MiB\n", $1, $2 / 1024}' /proc/$pid_probe/status
awk '/^Pss:/ {printf "        Pss: %.1f MiB\n", $2 / 1024}' /proc/$pid_probe/smaps_rollup
cat /proc/$pid_probe/fdinfo/* 2>/dev/null | awk '/^drm-client-id/ {id = $2} /^drm-resident/ && !seen[id, $1]++ {n += $2} END {printf "        GPU memory %.1f MiB\n", n / 1024}'
a=$(stat probe presents); rest probe "idle" 3; b=$(stat probe presents)
expect "no frames in 3 s ($a, then $b)" "$a == $b && $a > 0"
# The lens at rest again after a drag, not only before one.
inject move 400 236 press left sleep 80 move 340 200 move 300 190 sleep 60 release left; inject move 1130 750; sleep 1.5
rest probe "idle after dragging the lens" 3
say probe quit .4; never probe "failed|rror" "without errors"
