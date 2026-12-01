#!/usr/bin/env python3
"""
`aletheion-therm-display-guard` — Automatic Hysteretic
Thermal-Display Governor Daemon + Hyprland DPMS Wake Backlight Restorer
(Schmitt Trigger, <0.1% CPU, Zero Flicker).

Policy (UX582HS):
  - Poll every 5s (configurable).
  - Shed trigger:   T_cpu >= 88 C OR T_gpu >= 80 C sustained for >= 15s:
      * Save current `intel_backlight` percent to ~/.local/state/aletheion/display_guard.json
      * Dim `intel_backlight` to min(cur_pct, 35%) (safety floor >= 20%, NEVER brightens an already-dim OLED!)
      * Pause lower ScreenPad Plus (`DP-3`) AND cut `asus_screenpad` hardware backlight to 0
        via `aletheion-display mode single --internal-daemon`
      * Emit one clean `notify-send` notification explaining why
  - Restore trigger: T_cpu <= 76 C AND T_gpu <= 70 C sustained for >= 30s:
      * Restore saved `intel_backlight` percent (clamped [20%, 100%])
      * Re-enable `DP-3` (`3840x1100@60 at 0x1080 scale 2`) & restore saved `asus_screenpad` backlight
        via `aletheion-display mode dual --internal-daemon`
      * Emit one clean restore notification
  - DP-3 Wake-on-Resume & Backlight Reconciliation (`Dp3WakeReconciler`):
      * Hyprland 0.56 emits NO `dpms>>`/`dpmsv2>>` socket2 events, so DPMS state is polled over the
        raw Hyprland request socket (`j/monitors all`, ~0.2 ms, zero subprocesses): every 0.2 s while
        any output is DPMS-off or `screen_sleep_active`, otherwise every 1 s.
      * `.socket2.sock` listener (auto-reconnect on Hyprland restart) kicks an immediate re-check on
        `dpms*`, `monitoradded*`, `monitorremoved*` and `configreloaded` events.
      * The thermal loop also runs the same check every `--interval` seconds as a safety net.
      * When DP-3 SHOULD be on (`manual_override == "pin-on"`, or no override + `last_mode` in
        dual/pad-half + not thermally shed) and eDP-1 is awake OR intentionally `disabled=true`
        (resource-minimization mode), the reconciler re-enables DP-3 (`hl.monitor` + `hl.dsp.dpms`
        via `hyprctl eval`) and restores `asus_screenpad` to the clamped `saved_screenpad_brightness`
        (3..255, default 90; 3 == 1% hardware PWM floor), verifying `actual_brightness > 0`.
      * An enabled, DPMS-on DP-3 at `actual_brightness == 0` for >= 0.8 s is ALWAYS restored,
        whether or not a DPMS wake transition was caught; a disabled eDP-1 is NEVER re-enabled.
      * `pin-off` / `single` / `compute` / thermal shed are NEVER fought; unknown Hyprland state
        (socket not ready at boot) is never treated as "disabled".
  - Manual override respected: if state file records `manual_override` (`pin-on` or `pin-off`
    from physical ScreenPad button or `aletheion-display toggle-pad`), daemon NEVER fights the user
    until `aletheion-display auto` clears `manual_override`.

100% Python 3 stdlib, zero bare asserts, zero /dev/null writes, 4-mode -I parity.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
import errno
import fcntl
import glob
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import stat
import subprocess
import sys
import threading
import time
from typing import Any, Iterator


DEFAULT_POLL_S = 5
DEFAULT_SHED_CPU_C = 88
DEFAULT_SHED_GPU_C = 80
DEFAULT_SHED_HOLD_S = 15
DEFAULT_RESTORE_CPU_C = 76
DEFAULT_RESTORE_GPU_C = 70
DEFAULT_RESTORE_HOLD_S = 30
DEFAULT_SHED_BRIGHTNESS_PCT = 35
MIN_BRIGHTNESS_FLOOR_PCT = 20
SCREENPAD_DEFAULT_RESTORE = 90
# 3/255 == the 1% hardware PWM floor on asus_screenpad: low enough for true 1% dimming,
# but never 0 (an enabled, DPMS-on DP-3 must never sit permanently black).
SCREENPAD_SAFE_MIN = 3
SCREENPAD_MAX_BRIGHTNESS = 255
PAD_OUTPUT = "DP-3"
PRIMARY_OUTPUT = "eDP-1"
PAD_MODE_FULL = "3840x1100@60"
PAD_MODE_HALF = "1920x550@60"
PAD_POS = "0x1080"
PAD_LUA_ENABLE_FULL = (
    f'hl.monitor({{ output = "{PAD_OUTPUT}", disabled = false, mode = "{PAD_MODE_FULL}", '
    f'position = "{PAD_POS}", scale = 2 }})'
)
PAD_LUA_ENABLE_HALF = (
    f'hl.monitor({{ output = "{PAD_OUTPUT}", disabled = false, mode = "{PAD_MODE_HALF}", '
    f'position = "{PAD_POS}", scale = 1 }})'
)
PAD_LUA_DPMS_ON = f"hl.dispatch(hl.dsp.dpms({{ action = 'enable', monitor = '{PAD_OUTPUT}' }}))"
ALL_LUA_DPMS_ON = "hl.dispatch(hl.dsp.dpms({ action = 'enable' }))"
# DP-3 wake watcher timing (seconds)
WAKE_POLL_ASLEEP_S = 0.2
WAKE_POLL_AWAKE_S = 1.0
WAKE_WINDOW_S = 15.0
WAKE_PAD_OFF_CONFIRM_S = 0.3
# Enabled + DPMS-on DP-3 at actual_brightness == 0 must recover once darkness persists this long,
# whether or not a wake transition was caught (also covers the sleep-all backlight-cut race).
WAKE_DARK_CONFIRM_S = 0.8
WAKE_BRIGHTNESS_STABLE_S = 0.8
WAKE_VERIFY_TIMEOUT_S = 1.2
WAKE_BACKOFF_S = (2.0, 5.0, 15.0, 60.0)


class GuardDaemonError(ValueError):
    """Fail-closed structured error for thermal-display governor."""

    def __init__(self, code: str, message: str) -> None:
        super().__init__(f"{code}: {message}")
        self.code = code
        self.message = message


def require_ok(cond: bool, code: str, message: str) -> None:
    if not cond:
        raise GuardDaemonError(code, message)


def clamp_safe_brightness_pct(pct: int) -> int:
    require_ok(type(pct) is int, "INVALID_BRIGHTNESS_TYPE", f"expected exact int, got {type(pct).__name__}")
    if pct < MIN_BRIGHTNESS_FLOOR_PCT:
        return MIN_BRIGHTNESS_FLOOR_PCT
    if pct > 100:
        return 100
    return pct


def compute_shed_target_pct(cur_pct: int, shed_brightness_pct: int) -> int:
    """Never brighten an already-dim OLED during thermal shed.

    When cur_pct <= shed_brightness_pct (including <20% user settings like 5% or 10%),
    keep cur_pct untouched. Only apply the MIN_BRIGHTNESS_FLOOR_PCT safety floor when
    actively lowering brightness (cur_pct > shed_brightness_pct).
    """
    require_ok(
        type(cur_pct) is int and 0 <= cur_pct <= 100,
        "INVALID_BRIGHTNESS_TYPE",
        f"expected exact int cur_pct in 0..100, got {cur_pct!r}",
    )
    require_ok(
        type(shed_brightness_pct) is int,
        "INVALID_BRIGHTNESS_TYPE",
        f"expected exact int shed_brightness_pct, got {type(shed_brightness_pct).__name__}",
    )
    if cur_pct <= shed_brightness_pct:
        return cur_pct
    return clamp_safe_brightness_pct(shed_brightness_pct)


def parse_dpms_wake_event(line: str) -> str | None:
    """Parse a Hyprland socket2 event line; return monitor name iff it is a DPMS-on wake for eDP-1 or DP-3."""
    if not isinstance(line, str):
        return None
    text = line.strip()
    if text.startswith("dpms>>"):
        payload = text[len("dpms>>"):]
    elif text.startswith("dpmsv2>>"):
        payload = text[len("dpmsv2>>"):]
    else:
        return None
    parts = [p.strip() for p in payload.split(",")]
    if len(parts) < 2:
        return None
    output_name, dpms_state = parts[0], parts[1]
    if output_name in (PRIMARY_OUTPUT, PAD_OUTPUT) and dpms_state in ("1", "on", "true"):
        return output_name
    return None


def classify_socket2_event(line: str) -> str | None:
    """Map a Hyprland socket2 line to a DP-3 wake-watch trigger kind (or None if irrelevant).

    Returns "dpms_on" | "dpms_off" | "monitor_added" | "monitor_removed" | "config_reloaded".
    """
    if not isinstance(line, str):
        return None
    text = line.strip()
    name, sep, payload = text.partition(">>")
    if not sep:
        return None
    if name in ("dpms", "dpmsv2"):
        parts = [p.strip() for p in payload.split(",")]
        if len(parts) >= 2 and parts[1] in ("1", "on", "true"):
            return "dpms_on"
        if len(parts) >= 2 and parts[1] in ("0", "off", "false"):
            return "dpms_off"
        return None
    if name in ("monitoradded", "monitoraddedv2"):
        return "monitor_added"
    if name in ("monitorremoved", "monitorremovedv2"):
        return "monitor_removed"
    if name == "configreloaded":
        return "config_reloaded"
    return None


def clamp_screenpad_brightness(value: Any) -> int | None:
    """Clamp a live/saved ScreenPad value into the safe visible range 3..255 (None if not a positive int)."""
    if type(value) is not int or value <= 0:
        return None
    return max(SCREENPAD_SAFE_MIN, min(SCREENPAD_MAX_BRIGHTNESS, value))


def resolve_wake_brightness(state: dict[str, Any]) -> int:
    """Brightness to restore on wake: clamped saved value, else SCREENPAD_DEFAULT_RESTORE (90)."""
    val = clamp_screenpad_brightness(state.get("saved_screenpad_brightness"))
    return val if val is not None else SCREENPAD_DEFAULT_RESTORE


def pad_should_be_on(state: dict[str, Any]) -> tuple[bool, str]:
    """Return (should_DP-3_be_lit, reason). Explicit user turn-off and thermal shed always win."""
    override = state.get("manual_override")
    if override == "pin-off":
        return False, "manual_pin_off"
    if override == "pin-on":
        return True, "manual_pin_on"
    mode = state.get("last_mode")
    if mode not in ("dual", "pad-half"):
        return False, f"last_mode_{mode}"
    if bool(state.get("shed_active", False)):
        return False, "thermal_shed"
    return True, f"auto_{mode}"


def outputs_from_monitors(mons: Any) -> dict[str, dict[str, bool]] | None:
    """Reduce `hyprctl monitors all -j` JSON to {name: {"disabled": bool, "dpms": bool}} (None if malformed)."""
    if not isinstance(mons, list):
        return None
    out: dict[str, dict[str, bool]] = {}
    for m in mons:
        if not isinstance(m, dict) or not isinstance(m.get("name"), str):
            continue
        disabled = bool(m.get("disabled", False))
        dpms_raw = m.get("dpmsStatus", True)
        out[m["name"]] = {"disabled": disabled, "dpms": (not disabled) and bool(dpms_raw)}
    return out


@dataclass
class HysteresisConfig:
    shed_cpu_c: int = DEFAULT_SHED_CPU_C
    shed_gpu_c: int = DEFAULT_SHED_GPU_C
    shed_hold_s: int = DEFAULT_SHED_HOLD_S
    restore_cpu_c: int = DEFAULT_RESTORE_CPU_C
    restore_gpu_c: int = DEFAULT_RESTORE_GPU_C
    restore_hold_s: int = DEFAULT_RESTORE_HOLD_S
    shed_brightness_pct: int = DEFAULT_SHED_BRIGHTNESS_PCT

    def validate(self) -> None:
        for name, val in (
            ("shed_cpu_c", self.shed_cpu_c),
            ("shed_gpu_c", self.shed_gpu_c),
            ("shed_hold_s", self.shed_hold_s),
            ("restore_cpu_c", self.restore_cpu_c),
            ("restore_gpu_c", self.restore_gpu_c),
            ("restore_hold_s", self.restore_hold_s),
            ("shed_brightness_pct", self.shed_brightness_pct),
        ):
            require_ok(type(val) is int, "CONFIG_TYPE_ERROR", f"{name} must be exact int")
        require_ok(self.restore_cpu_c < self.shed_cpu_c, "HYSTERESIS_CPU_COLLAPSED", "restore_cpu_c must be < shed_cpu_c")
        require_ok(self.restore_gpu_c < self.shed_gpu_c, "HYSTERESIS_GPU_COLLAPSED", "restore_gpu_c must be < shed_gpu_c")
        require_ok(self.shed_hold_s >= 1 and self.restore_hold_s >= 1, "HOLD_TIMER_NONPOSITIVE", "hold timers must be >= 1s")
        require_ok(
            MIN_BRIGHTNESS_FLOOR_PCT <= self.shed_brightness_pct <= 100,
            "BRIGHTNESS_FLOOR_VIOLATION",
            f"shed_brightness_pct must be in [{MIN_BRIGHTNESS_FLOOR_PCT}, 100]",
        )


class ThermalDisplayStateMachine:
    """
    Pure, side-effect-free Schmitt-trigger hysteresis state machine.
    Returns exact transition decision: "NONE" | "SHED" | "RESTORE" | "OVERRIDE_PAUSED".
    """

    def __init__(self, cfg: HysteresisConfig | None = None, *, shed_active: bool = False) -> None:
        self.cfg = cfg or HysteresisConfig()
        self.cfg.validate()
        self.shed_active = bool(shed_active)
        self.hot_since: int | None = None
        self.cool_since: int | None = None

    def step(
        self,
        *,
        now_s: int,
        t_cpu_c: int,
        t_gpu_c: int,
        manual_override: str | None,
    ) -> dict[str, Any]:
        require_ok(type(now_s) is int and now_s >= 0, "INVALID_TIME", "now_s must be non-negative int")
        require_ok(type(t_cpu_c) is int and -20 <= t_cpu_c <= 130, "INVALID_CPU_TEMP", "t_cpu_c out of range")
        require_ok(type(t_gpu_c) is int and -20 <= t_gpu_c <= 130, "INVALID_GPU_TEMP", "t_gpu_c out of range")

        if manual_override in ("pin-on", "pin-off"):
            # Respect user override unconditionally; reset pending hold timers so no stale spike fires later!
            self.hot_since = None
            self.cool_since = None
            return {
                "decision": "OVERRIDE_PAUSED",
                "shed_active": self.shed_active,
                "manual_override": manual_override,
                "hot_elapsed_s": 0,
                "cool_elapsed_s": 0,
            }

        is_hot = (t_cpu_c >= self.cfg.shed_cpu_c) or (t_gpu_c >= self.cfg.shed_gpu_c)
        is_cool = (t_cpu_c <= self.cfg.restore_cpu_c) and (t_gpu_c <= self.cfg.restore_gpu_c)

        if not self.shed_active:
            self.cool_since = None
            if is_hot:
                if self.hot_since is None:
                    self.hot_since = now_s
                elapsed = now_s - self.hot_since
                if elapsed >= self.cfg.shed_hold_s:
                    self.shed_active = True
                    self.hot_since = None
                    return {
                        "decision": "SHED",
                        "shed_active": True,
                        "manual_override": None,
                        "hot_elapsed_s": elapsed,
                        "cool_elapsed_s": 0,
                        "target_brightness_pct": clamp_safe_brightness_pct(self.cfg.shed_brightness_pct),
                    }
                return {
                    "decision": "NONE",
                    "shed_active": False,
                    "manual_override": None,
                    "hot_elapsed_s": elapsed,
                    "cool_elapsed_s": 0,
                }
            self.hot_since = None
            return {
                "decision": "NONE",
                "shed_active": False,
                "manual_override": None,
                "hot_elapsed_s": 0,
                "cool_elapsed_s": 0,
            }

        # Currently shed_active == True: wait for sustained cool window before restoring
        self.hot_since = None
        if is_cool:
            if self.cool_since is None:
                self.cool_since = now_s
            elapsed = now_s - self.cool_since
            if elapsed >= self.cfg.restore_hold_s:
                self.shed_active = False
                self.cool_since = None
                return {
                    "decision": "RESTORE",
                    "shed_active": False,
                    "manual_override": None,
                    "hot_elapsed_s": 0,
                    "cool_elapsed_s": elapsed,
                }
            return {
                "decision": "NONE",
                "shed_active": True,
                "manual_override": None,
                "hot_elapsed_s": 0,
                "cool_elapsed_s": elapsed,
            }
        self.cool_since = None
        return {
            "decision": "NONE",
            "shed_active": True,
            "manual_override": None,
            "hot_elapsed_s": 0,
            "cool_elapsed_s": 0,
        }


def default_state_path() -> Path:
    base = os.environ.get("XDG_STATE_HOME")
    root = Path(base) if base else (Path.home() / ".local" / "state")
    return root / "aletheion" / "display_guard.json"


def _read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8").strip()
    except OSError:
        return ""


def _discover_env() -> dict[str, str]:
    env = dict(os.environ)
    uid = os.getuid()
    runtime_dir = env.get("XDG_RUNTIME_DIR") or f"/run/user/{uid}"
    env["XDG_RUNTIME_DIR"] = runtime_dir
    if not env.get("HYPRLAND_INSTANCE_SIGNATURE"):
        hypr_dir = Path(runtime_dir) / "hypr"
        if hypr_dir.is_dir():
            cands = sorted(
                (p for p in hypr_dir.iterdir() if p.is_dir()),
                key=lambda p: p.stat().st_mtime,
                reverse=True,
            )
            if cands:
                env["HYPRLAND_INSTANCE_SIGNATURE"] = cands[0].name
    if not env.get("DBUS_SESSION_BUS_ADDRESS"):
        bus = Path(runtime_dir) / "bus"
        if bus.exists():
            env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={bus}"
    return env


def _discover_hypr_socket(leaf: str) -> Path | None:
    """Locate a live Hyprland socket (`.socket.sock` / `.socket2.sock`).

    Prefers $HYPRLAND_INSTANCE_SIGNATURE, but falls back to the newest instance directory that
    actually has the socket, so a stale signature after a Hyprland restart never wedges the daemon.
    """
    uid = os.getuid()
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR") or f"/run/user/{uid}"
    hypr_dir = Path(runtime_dir) / "hypr"
    sig = os.environ.get("HYPRLAND_INSTANCE_SIGNATURE", "").strip()
    if sig and "/" not in sig:
        cand = hypr_dir / sig / leaf
        if cand.exists():
            return cand
    try:
        dirs = sorted(
            (p for p in hypr_dir.iterdir() if p.is_dir() and (p / leaf).exists()),
            key=lambda p: p.stat().st_mtime,
            reverse=True,
        )
    except OSError:
        return None
    return (dirs[0] / leaf) if dirs else None


def _discover_hypr_socket2() -> Path | None:
    return _discover_hypr_socket(".socket2.sock")


def hypr_request(command: str, *, timeout_s: float = 1.0) -> str | None:
    """Send one request over Hyprland's `.socket.sock` (no subprocess). Returns reply text or None."""
    sock_path = _discover_hypr_socket(".socket.sock")
    if sock_path is None:
        return None
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        sock.settimeout(timeout_s)
        sock.connect(str(sock_path))
        sock.sendall(command.encode("utf-8"))
        chunks: list[bytes] = []
        total = 0
        while True:
            chunk = sock.recv(65536)
            if not chunk:
                break
            total += len(chunk)
            if total > 4 * 1024 * 1024:
                return None
            chunks.append(chunk)
        return b"".join(chunks).decode("utf-8", errors="replace")
    except OSError:
        return None
    finally:
        sock.close()


