echo "lumen-glass handshake"
start back uiui-probe window
start probe uiui-probe menu
say probe "card 7 20 20 380 300 24 1" .5
saw probe "glass preparing" "the compositor is asked"
saw probe "draw client=0 compositor=1" "and draws the glass"
never probe "draw client=1" "from the first frame on: none shows the client's"
saw probe "glass active" "active"
expect "never drawn by both or neither" "$(recent probe | grep '^draw' | sort -u | grep -cvE 'client=1 compositor=0|client=0 compositor=1') == 0"
say probe stats; saw probe "glass active confirmed" "the compositor confirms the commit"
glassed() { hyprctl repl "return hl.plugin.lumen_glass.stats().$1" | tail -1 | tr -d '"'; }
expect "one surface with one card in the plugin" "$(glassed active_surfaces) == 1 && $(glassed active_cards) == 1"
c=$(pixel 218 188); echo "        pixel in the card: $c"
expect "no client plate on screen" "$([[ $c != 00c000 ]]; echo $((!$?)))"
rest probe "active glass at rest" 2

echo "opacity"
d1=$(glassed d1); say probe "card 7 20 20 380 300 24 0.5" .3
say probe "animate 20 -0.02" .6
never probe "client=1" "a fade keeps the compositor's glass"
expect "fading rebuilds no blur" "$(glassed d1) == $d1"
expect "and needs no plate" "$(glassed plates) == 0"
say probe "card 7 20 20 380 300 24 1"
echo "second card, then none"
say probe "card 9 20 340 380 120 60 1" .3; expect "two cards" "$(glassed active_cards) == 2"
never probe "client=1" "an added card joins without a flash"
say probe no-cards .3; expect "cleared" "$(glassed active_surfaces) == 0"; saw probe "glass idle" "idle"
say probe "card 7 20 20 380 300 24 1" .4; expect "taken again" "$(glassed active_surfaces) == 1"

echo "hide and show"
say probe hide .3; expect "hiding clears the glass" "$(glassed active_surfaces) == 0 && $(glassed pool_bytes) == 0"
never probe "revoked" "without a revocation"
say probe show .5; saw probe "glass active" "active again after show"
never probe "draw client=1" "without a frame of the client's glass"

echo "plugin unloaded and loaded"
mark probe; hyprctl plugin unload ~/.local/lib/lumen-glass.so > /dev/null; sleep .6
saw probe "glass (fallback|unavailable) \(revoked: revoked_config\)" "revoked with revoked_config"
saw probe "draw client=1 compositor=0" "the client's glass is back"
expect "on screen" "$([[ $(pixel 218 188) == 00c000 ]]; echo $((!$?)))"
rest probe "without the plugin" 2
mark probe; hyprctl plugin load ~/.local/lib/lumen-glass.so > /dev/null; hyprctl eval 'hl.plugin.lumen_glass.configure({ enabled = true })' > /dev/null; sleep .8
saw probe "glass active" "reload: active on the same connection"
saw probe "draw client=0 compositor=1" "one owner"
mark probe; hyprctl eval 'hl.plugin.lumen_glass.configure({ enabled = false })' > /dev/null; sleep .4
saw probe "draw client=1 compositor=0" "disabling returns to the client's glass"
hyprctl eval 'hl.plugin.lumen_glass.configure({ enabled = true })' > /dev/null; sleep .4
say probe quit .3; saw probe "exit 0" "clean exit"
expect "nothing left in the plugin" "$(glassed bindings) == 0 && $(glassed gl_errors) == 0"
