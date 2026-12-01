-- Aletheion dual-screen keybinds for Omarchy 4.5 / Hyprland 2.0 (Lua `o.bind` / `o.rebind` API).
-- Example snippet: merge into ~/.config/hypr/bindings.lua (or source it from there).
-- `o.bind` adds a new binding; `o.rebind` overrides an existing Omarchy default binding.
-- Install the repo's bin/ scripts into ~/.local/bin first (see docs/ALETHEION_BRIGHTNESS_SYNC_DP3_WAKE_GUARD.md
-- and docs/ALETHEION_WORKER_RADAR.md). `{ locked = true }` keeps the binding active on the lock screen.

-- ScreenPad Plus hardware toggle keys + zero-conflict Super+Alt+P fallbacks
o.bind("XF86Launch6", "Toggle ScreenPad Plus", "$HOME/.local/bin/aletheion-display toggle-pad", { locked = true })
o.bind("XF86Launch7", "Toggle ScreenPad Plus (Launch7)", "$HOME/.local/bin/aletheion-display toggle-pad", { locked = true })
o.bind("XF86Launch1", "Toggle ScreenPad Plus (Prog1)", "$HOME/.local/bin/aletheion-display toggle-pad", { locked = true })
o.bind("XF86DisplayToggle", "Toggle ScreenPad Plus (WMI)", "$HOME/.local/bin/aletheion-display toggle-pad", { locked = true })
o.bind("SUPER + ALT + P", "Toggle ScreenPad Plus", "$HOME/.local/bin/aletheion-display toggle-pad")
o.bind("SUPER + ALT + SHIFT + P", "Cycle Compute / Dual display", "$HOME/.local/bin/aletheion-display cycle-compute")
o.bind("SUPER + ALT + O", "Sleep display (wake on input)", "$HOME/.local/bin/aletheion-display sleep-all --debounce-ms 800 --no-notify")

-- Synced dual-screen brightness (drives both eDP-1 and DP-3 ScreenPad Plus together,
-- 1% hardware floor so DP-3 never blacks out)
o.rebind("XF86MonBrightnessUp", "Brightness up (both screens)", "$HOME/.local/bin/aletheion-brightness-sync up", { locked = true, repeating = true })
o.rebind("XF86MonBrightnessDown", "Brightness down (both screens)", "$HOME/.local/bin/aletheion-brightness-sync down", { locked = true, repeating = true })
o.rebind("SHIFT + XF86MonBrightnessUp", "Brightness maximum (both screens)", "$HOME/.local/bin/aletheion-brightness-sync 100%", { locked = true, repeating = true })
o.rebind("SHIFT + XF86MonBrightnessDown", "Brightness minimum (both screens)", "$HOME/.local/bin/aletheion-brightness-sync 1%", { locked = true, repeating = true })

-- ScreenPad-only brightness (independent of the primary OLED)
o.bind("SUPER + XF86MonBrightnessUp", "ScreenPad Plus brightness up", "brightnessctl -d asus_screenpad set 5%+", { locked = true, repeating = true })
o.bind("SUPER + XF86MonBrightnessDown", "ScreenPad Plus brightness down", "brightnessctl -d asus_screenpad set 5%- --min-value=3", { locked = true, repeating = true })
o.bind("SUPER + ALT + EQUAL", "ScreenPad Plus brightness up (alt)", "brightnessctl -d asus_screenpad set 10%+", { repeating = true })
o.bind("SUPER + ALT + MINUS", "ScreenPad Plus brightness down (alt)", "brightnessctl -d asus_screenpad set 10%- --min-value=3", { repeating = true })

-- Multi-Harness AI Worker Radar: toggle the floating live HUD
o.rebind("SUPER + SHIFT + W", "Worker Radar HUD", "$HOME/.local/bin/aletheion-worker-hud")
