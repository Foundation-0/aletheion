# Synced Dual-Screen Brightness & DP-3 Wake-Guard v2

Two cooperating layers keep the ASUS ZenBook Pro Duo UX582HS dual-screen setup
(`eDP-1` 4K OLED + `DP-3` ScreenPad Plus) bright, synchronized, and awake —
without ever fighting user intent or thermal policy.

## 1. `bin/aletheion-brightness-sync` — synced brightness with a 1% hardware floor

Drives `intel_backlight` and `asus_screenpad` **together** through
`brightnessctl` (systemd-logind D-Bus, no sudo required):

```bash
aletheion-brightness-sync up        # +5% on both screens
aletheion-brightness-sync down      # -5% on both screens
aletheion-brightness-sync 40%       # absolute target
aletheion-brightness-sync +10%      # relative target
aletheion-brightness-sync min|max
```

- Strict hardware PWM floor: raw `>= 3` on `asus_screenpad` (3/255 ≈ 1%) and
  `>= 5` on `intel_backlight`, so brightness-down **never extinguishes DP-3**.
- Reads `actual_brightness` (not raw `brightness`, which carries `asus-nb-wmi`
  upper-byte flags on boot).
- When `eDP-1` is intentionally disabled (compute mode), the ScreenPad's own
  level becomes the reference — the disabled primary is never re-enabled.
- Persists the pad raw value to `~/.local/state/aletheion/display_state.json`
  (`saved_screenpad_brightness`) so the wake-guard can restore it later.

## 2. DP-3 Wake-Guard v2 (`bin/aletheion_therm_display_guard.py`)

Hyprland 0.56 emits no `dpms>>`/`dpmsv2>>` socket2 events, so the
`Dp3WakeReconciler` inside the hysteretic thermal daemon polls DPMS state over
the raw Hyprland request socket (`j/monitors all`, ~0.2 ms, zero subprocesses):
every 0.2 s while any output is DPMS-off or screen-sleep is active, otherwise
every 1 s. A `.socket2.sock` listener (auto-reconnect on Hyprland restart)
kicks an immediate re-check on `dpms*`, `monitoradded*`, `monitorremoved*`, and
`configreloaded` events; the thermal loop re-checks every `--interval` as a
safety net.

When DP-3 **should** be on (`pin-on` override, or no override + dual/pad-half
mode + not thermally shed) and `eDP-1` is awake *or intentionally disabled*,
the reconciler:

1. re-enables DP-3 (`hl.monitor` + `hl.dsp.dpms` via `hyprctl eval`), and
2. restores `asus_screenpad` to the clamped saved brightness (3..255, default
   90), verifying `actual_brightness > 0`.

Guarantees:

- An enabled, DPMS-on DP-3 sitting at `actual_brightness == 0` for ≥ 0.8 s is
  **always** restored, even if no DPMS wake transition was caught.
- `pin-off` / `single` / `compute` / thermal shed are never fought.
- A disabled `eDP-1` is **never** re-enabled.
- Unknown Hyprland state (socket not ready at boot) is never treated as
  "disabled".
- Restore clamp 3..255: a mid-fade capture such as 2/255 from `sleep-all` can
  never "restore" a practically dark ScreenPad; a genuine user 1% setting
  survives wake untouched (`bin/aletheion_display.py`
  `resolve_screenpad_restore_brightness`).
- Concurrent read-modify-write races on the shared state file are prevented by
  an advisory `flock` (`.display_guard.lock`).

`bin/aletheion_display.py wake-restore` additionally re-enables DP-3 DPMS
itself when the pad is active but DPMS-off, and reports the `dpms_enable`
result in its JSON.

## Install

```bash
install -m755 bin/aletheion-brightness-sync        "$HOME/.local/bin/aletheion-brightness-sync"
install -m755 bin/aletheion_display.py             "$HOME/.local/bin/aletheion-display"
install -m755 bin/aletheion_therm_display_guard.py "$HOME/.local/bin/aletheion-therm-display-guard"
```

Merge `configs/omarchy-4.5-brightness-radar-keybinds.lua` into
`~/.config/hypr/bindings.lua` for the brightness keys, ScreenPad toggles, and
`SUPER+ALT+O` sleep-all. The thermal daemon ships as
`systemd/aletheion-therm-display-guard.service`.

## Verification

Pure stdlib, zero bare asserts, never touches real hardware (fake Hyprland
UNIX sockets + temp sysfs trees):

```bash
python3 -I -B tests/test_dp3_wake_resume.py
python3 -I -O -B tests/test_dp3_wake_resume.py
python3 -I -B -W error tests/test_dp3_wake_resume.py
python3 -I -B tests/test_aletheion_display_thermal_guard_r5.py
python3 -I -O -B tests/test_aletheion_display_thermal_guard_r5.py
python3 -I -B -W error tests/test_aletheion_display_thermal_guard_r5.py
```
