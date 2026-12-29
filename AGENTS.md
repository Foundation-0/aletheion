# Working on this repository

This repo is an overlay for an installed Omarchy system (Arch, Hyprland), not a copy of Omarchy. It ships commands,
user services, Hyprland Lua config, an Omarchy plugin and two Qt apps.

- `bin/` commands; `lib/aletheion_os/` the `aletheion` command; `upgrade/profiles.json` what an upgrade installs
- `skills/` the skill installed for agents; update it when `aletheion`'s commands change
- `docs/AGENT_RESEARCH_OS.md` user documentation for `aletheion`

## Rules

- Python is standard library only. Start scripts with `python3 -I -B`, and never rely on `assert`: it vanishes under `-O`.
- Never add kernel or NVIDIA driver packages. Omarchy ships its own module, and `nvidia-open-dkms` conflicts with it.
- Upgrades must work on a running system, change nothing in `plan`, and be undone by `rollback`.
- Hyprland config is Lua. Test it with `Hyprland --verify-config`; Omarchy no longer reads the `.conf` files.
- Take the GPU lease through `aletheion_os.gpu.Lease`, so that `mlos gpu-lease` and the heavy-model loader see it.
- Sign off commits with `git commit -s`.

## Tests

Run every suite as a normal user, in all three modes. As root, two thermal guard tests fail.

```bash
for t in tests/test_*.py; do
  python3 -I -B "$t" && python3 -I -O -B "$t" && python3 -I -B -W error "$t" || break
done
shellcheck -S warning bin/*.sh upgrade/*.sh
```

They need `git`, `rsync` and `bubblewrap`; without a working `bubblewrap` the sandbox escape tests are skipped.
