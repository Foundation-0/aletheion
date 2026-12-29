# aletheia-shell

Exoskeleton for zero-loss Antigravity research-swarm migration, Ring-0 GPU workstation provisioning, and continual-toroid ScreenPad Plus telemetry on the **ASUS Zenbook Pro Duo** (`RTX 3080`, `32 GiB RAM`, AMD Ryzen / Intel dual-display).

## Agents, Research and Local Inference on a Running System

Already running Omarchy? Upgrade it in place, with no boot drive, installer or reboot:

```bash
./bin/aletheion upgrade plan    # shows every change, makes none
./bin/aletheion upgrade apply   # asks first, takes a snapshot, can be rolled back
```

| Command | What it does |
|---|---|
| `aletheion job` | Queues work from many agents and runs GPU jobs one at a time, under the same lease as `mlos gpu-lease` |
| `aletheion sandbox` | Runs an agent without your SSH keys, logins or other repositories; `--worktree` gives it its own branch |
| `aletheion lab` | Records each experiment's code, hardware, log and metrics, and tests whether two configurations differ |
| `aletheion infer` | Says whether a GGUF fits in VRAM, serves it, and measures latency and throughput |
| `aletheion mcp` | Offers the queue, ledger and local models to agents as tools |
| `aletheion doctor` | Finds what is broken after an upgrade and says how to fix it |

See [docs/AGENT_RESEARCH_OS.md](docs/AGENT_RESEARCH_OS.md) for the profiles, the examples and the limits.

## Three-Layer Architecture

`aletheia-shell` composes three orthogonal layers with zero external Python runtime dependencies (Python 3 stdlib only, exact integer / `Fraction` arithmetic, zero bare `assert`s):

1. **Omarchy Base (Arch Linux + Hyprland + Btrfs):** Wayland tiling compositor driving the upper primary display and lower ScreenPad Plus on the integrated GPU, with atomic Btrfs snapshots for single-reboot recovery.
2. **`Moissanite-Labs/ml-os` Ring-0 Hardware Workbench:** Locks discrete RTX 3080 desktop VRAM at `0 MiB`, provides read-only hardware introspection (`mlos probe --json`), atomic GPU leases (`mlos gpu-lease`), and deterministic provenance receipts (`mlos stamp-run`).
3. **`aletheia-shell` Epistemic Exoskeleton:**
   - `bin/freeze-for-migration.sh`: Quiesces and checkpoints SQLite WAL databases (`PRAGMA wal_checkpoint(TRUNCATE)` + `PRAGMA integrity_check`), stages `$HOME/.gemini/antigravity-cli`, `$HOME/.gemini/config`, and `$EXPEDITION_DIR`, and emits deterministic `MIGRATION_SHA256SUMS` + `MIGRATION_RECEIPT.json`.
   - `bin/restore-and-verify.sh`: Restores onto the target host while preserving target OAuth credentials unless `--include-auth` is passed, strips stale `presence/*.lock` files, runs `bin/verify_epistemic_integrity.py` fail-closed, and prints `agy --resume <CID>`.
   - `bin/verify_epistemic_integrity.py`: Pure-stdlib, symlink-refusing, zero-float verifier checking SHA-256 manifest completeness, SQLite `PRAGMA integrity_check == 'ok'`, strict `board.jsonl` monotonic sequence continuity, and `swarm.json` / `members.json` member-DB pairing.
   - `bin/toroid-hud.py`: Pure-stdlib, zero-float continual-toroid telemetry dashboard (`--once --json` for watchdogs and `--watch` ANSI display for the ScreenPad Plus) computing sliding-window rotational transform `iota_W = N_poloidal(W) / W`, cartographer/weaver silence gaps, live `CS-01` / `CS-22` / `CS-23` status, `/proc/meminfo` memory/swap, and optional `nvidia-smi` RTX 3080 VRAM & Ring-0 `0 MiB` desktop check.
   - `bin/bootstrap-zenbook.sh`: Idempotent post-Omarchy setup script installing packages, verifying `mise`/`vibe`/`elan`, cloning `Moissanite-Labs/ml-os`, running `mlos probe --json`, and wiring Hyprland + user-level `systemd` 30-minute toroid watchdog units.

## Dual-Partition External Drive Layout

For fast, air-gapped transfer onto a fresh Zenbook Pro Duo installation, partition the external NVMe/SSD into two partitions:

| Partition | Filesystem | Label | Purpose |
|---|---|---|---|
| Part 1 (`8–16 GiB`) | `FAT32` / ISO | `OMARCHY_BOOT` | Bootable Omarchy / Arch Linux live installer |
| Part 2 (remainder) | `ext4` (`0o700` staging root) | `ALETHEIA_DATA` | Local air-gapped migration bundle (`payload/`, `MIGRATION_SHA256SUMS`, `MIGRATION_RECEIPT.json`) |

If an external drive is unavailable, pack the verified staging directory into a client-side encrypted archive (`age` or `gpg --symmetric --cipher-algo AES256`) before uploading to external storage and verify `MIGRATION_SHA256SUMS` locally after decryption.

## Four-Step Zero-Loss Migration Workflow

### Step 1 — Quiesce and Freeze on Source Host

