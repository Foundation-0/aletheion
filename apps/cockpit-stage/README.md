# cockpit-stage v2.0 (Native Bare-Metal Wayland/OpenGL 4.6 + Qt Quick 6)

Single-binary native Omarchy/Wayland interactive visual stage built for the **ASUS ZenBook Pro Duo UX582HS** (`eDP-1` 4K OLED + `DP-3` ScreenPad Plus) with **zero Chromium**, **zero HTTP/WebSocket/SSE**, and **zero RTX 3080 VRAM footprint** (runs on Intel Iris Xe Mesa OpenGL 4.6).

## Architecture

1. **Zero-Copy POSIX `mmap` Arena + `AF_UNIX` Doorbell (`<100 µs` IPC):**
   - Double-buffered raw `float32` 4D vertex (`Vertex4D`, 32 B) + `uint32` edge index buffers in `$XDG_RUNTIME_DIR/aletheion-cockpit/stage_arena.shm` under lock-free seqlock + Spliceware 256-bit ARX sponge digest.
   - 16-byte non-blocking `AF_UNIX` `SOCK_DGRAM` doorbell (`doorbell.sock`) watched directly in Qt's `epoll` loop.
2. **Dual Live-Scriptable GPU Channels:**
   - **Channel A (OpenGL 4.6 Core `QQuickFramebufferObject`):** Hot-reloaded GLSL shaders + raw `float32` VBO/EBO for 4D→3D $V_{120}/V_{720}$ + ADE Class-I $\{A_2,A_3,D_4,A_7,D_8,E_8\}$, $N$-slider Steklov–Schur Galois-Descent Morph ($N\in\{2,4,6,8,12\}\to 2/(\pi^2 d^2)$), and Kähler–Schur PT-Krein / $F_4$ Bregman curvature.
   - **Channel B (Declarative QML Hot-Swap Slot):** Safe-allowlist declarative QML fragments hot-swapped via `mmap` + doorbell alongside the live Crystal Lattice 4-Lane Epistemic Discovery Hub & fail-closed Slice Assignment.
3. **Direct Hyprland `AF_UNIX` Mode A/B Flip + Touch Telemetry Ring + Superwhisper:**
   - Queries & switches `eDP-1` / `DP-3` over `$XDG_RUNTIME_DIR/hypr/<SIG>/.socket.sock` (zero subprocess forks, zero edits to `~/.config/hypr/*`).
   - Lock-free SPSC telemetry ring (`256 × 128 B`) flushes touch/assignment events to `$XDG_STATE_HOME/aletheion-cockpit/telemetry.ndjson`.

## Build, Test & Launch

```sh
./bin/build
./bin/test
./build/cockpit-stage benchmark-ipc --iters 1000
./build/cockpit-stage status
./build/cockpit-stage               # Launch native Wayland GUI
```

## Keyboard & Touch Shortcuts

| Input | Action |
|---|---|
| `1` / `2` / `3` / `4` | Switch scene (`V120/ADE`, `Steklov`, `Kahler`, `Discovery Hub`) |
| `A` / `B` | Preview Mode A (Stage-Top) / Mode B (Stage-Pad) |
| `Space` | Toggle 4D Hopf/Clifford auto-orbit |
| `V` | Toggle Superwhisper dictation (`Ctrl+Alt+Space`) |
| `R` / `?` / `Q` | Refresh disk receipts / Toggle shortcuts overlay / Quit |
| 1-finger drag / 2-finger pinch / double-tap | Native libinput 4D/3D orbit / zoom / reset camera |