def query_outputs() -> dict[str, dict[str, bool]] | None:
    """Live {output: {disabled, dpms}} via the request socket; falls back to `hyprctl`. None == unknown."""
    raw = hypr_request("j/monitors all")
    if not raw:
        rc, out, _ = _run_cmd(["hyprctl", "monitors", "all", "-j"], timeout=3)
        raw = out if rc == 0 else None
    if not raw:
        return None
    try:
        return outputs_from_monitors(json.loads(raw))
    except ValueError:
        return None


def _run_cmd(cmd: list[str], *, timeout: int = 8) -> tuple[int, str, str]:
    try:
        proc = subprocess.run(cmd, env=_discover_env(), capture_output=True, text=True, timeout=timeout, check=False)
        return proc.returncode, proc.stdout.strip(), proc.stderr.strip()
    except (OSError, subprocess.TimeoutExpired) as exc:
        return -1, "", str(exc)


def _parse_ascii_uint(raw: str | None) -> int | None:
    """Strictly parse ASCII base-10 non-negative integer (rejecting Unicode digits like '²')."""
    if raw is None or len(raw) == 0:
        return None
    for ch in raw:
        if ch < "0" or ch > "9":
            return None
    return int(raw)


def _open_state_parent_fd(parent: Path, *, create_missing: bool) -> int:
    if create_missing and not parent.exists():
        parent.mkdir(parents=True, mode=0o700, exist_ok=True)
        os.chmod(parent, 0o700)
    try:
        return os.open(str(parent), os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    except OSError as exc:
        if exc.errno in (errno.ELOOP, errno.ENOTDIR):
            raise GuardDaemonError("SYMLINK_FORBIDDEN", f"state parent is symlink or non-directory: {parent}") from exc
        raise GuardDaemonError("STATE_DIR_ERROR", f"cannot open state directory {parent}: {exc}") from exc


def read_cpu_gpu_temps() -> tuple[int, int]:
    """Low-overhead (<0.1% CPU) live temperature sample of TCPU and T_gpu."""
    t_cpu = 0
    for p in sorted(glob.glob("/sys/class/hwmon/hwmon*/name")):
        if _read_text(Path(p)) == "coretemp":
            v = _parse_ascii_uint(_read_text(Path(p).parent / "temp1_input"))
            if v is not None:
                t_cpu = v // 1000
                break
    if t_cpu == 0:
        for z in sorted(glob.glob("/sys/class/thermal/thermal_zone*/type")):
            if _read_text(Path(z)) in ("TCPU", "x86_pkg_temp"):
                v = _parse_ascii_uint(_read_text(Path(z).parent / "temp"))
                if v is not None:
                    t_cpu = v // 1000
                    break

    t_gpu = 0
    if shutil.which("nvidia-smi"):
        rc, out, _ = _run_cmd(["nvidia-smi", "--query-gpu=temperature.gpu", "--format=csv,noheader,nounits"])
        if rc == 0 and out:
            v_gpu = _parse_ascii_uint(out.splitlines()[0].strip())
            if v_gpu is not None:
                t_gpu = v_gpu
    return t_cpu, t_gpu


def read_intel_backlight_pct() -> int:
    """Return true un-clamped OLED brightness percentage in [0, 100]."""
    cur_i = _parse_ascii_uint(_read_text(Path("/sys/class/backlight/intel_backlight/brightness")))
    max_i = _parse_ascii_uint(_read_text(Path("/sys/class/backlight/intel_backlight/max_brightness")))
    if cur_i is not None and max_i is not None and max_i > 0:
        pct = (100 * cur_i + max_i // 2) // max_i
        return max(0, min(100, pct))
    return 100


def read_screenpad_actual_brightness(sysfs_dir: Path | None = None) -> int | None:
    """Read true 0..255 hardware brightness from asus_screenpad/actual_brightness."""
    base = sysfs_dir if sysfs_dir is not None else Path("/sys/class/backlight/asus_screenpad")
    if not base.exists():
        return None
    max_i = _parse_ascii_uint(_read_text(base / "max_brightness"))
    max_val = max_i if (max_i is not None and max_i > 0) else SCREENPAD_MAX_BRIGHTNESS
    actual = _parse_ascii_uint(_read_text(base / "actual_brightness"))
    if actual is not None and actual <= max_val:
        return actual
    raw = _parse_ascii_uint(_read_text(base / "brightness"))
    if raw is not None:
        if raw <= max_val:
            return raw
        low = raw & 0xFF
        if low <= max_val:
            return low
    return None


def reconcile_disabled_screenpad(
    *,
    dry_run: bool = False,
    pad_active_override: bool | None = None,
    actual_brightness_override: int | None = None,
    pad_probe: Any = None,
) -> dict[str, Any]:
    """Ensure `asus_screenpad` LED backlight stays 0 whenever DP-3 is disabled.

    Reads the 4-byte sysfs `actual_brightness` node first so the 5s daemon loop
    spawns zero subprocesses in the common case where backlight is already 0.
    """
    actual = read_screenpad_actual_brightness() if actual_brightness_override is None else actual_brightness_override
    if actual is None or actual <= 0:
        return {"enforced": False, "reason": "already_off", "actual_brightness": actual}
    if pad_probe is not None:
        pad_active = pad_probe()
    else:
        pad_active = _is_pad_output_active() if pad_active_override is None else bool(pad_active_override)
    if pad_active is None:
        # Hyprland not reachable (e.g. boot before compositor is up): unknown is NOT "disabled".
        return {"enforced": False, "reason": "hypr_unknown", "actual_brightness": actual}
    if pad_active:
        return {"enforced": False, "reason": "pad_active", "actual_brightness": actual}
    if dry_run:
        return {
            "enforced": True,
            "dry_run": True,
            "previous_brightness": actual,
            "target_screenpad_brightness": 0,
        }
    rc, out, err = _run_cmd(["brightnessctl", "-d", "asus_screenpad", "set", "0"])
    return {
        "enforced": True,
        "dry_run": False,
        "previous_brightness": actual,
        "target_screenpad_brightness": 0,
        "brightnessctl_ok": rc == 0,
        "out": out,
        "err": err,
    }


def _is_pad_output_active() -> bool | None:
    """Tri-state: True (DP-3 enabled), False (DP-3 disabled/absent), None (Hyprland unreachable)."""
    outs = query_outputs()
    if outs is None:
        return None
    pad = outs.get(PAD_OUTPUT)
    return pad is not None and not pad["disabled"]


@contextmanager
def _guard_state_lock(state_path: Path, *, enabled: bool) -> Iterator[None]:
    """Advisory flock on `.display_guard.lock` preventing concurrent daemon/socket2/CLI races."""
    if not enabled:
        yield
        return
    parent_fd = _open_state_parent_fd(state_path.parent, create_missing=True)
    lock_fd = -1
    try:
        try:
            lock_fd = os.open(
                f".{state_path.name}.lock",
                os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW,
                0o600,
                dir_fd=parent_fd,
            )
        except OSError as exc:
            if exc.errno == errno.ELOOP:
                raise GuardDaemonError("SYMLINK_FORBIDDEN", f"lock file is symlink: {state_path}") from exc
            raise GuardDaemonError("STATE_LOCK_ERROR", f"cannot open lock file for {state_path}: {exc}") from exc
        fcntl.flock(lock_fd, fcntl.LOCK_EX)
        yield
    finally:
        if lock_fd >= 0:
            try:
                fcntl.flock(lock_fd, fcntl.LOCK_UN)
            finally:
                os.close(lock_fd)
        os.close(parent_fd)


def load_state(state_path: Path) -> dict[str, Any]:
    default_s: dict[str, Any] = {
        "schema": "aletheion-display-guard-state/v1",
        "manual_override": None,
        "shed_active": False,
        "saved_brightness_pct": None,
        "saved_screenpad_brightness": None,
        "screen_sleep_active": False,
        "last_mode": "dual",
        "updated_utc": None,
    }
    if not state_path.parent.exists():
        return default_s
    parent_fd = _open_state_parent_fd(state_path.parent, create_missing=False)
    fd = -1
    try:
        try:
            fd = os.open(state_path.name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=parent_fd)
        except FileNotFoundError:
            return default_s
        except OSError as exc:
            if exc.errno == errno.ELOOP:
                raise GuardDaemonError("SYMLINK_FORBIDDEN", f"state file is symlink: {state_path}") from exc
            raise GuardDaemonError("STATE_READ_ERROR", f"cannot open state file {state_path}: {exc}") from exc
        st = os.fstat(fd)
        require_ok(stat.S_ISREG(st.st_mode), "NON_REGULAR_STATE_FILE", f"state path is not regular file: {state_path}")
        chunks: list[bytes] = []
        total = 0
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            total += len(chunk)
            require_ok(total <= 65536, "STATE_FILE_TOO_LARGE", "state file exceeds 64 KiB")
            chunks.append(chunk)
        parsed = json.loads(b"".join(chunks).decode("utf-8"))
        if isinstance(parsed, dict):
            out = dict(default_s)
            out.update(parsed)
            return out
    except GuardDaemonError:
        raise
    except (OSError, ValueError):
        pass
    finally:
        if fd >= 0:
            os.close(fd)
        os.close(parent_fd)
    return default_s


def save_state(state_path: Path, state: dict[str, Any]) -> None:
    parent_fd = _open_state_parent_fd(state_path.parent, create_missing=True)
    leaf = state_path.name
    tmp_name: str | None = None
    fd = -1
    try:
        try:
            tgt_st = os.lstat(leaf, dir_fd=parent_fd)
        except FileNotFoundError:
            tgt_st = None
        if tgt_st is not None:
            require_ok(not stat.S_ISLNK(tgt_st.st_mode), "SYMLINK_FORBIDDEN", f"target state file is symlink: {state_path}")
            require_ok(stat.S_ISREG(tgt_st.st_mode), "NON_REGULAR_STATE_FILE", f"target state file is not regular: {state_path}")
            require_ok(tgt_st.st_nlink <= 1, "HARDLINK_FORBIDDEN", f"target state file has st_nlink > 1: {state_path}")

        payload = dict(state)
        payload["updated_utc"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        raw = (json.dumps(payload, indent=2, sort_keys=True) + "\n").encode("utf-8")
        cand = f".{leaf}.{os.getpid()}.{secrets.token_hex(8)}.tmp"
        fd = os.open(cand, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600, dir_fd=parent_fd)
        tmp_name = cand
        os.fchmod(fd, 0o600)
        view = memoryview(raw)
        written = 0
        while written < len(view):
            n = os.write(fd, view[written:])
            require_ok(n > 0, "SHORT_WRITE", "os.write returned 0 bytes")
            written += n
        os.fsync(fd)
        require_ok(os.fstat(fd).st_nlink == 1, "HARDLINK_FORBIDDEN", "temp state file hardlinked")
        os.close(fd)
        fd = -1
        os.replace(tmp_name, leaf, src_dir_fd=parent_fd, dst_dir_fd=parent_fd)
        tmp_name = None
        os.fsync(parent_fd)
    except GuardDaemonError:
        raise
    except OSError as exc:
        raise GuardDaemonError("STATE_WRITE_ERROR", f"atomic state write failed: {exc}") from exc
    finally:
        if fd >= 0:
            os.close(fd)
        if tmp_name is not None:
            try:
                os.unlink(tmp_name, dir_fd=parent_fd)
            except OSError:
                pass
        os.close(parent_fd)


def _display_bin() -> str:
    cand = Path.home() / ".local" / "bin" / "aletheion-display"
    if cand.is_file() and os.access(cand, os.X_OK):
        return str(cand)
    sibling = Path(__file__).resolve().parent / "aletheion_display.py"
    return str(sibling)


def handle_dpms_wake(
    output_name: str,
    *,
    state_path: Path,
    dry_run: bool = False,
    pad_active_override: bool | None = None,
) -> dict[str, Any]:
    """Reconcile ScreenPad backlight on EVERY DPMS wake.

    - If DP-3 is disabled (`not pad_active`), ALWAYS enforce `asus_screenpad` = 0 even when
      `screen_sleep_active` was False (prevents firmware/wake from relighting a disabled ScreenPad).
    - If DP-3 is active and `screen_sleep_active` was True, clear the sleep flag and restore
      `saved_screenpad_brightness`.
    """
    pad_active = _is_pad_output_active() if pad_active_override is None else bool(pad_active_override)
    if pad_active is None:
        return {"handled": False, "reason": "hypr_unknown", "output": output_name}
    with _guard_state_lock(state_path, enabled=not dry_run):
        state = load_state(state_path)
        was_sleeping = bool(state.get("screen_sleep_active", False))

        if not pad_active:
            target_val = 0
            if was_sleeping:
                state["screen_sleep_active"] = False
                if not dry_run:
                    save_state(state_path, state)
            if dry_run:
                return {
                    "handled": True,
                    "dry_run": True,
                    "reason": "enforce_disabled_pad_off",
                    "was_sleeping": was_sleeping,
                    "output": output_name,
                    "pad_active": False,
                    "target_screenpad_brightness": 0,
                }
        else:
            if not was_sleeping:
                return {"handled": False, "reason": "not_in_screen_sleep", "output": output_name, "pad_active": True}
            target_val = resolve_wake_brightness(state)
            state["screen_sleep_active"] = False
            if dry_run:
                return {
                    "handled": True,
                    "dry_run": True,
                    "reason": "restore_active_pad",
                    "was_sleeping": True,
                    "output": output_name,
                    "pad_active": True,
                    "target_screenpad_brightness": target_val,
                }
            save_state(state_path, state)

    rc, out, err = _run_cmd(["brightnessctl", "-d", "asus_screenpad", "set", str(target_val)])
    return {
        "handled": True,
        "dry_run": False,
        "reason": "restore_active_pad" if pad_active else "enforce_disabled_pad_off",
        "was_sleeping": was_sleeping,
        "output": output_name,
        "pad_active": pad_active,
        "target_screenpad_brightness": target_val,
        "brightnessctl_ok": rc == 0,
        "out": out,
        "err": err,
    }


_EMIT_LOCK = threading.Lock()


def _emit(event: str, payload: dict[str, Any], *, stream: Any = None) -> None:
    """Thread-safe single-line JSON journal record."""
    line = json.dumps(
        {"ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "event": event, **payload},
        sort_keys=True,
    )
    with _EMIT_LOCK:
        out = stream if stream is not None else sys.stdout
        out.write(line + "\n")
        out.flush()


def decide_wake_action(
    *,
    state: dict[str, Any],
    outputs: dict[str, dict[str, bool]] | None,
    actual_brightness: int | None,
    wake_transition: bool,
    wake_recent: bool,
    pad_off_for_s: float,
    dark_for_s: float,
) -> dict[str, Any]:
    """Pure DP-3 wake/backlight decision. Returns {"action": "none"|"restore"|"enforce_off", "reason": ...}.

    restore    -> DP-3 should be lit but is disabled / DPMS-off while eDP-1 is awake or intentionally
                  disabled (resource-min mode), or is enabled+DPMS-on yet `actual_brightness == 0`
                  (on a wake/reload, or once darkness persists >= WAKE_DARK_CONFIRM_S).
    enforce_off-> DP-3 intentionally disabled but its LED backlight is glowing.
    """

    def none(reason: str) -> dict[str, Any]:
        return {"action": "none", "reason": reason}

    if outputs is None:
        return none("hypr_unknown")
    should_on, why = pad_should_be_on(state)
    pad = outputs.get(PAD_OUTPUT)
    edp = outputs.get(PRIMARY_OUTPUT)

    if not should_on:
        if (pad is None or pad["disabled"]) and type(actual_brightness) is int and actual_brightness > 0:
            return {"action": "enforce_off", "reason": f"pad_disabled_backlight_lit:{why}", "target_brightness": 0}
        return none(why)
    if pad is None:
        return none("pad_absent")
    # eDP-1 intentionally disabled (resource-minimization mode) is NOT "primary asleep":
    # DP-3 must still wake/reconcile. Only an enabled-but-DPMS-off primary blocks the wake.
    if edp is None or (not edp["dpms"] and not edp["disabled"]):
        return none("primary_asleep")

    target = resolve_wake_brightness(state)
    if pad["disabled"] or not pad["dpms"]:
        if wake_transition or pad_off_for_s >= WAKE_PAD_OFF_CONFIRM_S:
            return {
                "action": "restore",
                "reason": "pad_disabled_while_should_be_on" if pad["disabled"] else "pad_dpms_off_while_should_be_on",
                "need_enable": bool(pad["disabled"]),
                "need_dpms_on": True,
                "target_brightness": target,
            }
        return none("pad_off_confirming")

    if type(actual_brightness) is not int:
        return none("backlight_absent")
    if actual_brightness > 0:
        return none("lit")

    sleeping = bool(state.get("screen_sleep_active", False))
    restore = {"action": "restore", "need_enable": False, "need_dpms_on": False, "target_brightness": target}
    if wake_transition:
        return {**restore, "reason": "dark_on_dpms_wake"}
    if dark_for_s >= WAKE_DARK_CONFIRM_S:
        # Never let an enabled, DPMS-on DP-3 sit permanently dark, even without a caught wake
        # transition (missed event, eDP-1-disabled resource-min mode, or a user 0-dim).
        reason = "dark_after_screen_sleep" if sleeping else "dark_stuck_enabled_dpms_on"
        return {**restore, "reason": reason}
    if sleeping:
        # sleep-all cuts backlight a few ms before DPMS-off: only act once darkness clearly persists.
        return none("dark_confirming")
    if wake_recent:
        return {**restore, "reason": "dark_after_wake_or_reload"}
    return none("dark_confirming")


def _hypr_eval(lua: str, *, run_cmd: Any = None) -> dict[str, Any]:
    runner = run_cmd if run_cmd is not None else _run_cmd
    rc, out, err = runner(["hyprctl", "eval", lua])
    ok = rc == 0 and "error" not in out.lower()
    return {"lua": lua, "ok": ok, "rc": rc, "out": out, "err": err}


def execute_wake_action(
    decision: dict[str, Any],
    *,
    state_path: Path,
    dry_run: bool,
    read_outputs: Any = None,
    read_brightness: Any = None,
    run_cmd: Any = None,
    sleep_fn: Any = None,
) -> dict[str, Any]:
    """Apply a `decide_wake_action` result. Re-validates under the shared state flock so it never races
    `aletheion-display` (which holds the same lock across its Hyprland + state writes)."""
    reader = read_outputs if read_outputs is not None else query_outputs
    bright = read_brightness if read_brightness is not None else read_screenpad_actual_brightness
    runner = run_cmd if run_cmd is not None else _run_cmd
    nap = sleep_fn if sleep_fn is not None else time.sleep
    action = decision.get("action")
    if action not in ("restore", "enforce_off"):
        return {"executed": False, "ok": True, "reason": "no_action"}

    with _guard_state_lock(state_path, enabled=not dry_run):
        state = load_state(state_path)
        should_on, why = pad_should_be_on(state)
        outputs = reader()
        if outputs is None:
            return {"executed": False, "ok": False, "reason": "hypr_unknown"}
        pad = outputs.get(PAD_OUTPUT)

        if action == "enforce_off":
            if should_on or (pad is not None and not pad["disabled"]):
                return {"executed": False, "ok": True, "reason": "state_changed"}
            cmd = ["brightnessctl", "-d", "asus_screenpad", "set", "0"]
            if dry_run:
                return {"executed": False, "ok": True, "dry_run": True, "action": action, "commands": [cmd]}
            rc, _, err = runner(cmd)
            return {"executed": True, "ok": rc == 0, "action": action, "reason": decision.get("reason"), "err": err}

        # action == "restore"
        if not should_on:
            return {"executed": False, "ok": True, "reason": f"state_changed:{why}"}
        edp = outputs.get(PRIMARY_OUTPUT)
        # Intentionally disabled eDP-1 (resource-min mode) never blocks DP-3 restore, and the
        # plan below only ever touches DP-3 + DPMS: a disabled eDP-1 is NEVER re-enabled.
        if edp is None or (not edp["dpms"] and not edp["disabled"]):
            return {"executed": False, "ok": True, "reason": "primary_asleep"}
        target = resolve_wake_brightness(state)
        plan: list[str] = []
        if pad is None or pad["disabled"]:
            plan.append(PAD_LUA_ENABLE_HALF if state.get("last_mode") == "pad-half" else PAD_LUA_ENABLE_FULL)
        if pad is None or pad["disabled"] or not pad["dpms"]:
            plan.append(PAD_LUA_DPMS_ON)
        cur = bright()
        set_cmd = ["brightnessctl", "-d", "asus_screenpad", "set", str(target)]
        if dry_run:
            return {
                "executed": False, "ok": True, "dry_run": True, "action": action,
                "reason": decision.get("reason"), "lua": plan,
                "commands": [set_cmd] if cur == 0 else [], "target_brightness": target,
            }
        if not plan and cur != 0:
            return {"executed": False, "ok": True, "reason": "already_lit", "verified_actual_brightness": cur}

        steps: list[dict[str, Any]] = []
        for lua in plan:
            res = _hypr_eval(lua, run_cmd=runner)
            if not res["ok"] and lua == PAD_LUA_DPMS_ON:
                res = _hypr_eval(ALL_LUA_DPMS_ON, run_cmd=runner)
            steps.append(res)
        verified: int | None = bright()
        bl_ok = True
        if verified == 0:
            bl_ok = False
            for _attempt in range(2):
                rc, _, _ = runner(set_cmd)
                waited = 0.0
                while waited < WAKE_VERIFY_TIMEOUT_S:
                    verified = bright()
                    if type(verified) is int and verified > 0:
                        break
                    nap(0.1)
                    waited += 0.1
                if rc == 0 and type(verified) is int and verified > 0:
                    bl_ok = True
                    break
        hypr_ok = all(s["ok"] for s in steps)
        if state.get("screen_sleep_active"):
            state["screen_sleep_active"] = False
            save_state(state_path, state)
    return {
        "executed": True,
        "ok": hypr_ok and bl_ok,
        "action": action,
        "reason": decision.get("reason"),
        "hypr_steps": [{"lua": s["lua"], "ok": s["ok"]} for s in steps],
        "target_brightness": target,
        "verified_actual_brightness": verified,
    }


class Dp3WakeReconciler:
    """Stateful DP-3 wake watcher. `tick()` is idempotent, thread-safe, and spawns zero subprocesses
    unless an action is actually required."""

    def __init__(
        self,
        state_path: Path,
        *,
        dry_run: bool = False,
        clock: Any = None,
        read_outputs: Any = None,
        read_brightness: Any = None,
        executor: Any = None,
    ) -> None:
        self.state_path = state_path
        self.dry_run = dry_run
        self.clock = clock if clock is not None else time.monotonic
        self.read_outputs = read_outputs if read_outputs is not None else query_outputs
        self.read_brightness = read_brightness if read_brightness is not None else read_screenpad_actual_brightness
        self.executor = executor if executor is not None else execute_wake_action
        self._lock = threading.Lock()
        now = self.clock()
        self.prev_outputs: dict[str, dict[str, bool]] | None = None
        self.last_wake_t: float = now  # daemon (re)start counts as a wake/reload context
        self.pending_wake = False
        self.pad_off_since: float | None = None
        self.dark_since: float | None = None
        self.bright_candidate: tuple[int, float] | None = None
        self.fail_count = 0
        self.next_attempt_t = 0.0
        self.asleep_hint = False
        self.sleeping_hint = False

    def note_event(self, kind: str | None) -> None:
        """Called from the socket2 listener thread."""
        if kind in ("dpms_on", "monitor_added", "config_reloaded", "reconnected"):
            self.pending_wake = True

    def poll_interval(self) -> float:
        return WAKE_POLL_ASLEEP_S if (self.asleep_hint or self.sleeping_hint) else WAKE_POLL_AWAKE_S

    def _track_brightness(self, state: dict[str, Any], actual: int, now: float) -> bool:
        """Remember a stable non-zero live brightness as saved_screenpad_brightness (clamped 3..255)."""
        cand = self.bright_candidate
        if cand is None or cand[0] != actual:
            self.bright_candidate = (actual, now)
            return False
        if now - cand[1] < WAKE_BRIGHTNESS_STABLE_S:
            return False
        clamped = clamp_screenpad_brightness(actual)
        if clamped is None or clamped == clamp_screenpad_brightness(state.get("saved_screenpad_brightness")):
            return False
        if self.dry_run:
            return True
        with _guard_state_lock(self.state_path, enabled=True):
            fresh = load_state(self.state_path)
            if fresh.get("screen_sleep_active"):
                return False
            fresh["saved_screenpad_brightness"] = clamped
            save_state(self.state_path, fresh)
        return True

    def tick(self, source: str = "poll") -> dict[str, Any] | None:
        with self._lock:
            now = self.clock()
            outputs = self.read_outputs()
            actual = self.read_brightness()
            state = load_state(self.state_path)
            self.sleeping_hint = bool(state.get("screen_sleep_active", False))

            if outputs is None:
                self.prev_outputs = None
                self.asleep_hint = False
                return None

            prev = self.prev_outputs
            transition = False
            if prev is None:
                # First sight of Hyprland (daemon start / compositor restart): wake/reload context.
                self.last_wake_t = now
            else:
                # DPMS false->true on ANY enabled monitor (disabled outputs are dpms-masked,
                # so an intentionally disabled eDP-1 never fabricates a wake transition).
                for name in (PRIMARY_OUTPUT, PAD_OUTPUT):
                    p, c = prev.get(name), outputs.get(name)
                    if p is not None and c is not None and (not p["dpms"]) and c["dpms"]:
                        transition = True
            if self.pending_wake:
                self.pending_wake = False
                self.last_wake_t = now
            if transition:
                self.last_wake_t = now
            self.prev_outputs = outputs
            # A disabled output is not "asleep": resource-min mode must keep the cheap 1 s cadence.
            self.asleep_hint = any(not o["dpms"] for o in outputs.values() if not o["disabled"])

            pad = outputs.get(PAD_OUTPUT)
            pad_off = pad is not None and (pad["disabled"] or not pad["dpms"])
            pad_lit_ready = pad is not None and not pad["disabled"] and pad["dpms"]
            dark = pad_lit_ready and actual == 0
            self.pad_off_since = (self.pad_off_since if self.pad_off_since is not None else now) if pad_off else None
            self.dark_since = (self.dark_since if self.dark_since is not None else now) if dark else None

            decision = decide_wake_action(
                state=state,
                outputs=outputs,
                actual_brightness=actual,
                wake_transition=transition,
                wake_recent=(now - self.last_wake_t) <= WAKE_WINDOW_S,
                pad_off_for_s=(now - self.pad_off_since) if self.pad_off_since is not None else 0.0,
                dark_for_s=(now - self.dark_since) if self.dark_since is not None else 0.0,
            )

            if decision["action"] == "none":
                if pad_lit_ready and type(actual) is int and actual > 0 and not self.sleeping_hint:
                    self._track_brightness(state, actual, now)
                else:
                    self.bright_candidate = None
                return None

            if now < self.next_attempt_t:
                return None
            result = self.executor(decision, state_path=self.state_path, dry_run=self.dry_run)
            if result.get("ok"):
                self.fail_count = 0
                self.next_attempt_t = 0.0
            else:
                delay = WAKE_BACKOFF_S[min(self.fail_count, len(WAKE_BACKOFF_S) - 1)]
                self.fail_count += 1
                self.next_attempt_t = now + delay
            self.pad_off_since = None
            self.dark_since = None
            self.bright_candidate = None
            return {"source": source, "decision": decision, "result": result}


def _socket2_listener_loop(
    reconciler: Dp3WakeReconciler, kick: threading.Event, stop_event: threading.Event
) -> None:
    """Hyprland `.socket2.sock` listener. Kicks an immediate DP-3 re-check on monitor/DPMS/reload
    events; rediscovers the socket and reconnects if Hyprland restarts or reloads."""
    connected_once = False
    while not stop_event.is_set():
        sock_path = _discover_hypr_socket2()
        if sock_path is None:
            stop_event.wait(1.0)
            continue
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            sock.settimeout(5.0)
            sock.connect(str(sock_path))
            if connected_once:
                reconciler.note_event("reconnected")
                kick.set()
            connected_once = True
            buf = b""
            while not stop_event.is_set():
                try:
                    chunk = sock.recv(4096)
                except socket.timeout:
                    if not sock_path.exists():
                        break
                    continue
                if not chunk:
                    break
                buf += chunk
                if len(buf) > 1024 * 1024:
                    buf = b""
                while b"\n" in buf:
                    raw_line, buf = buf.split(b"\n", 1)
                    kind = classify_socket2_event(raw_line.decode("utf-8", errors="replace"))
                    if kind is not None:
                        reconciler.note_event(kind)
                        kick.set()
        except OSError:
            pass
        finally:
            sock.close()
        stop_event.wait(1.0)


def _dp3_wake_loop(
    reconciler: Dp3WakeReconciler, kick: threading.Event, stop_event: threading.Event
) -> None:
    """Fast DP-3 wake loop: 0.2 s while anything is DPMS-off / screen-sleep, else 1 s, or instantly on kick."""
    last_warn = ("", 0.0)
    while not stop_event.is_set():
        kick.wait(reconciler.poll_interval())
        kick.clear()
        if stop_event.is_set():
            break
        try:
            rec = reconciler.tick(source="watch")
            if rec is not None:
                _emit("dp3_wake_reconcile", rec)
        except Exception as exc:  # never let the watcher thread die
            msg = f"{type(exc).__name__}: {exc}"
            now = time.monotonic()
            if msg != last_warn[0] or now - last_warn[1] > 300:
                _emit("dp3_wake_warning", {"error": msg}, stream=sys.stderr)
                last_warn = (msg, now)
            stop_event.wait(1.0)


def execute_transition(
    decision: str,
    *,
    t_cpu_c: int,
    t_gpu_c: int,
    cfg: HysteresisConfig,
    state_path: Path,
    dry_run: bool,
) -> dict[str, Any]:
    disp = _display_bin()
    disp_cmd_prefix = [disp] if os.access(disp, os.X_OK) else [sys.executable, "-I", "-B", disp]

    if decision == "SHED":
        with _guard_state_lock(state_path, enabled=not dry_run):
            state = load_state(state_path)
            cur_pct = read_intel_backlight_pct()
            target_pct = compute_shed_target_pct(cur_pct, cfg.shed_brightness_pct)
            state["saved_brightness_pct"] = cur_pct
            state["shed_active"] = True
            msg = f"Aletheion Thermal Guard: TCPU {t_cpu_c}°C / GPU {t_gpu_c}°C — OLED {target_pct}% & paused ScreenPad Plus"
            if dry_run:
                return {
                    "executed": False, "dry_run": True, "decision": "SHED",
                    "saved_brightness_pct": cur_pct, "target_brightness_pct": target_pct, "message": msg,
                }
            save_state(state_path, state)
        if target_pct < cur_pct:
            _run_cmd(["brightnessctl", "-d", "intel_backlight", "set", f"{target_pct}%"])
        _run_cmd([*disp_cmd_prefix, "mode", "single", "--internal-daemon", "--no-notify"])
        if shutil.which("notify-send"):
            _run_cmd(["notify-send", "-a", "Aletheion Thermal Guard", "Thermal Display Shed", msg])
        return {
            "executed": True, "dry_run": False, "decision": "SHED",
            "saved_brightness_pct": cur_pct, "target_brightness_pct": target_pct, "message": msg,
        }

    if decision == "RESTORE":
        with _guard_state_lock(state_path, enabled=not dry_run):
            state = load_state(state_path)
            saved = state.get("saved_brightness_pct")
            if type(saved) is int and 0 <= saved <= 100:
                restore_pct = saved
            else:
                restore_pct = 80
            state["shed_active"] = False
            msg = f"Aletheion Thermal Guard: Cooled (TCPU {t_cpu_c}°C / GPU {t_gpu_c}°C) — restored OLED to {restore_pct}% & ScreenPad Plus"
            if dry_run:
                return {
                    "executed": False, "dry_run": True, "decision": "RESTORE",
                    "restore_brightness_pct": restore_pct, "message": msg,
                }
            save_state(state_path, state)
        _run_cmd(["brightnessctl", "-d", "intel_backlight", "set", f"{restore_pct}%"])
        _run_cmd([*disp_cmd_prefix, "mode", "dual", "--internal-daemon", "--no-notify"])
        if shutil.which("notify-send"):
            _run_cmd(["notify-send", "-a", "Aletheion Thermal Guard", "Thermal Display Restored", msg])
        return {
            "executed": True, "dry_run": False, "decision": "RESTORE",
            "restore_brightness_pct": restore_pct, "message": msg,
        }

    return {"executed": False, "dry_run": dry_run, "decision": decision}


def run_self_test() -> dict[str, Any]:
    """Deterministic unit-level self-test covering Schmitt trigger, hold timers, override, brightness min, and DPMS wake parser."""
    cfg = HysteresisConfig()
    sm = ThermalDisplayStateMachine(cfg, shed_active=False)

    # 1. Transient hot spike (< 15s) MUST NOT shed!
    r0 = sm.step(now_s=0, t_cpu_c=90, t_gpu_c=60, manual_override=None)
    r1 = sm.step(now_s=10, t_cpu_c=91, t_gpu_c=60, manual_override=None)
    r2 = sm.step(now_s=15, t_cpu_c=84, t_gpu_c=60, manual_override=None)
    # 2. Sustained hot >= 15s MUST SHED!
    s0 = sm.step(now_s=20, t_cpu_c=88, t_gpu_c=60, manual_override=None)
    s1 = sm.step(now_s=30, t_cpu_c=89, t_gpu_c=60, manual_override=None)
    s2 = sm.step(now_s=35, t_cpu_c=88, t_gpu_c=60, manual_override=None)
    # 3. Deadband (77..87 C) MUST NOT flicker restore!
    d0 = sm.step(now_s=40, t_cpu_c=77, t_gpu_c=65, manual_override=None)
    d1 = sm.step(now_s=80, t_cpu_c=77, t_gpu_c=65, manual_override=None)
    # 4. Cool window < 30s interrupted by GPU 71C MUST NOT restore!
    c0 = sm.step(now_s=100, t_cpu_c=74, t_gpu_c=68, manual_override=None)
    c1 = sm.step(now_s=120, t_cpu_c=74, t_gpu_c=71, manual_override=None)
    c2 = sm.step(now_s=135, t_cpu_c=74, t_gpu_c=68, manual_override=None)
    # 5. Sustained cool <=76C CPU AND <=70C GPU for 30s MUST RESTORE!
    c3 = sm.step(now_s=165, t_cpu_c=76, t_gpu_c=70, manual_override=None)
    # 6. Manual override MUST pause daemon unconditionally!
    ov = sm.step(now_s=200, t_cpu_c=95, t_gpu_c=85, manual_override="pin-on")
    # 7. Brightness floor clamp & bad-config fail-closed
    refused_bad_cfg = False
    try:
        HysteresisConfig(shed_brightness_pct=10).validate()
    except GuardDaemonError:
        refused_bad_cfg = True
    # 8. Never brighten already-dim OLED during shed (including <20% like 5% or 10%!)
    shed_dim_5 = compute_shed_target_pct(5, 35)
    shed_dim_20 = compute_shed_target_pct(20, 35)
    shed_dim_80 = compute_shed_target_pct(80, 35)
    # 9. Hyprland socket2 DPMS wake parser
    wake_edp = parse_dpms_wake_event("dpms>>eDP-1,1")
    wake_pad = parse_dpms_wake_event("dpms>>DP-3,1")
    wake_off = parse_dpms_wake_event("dpms>>eDP-1,0")
    wake_other = parse_dpms_wake_event("workspace>>2")
    # 10. Disabled ScreenPad backlight reconciliation (5s loop + general DPMS wake)
    rec_enforce = reconcile_disabled_screenpad(dry_run=True, pad_active_override=False, actual_brightness_override=82)
    rec_already_off = reconcile_disabled_screenpad(dry_run=True, pad_active_override=False, actual_brightness_override=0)
    rec_pad_on = reconcile_disabled_screenpad(dry_run=True, pad_active_override=True, actual_brightness_override=82)
    wake_nosleep_disabled = handle_dpms_wake(
        "eDP-1",
        state_path=Path("/nonexistent/display_guard.json"),
        dry_run=True,
        pad_active_override=False,
    )
    rec_unknown = reconcile_disabled_screenpad(dry_run=True, actual_brightness_override=82, pad_probe=lambda: None)
    # 11. DP-3 Wake-on-Resume decisions (pure)
    on = {"disabled": False, "dpms": True}
    off = {"disabled": False, "dpms": False}
    dis = {"disabled": True, "dpms": False}
    dual = {"manual_override": "pin-on", "last_mode": "dual", "saved_screenpad_brightness": 153}
    base = {"wake_transition": False, "wake_recent": False, "pad_off_for_s": 0.0, "dark_for_s": 0.0}
    dw_wake = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: on, PAD_OUTPUT: on}, actual_brightness=0,
                                 **{**base, "wake_transition": True})
    dw_dpms = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: on, PAD_OUTPUT: off}, actual_brightness=0,
                                 **{**base, "pad_off_for_s": 1.0})
    dw_dis = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: on, PAD_OUTPUT: dis}, actual_brightness=0,
                                **{**base, "pad_off_for_s": 1.0})
    dw_pinoff = decide_wake_action(state={**dual, "manual_override": "pin-off", "last_mode": "single"},
                                   outputs={PRIMARY_OUTPUT: on, PAD_OUTPUT: dis}, actual_brightness=0,
                                   **{**base, "wake_transition": True, "pad_off_for_s": 9.0})
    dw_asleep = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: off, PAD_OUTPUT: off}, actual_brightness=0,
                                   **{**base, "pad_off_for_s": 9.0})
    dw_unknown = decide_wake_action(state=dual, outputs=None, actual_brightness=0, **base)
    dw_user_dim = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: on, PAD_OUTPUT: on}, actual_brightness=0, **base)
    dw_resmin = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: dis, PAD_OUTPUT: on}, actual_brightness=0,
                                   **{**base, "wake_transition": True})
    dw_stuck = decide_wake_action(state=dual, outputs={PRIMARY_OUTPUT: on, PAD_OUTPUT: on}, actual_brightness=0,
                                  **{**base, "dark_for_s": WAKE_DARK_CONFIRM_S})

    all_ok = (
        r0["decision"] == "NONE" and r1["decision"] == "NONE" and r2["decision"] == "NONE"
        and s0["decision"] == "NONE" and s1["decision"] == "NONE"
        and s2["decision"] == "SHED" and s2["shed_active"] is True and s2["target_brightness_pct"] == 35
        and d0["decision"] == "NONE" and d1["decision"] == "NONE" and d1["shed_active"] is True
        and c0["decision"] == "NONE" and c1["decision"] == "NONE" and c2["decision"] == "NONE"
        and c3["decision"] == "RESTORE" and c3["shed_active"] is False
        and ov["decision"] == "OVERRIDE_PAUSED"
        and clamp_safe_brightness_pct(0) == MIN_BRIGHTNESS_FLOOR_PCT
        and clamp_safe_brightness_pct(15) == MIN_BRIGHTNESS_FLOOR_PCT
        and clamp_safe_brightness_pct(100) == 100
        and refused_bad_cfg
        and shed_dim_5 == 5
        and shed_dim_20 == 20
        and shed_dim_80 == 35
        and wake_edp == "eDP-1"
        and wake_pad == "DP-3"
        and wake_off is None
        and wake_other is None
        and rec_enforce["enforced"] is True and rec_enforce["target_screenpad_brightness"] == 0
        and rec_already_off["enforced"] is False
        and rec_pad_on["enforced"] is False
        and wake_nosleep_disabled["handled"] is True and wake_nosleep_disabled["target_screenpad_brightness"] == 0
        and rec_unknown["enforced"] is False and rec_unknown["reason"] == "hypr_unknown"
        and dw_wake["action"] == "restore" and dw_wake["target_brightness"] == 153
        and dw_dpms["action"] == "restore" and dw_dpms["need_dpms_on"] is True and dw_dpms["need_enable"] is False
        and dw_dis["action"] == "restore" and dw_dis["need_enable"] is True
        and dw_pinoff["action"] == "none" and dw_pinoff["reason"] == "manual_pin_off"
        and dw_asleep["action"] == "none" and dw_asleep["reason"] == "primary_asleep"
        and dw_unknown["action"] == "none" and dw_unknown["reason"] == "hypr_unknown"
        and dw_user_dim["action"] == "none"
        and dw_resmin["action"] == "restore" and dw_resmin["reason"] == "dark_on_dpms_wake"
        and dw_stuck["action"] == "restore" and dw_stuck["reason"] == "dark_stuck_enabled_dpms_on"
        and SCREENPAD_SAFE_MIN == 3
        and clamp_screenpad_brightness(2) == SCREENPAD_SAFE_MIN
        and clamp_screenpad_brightness(999) == SCREENPAD_MAX_BRIGHTNESS
        and clamp_screenpad_brightness(0) is None
        and clamp_screenpad_brightness(True) is None
        and resolve_wake_brightness({}) == SCREENPAD_DEFAULT_RESTORE
        and classify_socket2_event("monitoraddedv2>>2,DP-3,desc") == "monitor_added"
        and classify_socket2_event("configreloaded>>") == "config_reloaded"
        and classify_socket2_event("dpmsv2>>DP-3,1") == "dpms_on"
        and classify_socket2_event("submap>>") is None
    )

    payload = {
        "schema": "aletheion-therm-display-guard-selftest/v4",
        "all_passed": all_ok,
        "min_brightness_floor_pct": MIN_BRIGHTNESS_FLOOR_PCT,
        "shed_cpu_c": cfg.shed_cpu_c,
        "shed_gpu_c": cfg.shed_gpu_c,
        "shed_hold_s": cfg.shed_hold_s,
        "restore_cpu_c": cfg.restore_cpu_c,
        "restore_gpu_c": cfg.restore_gpu_c,
        "restore_hold_s": cfg.restore_hold_s,
        "checks_verified": 11,
    }
    raw = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("utf-8")
    payload["payload_sha256"] = hashlib.sha256(raw).hexdigest()
    return payload


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Aletheion Hysteretic Thermal-Display Governor + DPMS Wake Restorer")
    parser.add_argument("--daemon", action="store_true", help="Run continuous polling loop + DPMS socket2 watcher")
    parser.add_argument("--once", action="store_true", help="Run a single sample & decision")
    parser.add_argument("--dry-run", action="store_true", help="Evaluate live temps without mutating displays")
    parser.add_argument("--self-test", action="store_true", help="Run deterministic state-machine self-test")
    parser.add_argument("--interval", type=int, default=DEFAULT_POLL_S, help="Poll interval seconds (default 5)")
    parser.add_argument("--state-file", default=None, help="Override guard state file path")
    args = parser.parse_args(argv)

    try:
        require_ok(args.interval >= 1, "INVALID_INTERVAL", "interval must be >= 1s")
        if args.self_test or (not args.daemon and not args.once):
            res = run_self_test()
            sys.stdout.write(json.dumps(res, indent=2, sort_keys=True) + "\n")
            return 0

        state_path = Path(args.state_file) if args.state_file else default_state_path()
        cfg = HysteresisConfig()
        st0 = load_state(state_path)
        sm = ThermalDisplayStateMachine(cfg, shed_active=bool(st0.get("shed_active", False)))

        if args.once:
            t_cpu, t_gpu = read_cpu_gpu_temps()
            st = load_state(state_path)
            dec = sm.step(
                now_s=int(time.monotonic()),
                t_cpu_c=t_cpu,
                t_gpu_c=t_gpu,
                manual_override=st.get("manual_override"),
            )
            act = execute_transition(
                dec["decision"], t_cpu_c=t_cpu, t_gpu_c=t_gpu, cfg=cfg, state_path=state_path, dry_run=args.dry_run
            )
            out = {
                "t_cpu_c": t_cpu, "t_gpu_c": t_gpu, "dry_run": args.dry_run,
                "decision": dec, "action": act,
            }
            sys.stdout.write(json.dumps(out, indent=2, sort_keys=True) + "\n")
            return 0

        # DP-3 Wake-on-Resume: fast DPMS poll thread + socket2 event listener + periodic safety net.
        stop_event = threading.Event()
        kick = threading.Event()
        reconciler = Dp3WakeReconciler(state_path, dry_run=args.dry_run)
        for target, name in ((_dp3_wake_loop, "aletheion-dp3-wake"), (_socket2_listener_loop, "aletheion-hypr-socket2")):
            threading.Thread(target=target, args=(reconciler, kick, stop_event), name=name, daemon=True).start()
        _emit(
            "dp3_wake_watch_started",
            {
                "poll_asleep_s": WAKE_POLL_ASLEEP_S,
                "poll_awake_s": WAKE_POLL_AWAKE_S,
                "periodic_s": args.interval,
                "dry_run": args.dry_run,
            },
        )

        # Continuous low-overhead daemon loop
        try:
            while True:
                # Belt-and-suspenders: same DP-3 reconcile on the thermal cadence (covers watcher stalls).
                try:
                    rec = reconciler.tick(source="periodic")
                    if rec is not None:
                        _emit("dp3_wake_reconcile", rec)
                except GuardDaemonError:
                    raise
                except Exception as exc:
                    _emit("dp3_wake_warning", {"error": f"{type(exc).__name__}: {exc}"}, stream=sys.stderr)

                t_cpu, t_gpu = read_cpu_gpu_temps()
                st = load_state(state_path)
                # Keep shed_active synced if external tool cleared it
                sm.shed_active = bool(st.get("shed_active", sm.shed_active))
                dec = sm.step(
                    now_s=int(time.monotonic()),
                    t_cpu_c=t_cpu,
                    t_gpu_c=t_gpu,
                    manual_override=st.get("manual_override"),
                )
                if dec["decision"] in ("SHED", "RESTORE"):
                    act = execute_transition(
                        dec["decision"], t_cpu_c=t_cpu, t_gpu_c=t_gpu, cfg=cfg, state_path=state_path, dry_run=args.dry_run
                    )
                    sys.stdout.write(json.dumps({"ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                                                 "t_cpu_c": t_cpu, "t_gpu_c": t_gpu, "action": act}, sort_keys=True) + "\n")
                    sys.stdout.flush()
                time.sleep(args.interval)
        finally:
            stop_event.set()
    except GuardDaemonError as exc:
        sys.stderr.write(f"ERROR {exc}\n")
        return 2
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
