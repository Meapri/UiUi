-- The glass plugin as the scenes expect it: nothing here comes from the configuration of whoever runs them.
-- LUMEN_CONFIG names another file to test with (see sandbox.sh).
pcall(hl.plugin.load, os.getenv("HOME") .. "/.local/lib/lumen-glass.so")
-- Nil on the first parse: Hyprland loads the plugin after it, then reads the configuration again.
local glass = hl.plugin.lumen_glass
if glass then
    local function tone(container, guard)
        return {
            surfaceContainer = container, rim = "#ffffff", caustic = "#ffffff",
            sigma = { 0.0, 0.0, 0.0 }, guard = guard,
        }
    end
    glass.set_palette({
        revision = "test", mode = "light", light = tone("#ffffff", 0.39), dark = tone("#141416", 0.086),
    })
    glass.configure({ enabled = true, budget_mib = 96, adaptive = true, glass_tint = 0.5 })
end
