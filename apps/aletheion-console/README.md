# aletheion-console (Native Qt Quick 6 + libvterm Terminal & Touch Deck)

Single-binary native Omarchy/Wayland console for the **ASUS ZenBook Pro Duo
UX582HS**: a bare-metal `libvterm` terminal on the upper 4K OLED (`eDP-1`)
plus a dual-screen Touch Deck on the ScreenPad Plus (`DP-3`). Zero Chromium,
zero HTTP — the deck talks to `cockpit-stage` through the shared zero-copy
POSIX `mmap` arena + `AF_UNIX` doorbell (`../cockpit-stage/src/shm_arena.*`).

## Features

- **Native terminal:** `libvterm` PTY backend (`pty_terminal.*`) rendered as
  raw glyph quads (`terminal_item.*`) — bold/italic/underline/strikethrough,
  true-color, scrollback, zero font fallback surprises.
- **Touch Deck:** scene launchers (V120/ADE, Steklov, Kähler, Discovery hub),
  layout flip, brightness and display controls (`deck_controller.*`,
  `system_commands.*`).
- **Live status:** `status_probe.*` polls the worker radar
  (`~/.local/bin/aletheion-worker-radar --json`) for the CLI-worker chip and
  harness/model breakdown, the swarm feed for deck state, and Hyprland for
  hardware/topology.
- **Narrow-width safe QML:** integer `font.pixelSize` everywhere and elided
  labels so the deck never overflows at 1920×550 half-mode.

## Build, Test & Launch

Requires `qt6-base`, `qt6-declarative`, `libvterm`, and a C++20 compiler.

```sh
./bin/build                # qmake6 + make -> build/aletheion-console
./bin/test                 # offscreen QtTest suite (status probe parsers)
./build/aletheion-console  # launch
```

The app and the test suite compile the exact same objects via `sources.pri`.

## License

MIT. See [LICENSE](LICENSE).
