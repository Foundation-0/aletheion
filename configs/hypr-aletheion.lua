-- Aletheion for Omarchy 4 (Hyprland's Lua configuration). Installed to
-- ~/.config/hypr/aletheion.lua by `aletheion upgrade`, and loaded from hyprland.lua.

-- Replaces Omarchy's Omawrite binding; change the keys here if you use that.
o.rebind("SUPER + SHIFT + W", "Worker Radar HUD", "$HOME/.local/bin/aletheion-worker-hud")

o.window("^aletheion-worker-hud$", { float = true, size = { 1100, 560 }, center = true })
