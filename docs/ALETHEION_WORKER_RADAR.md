# OS Multi-Harness AI Worker Radar

`bin/aletheion-worker-radar` is a read-only, stdlib-only `/proc` scanner that
reports every active AI worker on the machine — direct CLI harnesses, hosted
Node/Python harnesses, Antigravity swarm members, and the heavy-model GPU lock
— in under 30 ms per foreground call.

## How it works

- Classifies processes by `argv`/`comm` into harness + kind (`worker`, `tui`,
  `daemon`), distinguishing headless `-p`/`--print` runs from interactive TUIs.
- Parses `--model` / `-m` / `--fallback-model` flags for the model column.
- Reads the Antigravity swarm `members.json` / `swarm.json` state for swarm
  phase/role, and the heavy-model GPU lock for VRAM lease status.
- GPU lock state is cached for 3 s and refreshed by a detached child
  (`--refresh-gpu`), so bar polls never block on `nvidia-smi`.
- Graceful on vanished PIDs; zero network; zero writes outside its cache.

## Modes

```bash
aletheion-worker-radar --json           # full worker list (console/deck wiring)
aletheion-worker-radar --bar            # compact bar payload {text, tooltip, class, total}
aletheion-worker-radar --waybar         # waybar-compatible JSON payload
aletheion-worker-radar --hud            # full-screen ANSI radar (foot window)
aletheion-worker-radar --hud --once     # single frame
```

## Omarchy top-bar widget

`omarchy-plugins/aletheia.worker-radar/` is a drop-in Omarchy bar plugin
(manifest + Quickshell `BarWidget.qml` + i18n):

```bash
mkdir -p "$HOME/.config/omarchy/plugins"
cp -r omarchy-plugins/aletheia.worker-radar "$HOME/.config/omarchy/plugins/"
```

Enable `aletheia.worker-radar` in the Omarchy shell plugin settings. The widget
polls `--waybar` every 2 s, shows `◈ <active-count>` (urgent tint when a
heavy harness or the GPU lock is active), lists every worker/model/task in the
tooltip, left-clicks to toggle the floating HUD, and right-clicks to refresh.
Radar output is treated as untrusted text and sanitized before it reaches any
QML `Text` sink.

## Floating HUD toggle (`SUPER+SHIFT+W`)

`bin/aletheion-worker-hud` toggles a floating `foot` window
(`--app-id aletheion-worker-hud`) running `aletheion-worker-radar --hud`:
if the HUD window exists it is closed, otherwise a fresh one is launched.

```bash
install -m755 bin/aletheion-worker-radar "$HOME/.local/bin/aletheion-worker-radar"
install -m755 bin/aletheion-worker-hud   "$HOME/.local/bin/aletheion-worker-hud"
```

Bind it via `configs/omarchy-4.5-brightness-radar-keybinds.lua`:

```lua
o.rebind("SUPER + SHIFT + W", "Worker Radar HUD", "$HOME/.local/bin/aletheion-worker-hud")
```

`aletheion-console` consumes the same radar over `--json` for its live
"CLI workers" status chip and Touch Deck breakdown.

## Verification

```bash
python3 -I -B tests/test_worker_radar.py
python3 -I -O -B tests/test_worker_radar.py
python3 -I -B -W error tests/test_worker_radar.py
```

The suite fakes `/proc` trees, swarm state, and GPU locks in temp dirs — it
never inspects real processes or touches hardware.
