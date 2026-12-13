#!/usr/bin/env python3
"""
DP-3 (ASUS ScreenPad Plus / `asus_screenpad`) Wake-on-Resume & Backlight Reconciliation tests for
`bin/aletheion_therm_display_guard.py` and the restore clamp in `bin/aletheion_display.py`.

Covers: DPMS false->true wake transition, `actual_brightness == 0` post-wake restore, DP-3 re-enable
via Hyprland Lua, `pin-off` / `single` / thermal-shed respect, sleep-all race, stuck-dark recovery,
unknown-Hyprland fail-safe, brightness memory (3..255 clamp, 1% PWM floor), failure backoff,
eDP-1-disabled resource-minimization mode (never re-enabled), socket2 listener reconnect +
request-socket client against fake UNIX servers, and 3x `-I -B` (+ -O / -W error /
PYTHONHASHSEED) self-test parity.

Python 3 stdlib only. Zero bare asserts. Zero `/dev/null` writes. Never touches real hardware.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parent.parent
BIN_DIR = ROOT / "bin"
if str(BIN_DIR) not in sys.path:
    sys.path.insert(0, str(BIN_DIR))

import aletheion_display as disp  # noqa: E402
import aletheion_therm_display_guard as tdg  # noqa: E402


ON = {"disabled": False, "dpms": True}
OFF = {"disabled": False, "dpms": False}
DIS = {"disabled": True, "dpms": False}


def outs(edp: dict, pad: dict | None) -> dict:
    o = {tdg.PRIMARY_OUTPUT: dict(edp)}
    if pad is not None:
        o[tdg.PAD_OUTPUT] = dict(pad)
    return o


class FakeClock:
    def __init__(self) -> None:
        self.t = 1000.0

    def __call__(self) -> float:
        return self.t


class Harness:
    """Reconciler wired to scripted outputs/brightness and a recording executor."""

    def __init__(self, state_path: Path, *, exec_ok: bool = True) -> None:
        self.clock = FakeClock()
        self.outputs: dict | None = outs(ON, ON)
        self.bright: int | None = 153
        self.calls: list[dict] = []
        self.exec_ok = exec_ok
        self.rec = tdg.Dp3WakeReconciler(
            state_path,
            dry_run=False,
            clock=self.clock,
            read_outputs=lambda: self.outputs,
            read_brightness=lambda: self.bright,
            executor=self._exec,
        )

    def _exec(self, decision: dict, *, state_path: Path, dry_run: bool) -> dict:
        self.calls.append(decision)
        return {"ok": self.exec_ok, "executed": True}

    def step(self, dt: float, outputs: dict | None, bright: int | None) -> dict | None:
        self.clock.t += dt
        self.outputs = outputs
        self.bright = bright
        return self.rec.tick()


class TestDp3WakeResume(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix=f"dp3wake_{secrets.token_hex(4)}_"))
        self.state = self.tmp / "display_guard.json"
        tdg.save_state(
            self.state,
            {"manual_override": "pin-on", "last_mode": "dual", "shed_active": False,
             "saved_screenpad_brightness": 153, "screen_sleep_active": False},
        )

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp)

    def _set_state(self, **kw: object) -> None:
        st = tdg.load_state(self.state)
        st.update(kw)
        tdg.save_state(self.state, st)

    # ---- 1. DPMS false -> true wake transition ------------------------------------------------
    def test_01_dpms_false_to_true_wake_transition_restores_immediately(self) -> None:
        h = Harness(self.state)
        h.clock.t += 100  # leave daemon-start wake window
        h.rec.last_wake_t = h.clock.t - 100
        self.assertIsNone(h.step(0.0, outs(ON, ON), 153))  # awake, lit
        self._set_state(screen_sleep_active=True)  # sleep-all handshake
        self.assertIsNone(h.step(0.3, outs(ON, ON), 0))  # backlight cut, DPMS not yet off: confirming
        self.assertIsNone(h.step(0.05, outs(OFF, OFF), 0))  # asleep
        self.assertEqual(h.rec.poll_interval(), tdg.WAKE_POLL_ASLEEP_S)
        self.assertLessEqual(tdg.WAKE_POLL_ASLEEP_S, 0.25)
        self.assertIsNone(h.step(30.0, outs(OFF, OFF), 0))  # long sleep: still nothing
        res = h.step(0.2, outs(ON, ON), 0)  # input -> Hyprland DPMS on, pad still dark
        self.assertIsNotNone(res)
        self.assertEqual(res["decision"]["action"], "restore")
        self.assertEqual(res["decision"]["reason"], "dark_on_dpms_wake")
        self.assertEqual(res["decision"]["target_brightness"], 153)
        self.assertEqual(len(h.calls), 1)

    def test_02_dp3_only_dpms_transition_counts_as_wake(self) -> None:
        h = Harness(self.state)
        h.rec.last_wake_t = h.clock.t - 100
        h.step(100.0, outs(ON, OFF), 0)
        res = h.step(0.2, outs(ON, ON), 0)
        self.assertEqual(res["decision"]["reason"], "dark_on_dpms_wake")

    # ---- 2. actual_brightness == 0 post-wake restore (real executor, fake I/O) ---------------
    def test_03_post_wake_zero_brightness_restore_verifies_actual(self) -> None:
        self._set_state(screen_sleep_active=True)
        reads = iter([0, 0, 0, 0, 121])
        cmds: list[list[str]] = []

        def run(cmd: list[str], **_k: object) -> tuple[int, str, str]:
            cmds.append(cmd)
            return 0, "ok", ""

        res = tdg.execute_wake_action(
            {"action": "restore", "reason": "dark_on_dpms_wake"},
            state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(ON, ON), read_brightness=lambda: next(reads),
            run_cmd=run, sleep_fn=lambda _s: None,
        )
        self.assertTrue(res["ok"])
        self.assertEqual(res["verified_actual_brightness"], 121)
        self.assertEqual(cmds, [["brightnessctl", "-d", "asus_screenpad", "set", "153"]])
        self.assertFalse(tdg.load_state(self.state)["screen_sleep_active"])

    def test_04_restore_retries_then_reports_failure_when_still_dark(self) -> None:
        cmds: list[list[str]] = []
        res = tdg.execute_wake_action(
            {"action": "restore", "reason": "dark_after_wake_or_reload"},
            state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(ON, ON), read_brightness=lambda: 0,
            run_cmd=lambda c, **_k: (cmds.append(c), (0, "", ""))[1], sleep_fn=lambda _s: None,
        )
        self.assertFalse(res["ok"])
        self.assertEqual(len(cmds), 2)  # one retry

    def test_05_disabled_dp3_reenabled_via_hyprland_lua(self) -> None:
        reads = iter([0, 0, 90])
        cmds: list[list[str]] = []
        res = tdg.execute_wake_action(
            {"action": "restore", "reason": "pad_disabled_while_should_be_on"},
            state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(ON, DIS), read_brightness=lambda: next(reads),
            run_cmd=lambda c, **_k: (cmds.append(c), (0, "ok", ""))[1], sleep_fn=lambda _s: None,
        )
        self.assertTrue(res["ok"])
        self.assertEqual(cmds[0], ["hyprctl", "eval", tdg.PAD_LUA_ENABLE_FULL])
        self.assertIn('output = "DP-3", disabled = false, mode = "3840x1100@60", position = "0x1080", scale = 2',
                      tdg.PAD_LUA_ENABLE_FULL)
        self.assertEqual(cmds[1], ["hyprctl", "eval", tdg.PAD_LUA_DPMS_ON])
        self.assertEqual(tdg.PAD_LUA_DPMS_ON, "hl.dispatch(hl.dsp.dpms({ action = 'enable', monitor = 'DP-3' }))")
        self.assertEqual(cmds[2], ["brightnessctl", "-d", "asus_screenpad", "set", "153"])

    def test_06_pad_half_mode_and_dpms_fallback(self) -> None:
        self._set_state(manual_override=None, last_mode="pad-half")
        cmds: list[list[str]] = []

        def run(cmd: list[str], **_k: object) -> tuple[int, str, str]:
            cmds.append(cmd)
            if cmd[-1] == tdg.PAD_LUA_DPMS_ON:
                return 0, "error: no such monitor arg", ""
            return 0, "ok", ""

        tdg.execute_wake_action(
            {"action": "restore"}, state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(ON, DIS), read_brightness=lambda: 80,
            run_cmd=run, sleep_fn=lambda _s: None,
        )
        self.assertEqual(cmds[0][-1], tdg.PAD_LUA_ENABLE_HALF)
        self.assertEqual(cmds[2][-1], tdg.ALL_LUA_DPMS_ON)
        self.assertEqual(len(cmds), 3)  # already lit (80): no brightnessctl write

    # ---- 3. pin-off / single / shed respect ---------------------------------------------------
    def test_07_pin_off_never_wakes_dp3(self) -> None:
        self._set_state(manual_override="pin-off", last_mode="single")
        h = Harness(self.state)
        for o, b in ((outs(ON, DIS), 0), (outs(OFF, DIS), 0), (outs(ON, DIS), 0), (outs(ON, OFF), 0), (outs(ON, ON), 0)):
            self.assertIsNone(h.step(1.0, o, b))
        self.assertEqual(h.calls, [])

    def test_08_single_compute_and_thermal_shed_respected(self) -> None:
        base = {"wake_transition": True, "wake_recent": True, "pad_off_for_s": 99.0, "dark_for_s": 99.0}
        for st, reason in (
            ({"manual_override": None, "last_mode": "single"}, "last_mode_single"),
            ({"manual_override": None, "last_mode": "compute"}, "last_mode_compute"),
            ({"manual_override": None, "last_mode": "dual", "shed_active": True}, "thermal_shed"),
            ({"manual_override": "pin-off", "last_mode": "dual"}, "manual_pin_off"),
        ):
            d = tdg.decide_wake_action(state=st, outputs=outs(ON, DIS), actual_brightness=0, **base)
            self.assertEqual((d["action"], d["reason"]), ("none", reason))
        # pin-on overrides a stale shed flag; auto dual (no override) restores too.
        for st in ({"manual_override": "pin-on", "last_mode": "dual", "shed_active": True},
                   {"manual_override": None, "last_mode": "dual", "shed_active": False}):
            self.assertEqual(
                tdg.decide_wake_action(state=st, outputs=outs(ON, DIS), actual_brightness=0, **base)["action"], "restore"
            )

    def test_09_toggle_pad_race_rechecked_under_lock(self) -> None:
        # Decision computed while state said pin-on; user toggled to pin-off before execution.
        self._set_state(manual_override="pin-off", last_mode="single")
        cmds: list[list[str]] = []
        res = tdg.execute_wake_action(
            {"action": "restore", "reason": "pad_disabled_while_should_be_on"},
            state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(ON, DIS), read_brightness=lambda: 0,
            run_cmd=lambda c, **_k: (cmds.append(c), (0, "ok", ""))[1], sleep_fn=lambda _s: None,
        )
        self.assertFalse(res["executed"])
        self.assertEqual(cmds, [])

    def test_10_disabled_pad_glowing_backlight_forced_off(self) -> None:
        self._set_state(manual_override="pin-off", last_mode="single")
        d = tdg.decide_wake_action(state=tdg.load_state(self.state), outputs=outs(ON, DIS), actual_brightness=82,
                                   wake_transition=False, wake_recent=False, pad_off_for_s=0.0, dark_for_s=0.0)
        self.assertEqual((d["action"], d["target_brightness"]), ("enforce_off", 0))
        cmds: list[list[str]] = []
        res = tdg.execute_wake_action(d, state_path=self.state, dry_run=False, read_outputs=lambda: outs(ON, DIS),
                                      read_brightness=lambda: 82, run_cmd=lambda c, **_k: (cmds.append(c), (0, "", ""))[1])
        self.assertTrue(res["ok"])
        self.assertEqual(cmds, [["brightnessctl", "-d", "asus_screenpad", "set", "0"]])

    # ---- 4. timing / fail-safe edges ----------------------------------------------------------
    def test_11_sleep_all_race_and_stuck_dark_after_sleep(self) -> None:
        self._set_state(screen_sleep_active=True)
        h = Harness(self.state)
        h.rec.last_wake_t = h.clock.t - 100
        self.assertIsNone(h.step(0.0, outs(ON, ON), 0))  # backlight cut a few ms before DPMS off
        self.assertIsNone(h.step(0.5, outs(ON, ON), 0))  # 0.5 s < 0.8 s confirm
        res = h.step(0.4, outs(ON, ON), 0)  # DPMS-off never happened / missed wake: dark >= 0.8 s
        self.assertEqual(res["decision"]["reason"], "dark_after_screen_sleep")

    def test_12_user_dim_to_zero_recovered_but_nonzero_dim_preserved(self) -> None:
        # Enabled + DPMS-on DP-3 must never sit permanently dark, even outside the wake window.
        h = Harness(self.state)
        self.assertIsNone(h.step(0.0, outs(ON, ON), 153))
        h.clock.t += tdg.WAKE_WINDOW_S + 1
        self.assertIsNone(h.step(1.0, outs(ON, ON), 153))
        self.assertIsNone(h.step(0.0, outs(ON, ON), 0))  # darkness begins, no wake transition
        self.assertIsNone(h.step(0.5, outs(ON, ON), 0))  # < 0.8 s: still confirming
        res = h.step(0.4, outs(ON, ON), 0)
        self.assertEqual(res["decision"]["reason"], "dark_stuck_enabled_dpms_on")
        self.assertEqual(res["decision"]["target_brightness"], 153)
        # A genuine low-but-nonzero user dim (1% == raw 3) is preserved, never forced brighter.
        h2 = Harness(self.state)
        self.assertIsNone(h2.step(0.0, outs(ON, ON), 3))
        h2.clock.t += tdg.WAKE_WINDOW_S + 1
        for _ in range(5):
            self.assertIsNone(h2.step(1.0, outs(ON, ON), 3))
        self.assertEqual(h2.calls, [])

    def test_13_boot_daemon_start_dark_pad_restored(self) -> None:
        # Regression: the old boot reconcile zeroed the pad when hyprctl wasn't up yet.
        h = Harness(self.state)
        self.assertIsNone(h.step(0.0, None, 0))  # Hyprland not reachable yet -> no action
        res = h.step(1.0, outs(ON, ON), 0)  # compositor up, pad dark -> restore within wake window
        self.assertEqual(res["decision"]["reason"], "dark_after_wake_or_reload")
        rec = tdg.reconcile_disabled_screenpad(dry_run=True, actual_brightness_override=82, pad_probe=lambda: None)
        self.assertEqual(rec["reason"], "hypr_unknown")
        self.assertFalse(rec["enforced"])

    def test_14_pad_dpms_off_while_should_be_on_needs_confirm(self) -> None:
        h = Harness(self.state)
        h.rec.last_wake_t = h.clock.t - 100
        h.step(100.0, outs(ON, ON), 150)
        self.assertIsNone(h.step(1.0, outs(ON, OFF), 150))  # first sight: confirming
        res = h.step(0.2, outs(ON, OFF), 150)
        self.assertIsNone(res)  # 0.2 s < 0.3 s confirm
        res = h.step(0.2, outs(ON, OFF), 150)
        self.assertEqual(res["decision"]["reason"], "pad_dpms_off_while_should_be_on")
        self.assertTrue(res["decision"]["need_dpms_on"])

    def test_15_enabled_primary_asleep_never_wakes_pad(self) -> None:
        # An ENABLED-but-DPMS-off eDP-1 blocks wake (dual-mode sleep-all). An intentionally
        # DISABLED eDP-1 is resource-min mode and is covered by tests 22..25 instead.
        h = Harness(self.state)
        for _ in range(5):
            self.assertIsNone(h.step(1.0, outs(OFF, OFF), 0))
            self.assertIsNone(h.step(1.0, outs(OFF, DIS), 0))
        self.assertEqual(h.calls, [])

    def test_16_failure_backoff(self) -> None:
        h = Harness(self.state, exec_ok=False)
        h.step(0.0, outs(ON, ON), 0)
        self.assertEqual(len(h.calls), 1)
        h.step(1.0, outs(ON, ON), 0)
        self.assertEqual(len(h.calls), 1)  # within 2 s backoff
        h.step(1.5, outs(ON, ON), 0)
        self.assertEqual(len(h.calls), 2)
        h.step(3.0, outs(ON, ON), 0)
        self.assertEqual(len(h.calls), 2)  # within 5 s backoff

    # ---- 5. brightness memory -----------------------------------------------------------------
    def test_17_live_brightness_memory_clamped_and_stable(self) -> None:
        h = Harness(self.state)
        h.step(0.0, outs(ON, ON), 140)
        self.assertEqual(tdg.load_state(self.state)["saved_screenpad_brightness"], 153)  # not yet stable
        h.step(1.0, outs(ON, ON), 140)
        self.assertEqual(tdg.load_state(self.state)["saved_screenpad_brightness"], 140)
        h.step(1.0, outs(ON, ON), 10)
        h.step(1.0, outs(ON, ON), 10)
        self.assertEqual(tdg.load_state(self.state)["saved_screenpad_brightness"], 10)  # >= floor: exact
        h.step(1.0, outs(ON, ON), 2)
        h.step(1.0, outs(ON, ON), 2)
        self.assertEqual(tdg.load_state(self.state)["saved_screenpad_brightness"], tdg.SCREENPAD_SAFE_MIN)
        h.step(1.0, outs(ON, DIS), 200)  # DP-3 disabled: never learn
        h.step(1.0, outs(ON, DIS), 200)
        self._set_state(screen_sleep_active=True)  # never learn during sleep-all fade
        h.step(1.0, outs(ON, ON), 60)
        h.step(1.0, outs(ON, ON), 60)
        self.assertEqual(tdg.load_state(self.state)["saved_screenpad_brightness"], tdg.SCREENPAD_SAFE_MIN)

    def test_18_clamp_and_default(self) -> None:
        self.assertEqual(tdg.SCREENPAD_SAFE_MIN, 3)  # 1% hardware PWM floor, never 0 blackout
        self.assertEqual(disp.SCREENPAD_SAFE_MIN, 3)
        self.assertEqual(tdg.clamp_screenpad_brightness(1), 3)
        self.assertEqual(tdg.clamp_screenpad_brightness(2), 3)
        self.assertEqual(tdg.clamp_screenpad_brightness(3), 3)
        self.assertEqual(tdg.clamp_screenpad_brightness(25), 25)
        self.assertEqual(tdg.clamp_screenpad_brightness(255), 255)
        self.assertEqual(tdg.clamp_screenpad_brightness(256), 255)
        for bad in (0, -5, None, True, 3.5, "90"):
            self.assertIsNone(tdg.clamp_screenpad_brightness(bad))
        self.assertEqual(tdg.resolve_wake_brightness({}), 90)
        self.assertEqual(tdg.resolve_wake_brightness({"saved_screenpad_brightness": 2}), 3)
        self.assertEqual(tdg.resolve_wake_brightness({"saved_screenpad_brightness": 3}), 3)
        self.assertEqual(disp.resolve_screenpad_restore_brightness({"saved_screenpad_brightness": 2}, 180), 3)
        self.assertEqual(disp.resolve_screenpad_restore_brightness({"saved_screenpad_brightness": 300}, 180), 255)
        self.assertEqual(disp.resolve_screenpad_restore_brightness({"saved_screenpad_brightness": 0}, 180), 180)

    # ---- 6. Hyprland IPC against fake UNIX servers --------------------------------------------
    def test_19_socket2_classify_and_listener_reconnect(self) -> None:
        self.assertEqual(tdg.classify_socket2_event("dpms>>DP-3,0"), "dpms_off")
        self.assertEqual(tdg.classify_socket2_event("monitorremovedv2>>2,DP-3,x"), "monitor_removed")
        self.assertIsNone(tdg.classify_socket2_event("activewindow>>a,b"))
        self.assertIsNone(tdg.classify_socket2_event(None))  # type: ignore[arg-type]

        rt = Path(tempfile.mkdtemp(prefix="h2_", dir="/tmp"))
        try:
            sig_dir = rt / "hypr" / "sig"
            sig_dir.mkdir(parents=True)
            srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv.bind(str(sig_dir / ".socket2.sock"))
            srv.listen(2)
            rec = tdg.Dp3WakeReconciler(self.state, dry_run=True, read_outputs=lambda: None, read_brightness=lambda: None)
            kick, stop = threading.Event(), threading.Event()
            with mock.patch.dict(os.environ, {"XDG_RUNTIME_DIR": str(rt), "HYPRLAND_INSTANCE_SIGNATURE": "stale"}):
                th = threading.Thread(target=tdg._socket2_listener_loop, args=(rec, kick, stop), daemon=True)
                th.start()
                c1, _ = srv.accept()
                c1.sendall(b"workspace>>2\nmonitoraddedv2>>1,DP-3,ASUS\n")
                self.assertTrue(kick.wait(3.0))
                self.assertTrue(rec.pending_wake)
                kick.clear()
                rec.pending_wake = False
                c1.close()  # Hyprland reload/restart -> listener must reconnect
                c2, _ = srv.accept()
                self.assertTrue(kick.wait(3.0))
                self.assertTrue(rec.pending_wake)
                stop.set()
                c2.close()
                th.join(3.0)
            srv.close()
        finally:
            shutil.rmtree(rt)

    def test_20_request_socket_query_outputs(self) -> None:
        rt = Path(tempfile.mkdtemp(prefix="h1_", dir="/tmp"))
        try:
            sig_dir = rt / "hypr" / "sig"
            sig_dir.mkdir(parents=True)
            srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv.bind(str(sig_dir / ".socket.sock"))
            srv.listen(1)
            reply = json.dumps([
                {"name": "eDP-1", "disabled": False, "dpmsStatus": True},
                {"name": "DP-3", "disabled": False, "dpmsStatus": False},
            ]).encode()
            got: list[bytes] = []

            def serve() -> None:
                c, _ = srv.accept()
                got.append(c.recv(1024))
                c.sendall(reply)
                c.close()

            th = threading.Thread(target=serve, daemon=True)
            th.start()
            with mock.patch.dict(os.environ, {"XDG_RUNTIME_DIR": str(rt), "HYPRLAND_INSTANCE_SIGNATURE": "sig"}):
                o = tdg.query_outputs()
            th.join(3.0)
            srv.close()
            self.assertEqual(got, [b"j/monitors all"])
            self.assertEqual(o, {"eDP-1": ON, "DP-3": OFF})
            self.assertIsNone(tdg.outputs_from_monitors({"not": "a list"}))
            self.assertEqual(tdg.outputs_from_monitors([{"name": "DP-3", "disabled": True, "dpmsStatus": True}]),
                             {"DP-3": DIS})
        finally:
            shutil.rmtree(rt)

    # ---- 7. isolated-mode parity --------------------------------------------------------------
    def test_21_three_x_I_B_selftest_parity(self) -> None:
        env = {k: v for k, v in os.environ.items() if not k.startswith("PYTHON")}
        guard = str(BIN_DIR / "aletheion_therm_display_guard.py")
        display = str(BIN_DIR / "aletheion_display.py")
        modes = (["-I", "-B"], ["-I", "-B"], ["-I", "-B"], ["-I", "-O", "-B"], ["-I", "-B", "-W", "error"])
        for script, args in ((guard, ["--self-test"]), (display, ["self-test"])):
            outs_seen: list[str] = []
            for flags in modes:
                p = subprocess.run([sys.executable, *flags, script, *args], capture_output=True, text=True,
                                   env=env, timeout=60, check=False)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(p.stderr, "")
                self.assertTrue(json.loads(p.stdout)["all_passed"])
                outs_seen.append(p.stdout)
            p = subprocess.run([sys.executable, "-B", script, *args], capture_output=True, text=True,
                               env={**env, "PYTHONHASHSEED": "42"}, timeout=60, check=False)
            outs_seen.append(p.stdout)
            self.assertEqual(len(set(outs_seen)), 1, f"non-identical self-test output for {script}")

    # ---- 8. eDP-1-disabled resource-min mode + 1% PWM floor -----------------------------------
    def test_22_edp_disabled_dp3_wakes_dark_restores_floor(self) -> None:
        # (a) eDP-1 disabled=true (resource-min): a dark DP-3 DPMS wake must restore >= 3,
        # never bail out with "primary_asleep".
        self._set_state(saved_screenpad_brightness=1, screen_sleep_active=True)  # sub-floor saved -> 3
        h = Harness(self.state)
        self.assertIsNone(h.step(0.0, outs(DIS, ON), 3))  # resource-min, pad lit at 1%
        h.clock.t += tdg.WAKE_WINDOW_S + 1
        self.assertIsNone(h.step(1.0, outs(DIS, ON), 3))
        self.assertIsNone(h.step(0.05, outs(DIS, OFF), 0))  # sleep-all: DPMS off + backlight 0
        res = h.step(0.2, outs(DIS, ON), 0)  # activity wakes DP-3 DPMS; pad still dark
        self.assertIsNotNone(res)
        self.assertEqual(res["decision"]["reason"], "dark_on_dpms_wake")
        self.assertGreaterEqual(res["decision"]["target_brightness"], 3)
        self.assertEqual(res["decision"]["target_brightness"], 3)
        cmds: list[list[str]] = []
        reads = iter([0, 0, 3])
        ex = tdg.execute_wake_action(
            res["decision"], state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(DIS, ON), read_brightness=lambda: next(reads),
            run_cmd=lambda c, **_k: (cmds.append(c), (0, "ok", ""))[1], sleep_fn=lambda _s: None,
        )
        self.assertTrue(ex["ok"])
        self.assertEqual(ex["verified_actual_brightness"], 3)
        self.assertEqual(cmds, [["brightnessctl", "-d", "asus_screenpad", "set", "3"]])
        self.assertFalse(tdg.load_state(self.state)["screen_sleep_active"])

    def test_23_one_percent_raw3_preserved_across_wake(self) -> None:
        # (b) A genuine 1% setting (raw 3) survives sleep-all + wake untouched: no 25 bump.
        self._set_state(saved_screenpad_brightness=3)
        h = Harness(self.state)
        self.assertIsNone(h.step(0.0, outs(ON, ON), 3))
        self.assertIsNone(h.step(1.0, outs(ON, ON), 3))  # stable 1%: memory keeps exactly 3
        self.assertEqual(tdg.load_state(self.state)["saved_screenpad_brightness"], 3)
        self.assertEqual(h.calls, [])
        self._set_state(screen_sleep_active=True)
        self.assertIsNone(h.step(0.0, outs(ON, ON), 0))  # sleep-all cuts backlight first: confirming
        self.assertIsNone(h.step(0.05, outs(OFF, OFF), 0))
        res = h.step(30.0, outs(ON, ON), 0)  # input wake
        self.assertEqual(res["decision"]["reason"], "dark_on_dpms_wake")
        self.assertEqual(res["decision"]["target_brightness"], 3)
        cmds: list[list[str]] = []
        reads = iter([0, 0, 3])
        ex = tdg.execute_wake_action(
            res["decision"], state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(ON, ON), read_brightness=lambda: next(reads),
            run_cmd=lambda c, **_k: (cmds.append(c), (0, "ok", ""))[1], sleep_fn=lambda _s: None,
        )
        self.assertTrue(ex["ok"])
        self.assertEqual(ex["verified_actual_brightness"], 3)
        self.assertEqual(cmds, [["brightnessctl", "-d", "asus_screenpad", "set", "3"]])

    def test_24_dark_enabled_dpms_on_no_transition_recovers_after_0_8s(self) -> None:
        # (c) Enabled + DPMS-on + actual_brightness == 0 with NO wake transition (and outside
        # the wake window) recovers once darkness persists >= 0.8 s, for both eDP-1 states.
        self.assertLessEqual(tdg.WAKE_DARK_CONFIRM_S, 0.8)
        for edp in (ON, DIS):
            h = Harness(self.state)
            self.assertIsNone(h.step(0.0, outs(edp, ON), 153))
            h.clock.t += tdg.WAKE_WINDOW_S + 1
            self.assertIsNone(h.step(1.0, outs(edp, ON), 153))
            self.assertIsNone(h.step(0.0, outs(edp, ON), 0))  # dark begins, no transition
            self.assertIsNone(h.step(0.5, outs(edp, ON), 0))  # 0.5 s < 0.8 s
            res = h.step(0.4, outs(edp, ON), 0)  # 0.9 s >= 0.8 s
            self.assertIsNotNone(res)
            self.assertEqual(res["decision"]["reason"], "dark_stuck_enabled_dpms_on")
            self.assertEqual(res["decision"]["target_brightness"], 153)
            self.assertFalse(res["decision"]["need_enable"])
            self.assertFalse(res["decision"]["need_dpms_on"])

    def test_25_edp_disabled_never_reenabled_by_reconciler(self) -> None:
        # (d) With eDP-1 disabled=true, every restore path touches DP-3 + DPMS only: no command
        # may re-enable (or even name) the primary OLED.
        self._set_state(saved_screenpad_brightness=3)
        for pad_state in (DIS, OFF, ON):
            cmds: list[list[str]] = []
            reads = iter([0, 0, 3])
            res = tdg.execute_wake_action(
                {"action": "restore", "reason": "resource_min_test"},
                state_path=self.state, dry_run=False,
                read_outputs=lambda ps=pad_state: outs(DIS, ps),
                read_brightness=lambda: next(reads),
                run_cmd=lambda c, **_k: (cmds.append(c), (0, "ok", ""))[1],
                sleep_fn=lambda _s: None,
            )
            self.assertTrue(res["ok"], res)
            self.assertEqual(cmds[-1], ["brightnessctl", "-d", "asus_screenpad", "set", "3"])
            for c in cmds:
                self.assertNotIn("eDP-1", " ".join(c))
        # DPMS-eval fallback (enable-all) must not name/re-enable eDP-1 either.
        cmds = []
        reads = iter([0, 0, 3])

        def run(cmd: list[str], **_k: object) -> tuple[int, str, str]:
            cmds.append(cmd)
            if cmd[-1] == tdg.PAD_LUA_DPMS_ON:
                return 0, "error: no such monitor arg", ""
            return 0, "ok", ""

        res = tdg.execute_wake_action(
            {"action": "restore"}, state_path=self.state, dry_run=False,
            read_outputs=lambda: outs(DIS, OFF), read_brightness=lambda: next(reads),
            run_cmd=run, sleep_fn=lambda _s: None,
        )
        self.assertTrue(res["ok"])
        self.assertEqual(cmds[1][-1], tdg.ALL_LUA_DPMS_ON)
        for c in cmds:
            self.assertNotIn("eDP-1", " ".join(c))
        # Reconciler level: eDP-1 disabled + DP-3 disabled re-enables DP-3 ONLY, at the 1% floor.
        h = Harness(self.state)
        self.assertIsNone(h.step(0.0, outs(DIS, DIS), 0))  # pad-off confirming
        res = h.step(1.0, outs(DIS, DIS), 0)
        self.assertIsNotNone(res)
        self.assertTrue(res["decision"]["need_enable"])
        self.assertEqual(res["decision"]["target_brightness"], 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)