Exit all running `agy` / `antigravity` processes, then freeze onto the mounted `ALETHEIA_DATA` partition:

```bash
./bin/freeze-for-migration.sh \
  --dest /run/media/$USER/ALETHEIA_DATA/migration-bundle \
  --gemini-dir "$HOME/.gemini" \
  --expedition-dir "$HOME/Projects/expedition" \
  --full
```

Pass `--slim` to skip historical `symbiosis/round3` and `symbiosis/round4` caches, or `--dry-run` to preview without touching disk.

### Step 2 — Bootstrap the Zenbook Pro Duo (Post-Omarchy)

After booting into Omarchy on the Zenbook Pro Duo:

```bash
./bin/bootstrap-zenbook.sh --ml-os-dir "$HOME/Projects/ml-os"
```

Preview every action safely first with `./bin/bootstrap-zenbook.sh --dry-run`.

### Step 3 — Restore and Fail-Closed Integrity Verification

```bash
./bin/restore-and-verify.sh \
  --src /run/media/$USER/ALETHEIA_DATA/migration-bundle \
  --gemini-dir "$HOME/.gemini" \
  --expedition-dir "$HOME/Projects/expedition"
```

Existing `$HOME/.gemini/oauth_creds.json` and `$HOME/.gemini/antigravity-cli/installation_id` files on the target host are preserved by default (pass `--include-auth` only when intentionally copying credentials to a trusted single-owner host).

### Step 4 — Resume the Swarm and Launch ScreenPad Plus HUD

```bash
agy --resume <CID>
python3 -I -B ./bin/toroid-hud.py --watch \
  --board "$HOME/.gemini/antigravity-cli/brain/<CID>/.system_generated/swarm/board.jsonl" \
  --members "$HOME/.gemini/antigravity-cli/brain/<CID>/.system_generated/swarm/members.json" \
  --atlas "$HOME/Projects/expedition/cartography/UNIFIED_OPERATOR_ATLAS.md"
```

## Verification and Quality Gates

All Python tools are pure stdlib, zero-float, zero-bare-assert, and bit-identical across all three standard isolated modes:

```bash
bash -n bin/*.sh
python3 -I -B tests/test_aletheia_shell_r5.py
python3 -I -O -B tests/test_aletheia_shell_r5.py
python3 -I -B -W error tests/test_aletheia_shell_r5.py
python3 -I -B bin/verify_epistemic_integrity.py --self-test
python3 -I -B bin/toroid-hud.py --self-test
```

See [docs/ZENBOOK_PRO_DUO_PLAYBOOK.md](docs/ZENBOOK_PRO_DUO_PLAYBOOK.md) for AMD Ryzen / Intel iGPU PRIME offload configuration, ScreenPad Plus scaling, and the `32 GiB` swarm concurrency profile.

## Native Desktop Apps & OS Workers

Companion modules for the dual-screen OS demo video — source-only, stdlib Python + native Qt 6, zero Chromium:

| Module | Path | What it does |
|---|---|---|
| `cockpit-stage` v2.0 | [`apps/cockpit-stage/`](apps/cockpit-stage/README.md) | Bare-metal OpenGL 4.6 glowing 4D→3D mathematical stage (V120/ADE polytopes, Steklov–Schur Galois descent, Kähler–Bregman curvature, live discovery hub) with zero-copy `mmap` + `AF_UNIX` doorbell IPC and hot-swappable QML. |
| `aletheion-console` | [`apps/aletheion-console/`](apps/aletheion-console/README.md) | Qt Quick 6 + `libvterm` native terminal with dual-screen Touch Deck and live worker-radar JSON status. |
| Brightness sync + DP-3 wake-guard | `bin/aletheion-brightness-sync`, `bin/aletheion_display.py`, `bin/aletheion_therm_display_guard.py` | Synced dual-screen brightness with a 1% hardware floor, plus DP-3 wake-on-resume backlight reconciliation ([docs](docs/ALETHEION_BRIGHTNESS_SYNC_DP3_WAKE_GUARD.md)). |
| Worker radar | `bin/aletheion-worker-radar`, `bin/aletheion-worker-hud`, `omarchy-plugins/aletheia.worker-radar/` | Read-only `/proc` multi-harness AI worker telemetry: Omarchy top-bar widget, floating HUD (`SUPER+SHIFT+W`), JSON/bar/waybar modes ([docs](docs/ALETHEION_WORKER_RADAR.md)). |

Keybind examples (Omarchy 4.5 / Hyprland 2.0 Lua): [`configs/omarchy-4.5-brightness-radar-keybinds.lua`](configs/omarchy-4.5-brightness-radar-keybinds.lua).

New-module verification (pure stdlib, three isolated modes):

```bash
python3 -I -B tests/test_aletheion_os.py
python3 -I -B tests/test_worker_radar.py
python3 -I -B tests/test_dp3_wake_resume.py
python3 -I -B tests/test_aletheion_display_thermal_guard_r5.py
```

The native apps build with `qmake6` + `make` via each app's `bin/build` and run their offscreen QtTest suites via `bin/test`.

## License

Apache License 2.0. See [LICENSE](LICENSE).
