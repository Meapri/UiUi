-- Private test session: one 1920x1200 output at 1.5x (1280x800 points), undecorated and still.
hl.monitor({ output = "", mode = "1920x1200@60", position = "0x0", scale = 1.5 })
hl.config({
    input = {
        kb_layout = "us",
        kb_options = "korean:ralt_hangul,korean:rctrl_hanja",
        repeat_rate = 31,
        repeat_delay = 250,
        emulate_discrete_scroll = 0, -- would turn injected finger scrolling into wheel clicks
    },
    general = { gaps_in = 0, gaps_out = 0, border_size = 0 },
    decoration = { rounding = 0, blur = { enabled = true }, shadow = { enabled = false } },
    animations = { enabled = false },
    misc = { disable_hyprland_logo = true, disable_splash_rendering = true, force_default_wallpaper = 0 },
    ecosystem = { no_update_news = true, no_donation_nag = true },
    xwayland = { enabled = false },
    debug = { disable_logs = false },
})
require("config.lumenglass")
