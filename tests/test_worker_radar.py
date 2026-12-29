"""Unit tests for aletheion-worker-radar (stdlib unittest, zero bare asserts).

Run:
  python3 -I -B    -m unittest discover -s ~/Projects/expedition/tests -p 'test_worker_radar.py' -v
  python3 -I -O -B -m unittest discover -s ~/Projects/expedition/tests -p 'test_worker_radar.py' -v
  python3 -I -B -W error -m unittest discover -s ~/Projects/expedition/tests -p 'test_worker_radar.py' -v
"""
import importlib.machinery
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

RADAR_PATH = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "bin", "aletheion-worker-radar")
_loader = importlib.machinery.SourceFileLoader("worker_radar", RADAR_PATH)
_spec = importlib.util.spec_from_loader("worker_radar", _loader)
radar = importlib.util.module_from_spec(_spec)
_loader.exec_module(radar)

QWEN_SCRIPT = "/home/test/.local/share/mise/installs/qwen/latest/node_modules/@qwen-code/qwen-code/cli-entry.js"


def make_proc(root, pid, comm, argv, ppid=1, utime=100, stime=50, starttime=1000,
              rss_kb=204800, cwd=None, fds=None):
    """Build a fake /proc/<pid> entry (cmdline, comm, stat, status, cwd, fd)."""
    base = os.path.join(root, str(pid))
    os.makedirs(os.path.join(base, "fd"), exist_ok=True)
    with open(os.path.join(base, "comm"), "w") as fh:
        fh.write(comm + "\n")
    with open(os.path.join(base, "cmdline"), "wb") as fh:
        fh.write(("\0".join(argv) + "\0").encode())
    after = ["S", str(ppid), str(pid), str(pid), "0", "-1", "4194560",
             "0", "0", "0", "0", str(utime), str(stime), "0", "0", "20", "0",
             "1", "0", str(starttime)] + ["0"] * 8
    with open(os.path.join(base, "stat"), "w") as fh:
        fh.write(f"{pid} ({comm}) " + " ".join(after) + "\n")
    with open(os.path.join(base, "status"), "w") as fh:
        fh.write(f"Name:\t{comm}\nVmRSS:\t{rss_kb} kB\n")
    if cwd:
        os.symlink(cwd, os.path.join(base, "cwd"))
    for fd, target in (fds or {}).items():
        os.symlink(target, os.path.join(base, "fd", str(fd)))
    return base


class ProcFixture(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = self._tmp.name
        self.proc = os.path.join(self.root, "proc")
        self.home = os.path.join(self.root, "home")
        os.makedirs(self.proc)
        os.makedirs(self.home)
        with open(os.path.join(self.proc, "uptime"), "w") as fh:
            fh.write("10000.00 50000.00\n")
        self.now = time.time()

    def make_log(self, name, content=b"x" * 4096, age=0.0):
        path = os.path.join(self.root, name)
        with open(path, "wb") as fh:
            fh.write(content)
        stamp = self.now - age
        os.utime(path, (stamp, stamp))
        return path


class TestClassify(unittest.TestCase):
    def test_claude_headless(self):
        self.assertEqual(radar.classify(["claude", "-p", "do things", "--model", "model-a"]), ("claude", "worker"))

    def test_claude_interactive(self):
        self.assertEqual(radar.classify(["claude", "--model", "model-b"]), ("claude", "tui"))

    def test_claude_native_mise_path(self):
        argv = ["/home/test/.local/share/mise/installs/claude/latest/claude", "--effort", "high"]
        self.assertEqual(radar.classify(argv), ("claude", "tui"))

    def test_qwen_node_hosted_headless(self):
        argv = ["node", QWEN_SCRIPT, "-m", "model-x", "--fallback-model", "a,b", "-o", "stream-json", "-p", "prompt"]
        self.assertEqual(radar.classify(argv), ("qwen", "worker"))

    def test_qwen_node_hosted_interactive(self):
        self.assertEqual(radar.classify(["node", QWEN_SCRIPT]), ("qwen", "tui"))

    def test_vibe_uv_python_hosted(self):
        argv = ["/home/test/.local/share/uv/tools/mistral-vibe/bin/python",
                "/home/test/.local/share/uv/tools/mistral-vibe/bin/vibe", "--model", "model-f"]
        self.assertEqual(radar.classify(argv), ("vibe", "tui"))

    def test_muse(self):
        argv = ["/home/test/.local/share/mise/installs/muse/latest/muse", "--model", "muse-x", "-p", "go"]
        self.assertEqual(radar.classify(argv), ("muse", "worker"))

    def test_opencode_run_is_worker(self):
        argv = ["node", "/home/test/.local/share/mise/installs/opencode/latest/bin/opencode", "run", "-m", "anthropic/claude"]
        self.assertEqual(radar.classify(argv), ("opencode", "worker"))

    def test_opencode_serve_is_daemon(self):
        self.assertEqual(radar.classify(["opencode.exe", "serve"]), ("opencode", "daemon"))

    def test_opencode_pty_is_daemon(self):
        self.assertEqual(radar.classify(["opencode-pty", "daemon"]), ("opencode", "daemon"))

    def test_opencode_tui(self):
        self.assertEqual(radar.classify(["opencode"]), ("opencode", "tui"))

    def test_hermes_chat_q(self):
        self.assertEqual(radar.classify(["hermes", "chat", "-q", "hello"]), ("hermes", "worker"))
        self.assertEqual(radar.classify(["hermes"]), ("hermes", "tui"))

    def test_commandcode(self):
        self.assertEqual(radar.classify(["commandcode", "-p", "x"]), ("commandcode", "worker"))

    def test_codex_exec(self):
        self.assertEqual(radar.classify(["codex", "exec", "x"]), ("codex", "worker"))
        self.assertEqual(radar.classify(["codex"]), ("codex", "tui"))

    def test_unrelated_processes_ignored(self):
        for argv in (["bash", "-c", "qwen -m x -p y"], ["ffmpeg", "-i", "x"], ["foot", "-e", "qwen"], []):
            self.assertIsNone(radar.classify(argv))

    def test_comm_fallback(self):
        self.assertEqual(radar.classify(["/opt/weird-binary"], "claude"), ("claude", "tui"))


class TestFlags(unittest.TestCase):
    def test_qwen_flags(self):
        argv = ["node", QWEN_SCRIPT, "-m", "model-x", "--fallback-model", "model-d,model-e", "-p", "x"]
        flags = radar.parse_flags(argv)
        self.assertEqual(flags["model"], "model-x")
        self.assertEqual(flags["fallback_model"], "model-d,model-e")

    def test_claude_model_effort(self):
        flags = radar.parse_flags(["claude", "--model", "model-a", "--effort", "high", "-p", "x"])
        self.assertEqual(flags["model"], "model-a")
        self.assertEqual(flags["effort"], "high")

    def test_opencode_provider_model(self):
        flags = radar.parse_flags(["opencode", "run", "-m", "vendor/model-c"])
        self.assertEqual(flags["model"], "vendor/model-c")

    def test_equals_form(self):
        self.assertEqual(radar.parse_flags(["claude", "--model=model-b"])["model"], "model-b")

    def test_prompt_blob_not_parsed_as_flags(self):
        flags = radar.parse_flags(["qwen", "-p", "please use --model foo and -m bar in the script"])
        self.assertNotIn("model", flags)


class TestTaskLabel(unittest.TestCase):
    def test_harness_suffix_stripped(self):
        self.assertEqual(radar.task_label("/x/scratch/HYGIENE_AUDIT_qwen.log"), "HYGIENE_AUDIT")
        self.assertEqual(radar.task_label("/x/scratch/LANE2_FINISH_qwen.log"), "LANE2_FINISH")
        self.assertEqual(radar.task_label("/x/scratch/foo_claude.log"), "foo")

    def test_revision_suffix_stripped(self):
        self.assertEqual(radar.task_label("/x/scratch/CORPUS_PASS105_r2_qwen.log"), "CORPUS_PASS105")

    def test_prompt_prefix_stripped(self):
        self.assertEqual(radar.task_label("/x/scratch/PROMPT_OS_WORKER_RADAR.md"), "OS_WORKER_RADAR")

    def test_plain_and_empty(self):
        self.assertEqual(radar.task_label("/x/plain.log"), "plain")
        self.assertEqual(radar.task_label(""), "worker")

    def test_extract_assign_quoting(self):
        self.assertEqual(radar._extract_assign('LOG="/a/b.log" tail', "LOG=", ".log"), "/a/b.log")
        self.assertEqual(radar._extract_assign("LOG='/a/b.log' tail", "LOG=", ".log"), "/a/b.log")
        self.assertEqual(radar._extract_assign("LOG=/a/b.log; next", "LOG=", ".log"), "/a/b.log")
        self.assertEqual(radar._extract_assign("NOLOG=/a/b.log", "LOG=", ".log"), "")


class TestScanWorkers(ProcFixture):
    def test_fd_log_attribution_and_heartbeat(self):
        log = self.make_log("HYGIENE_AUDIT_qwen.log", content=b"y" * 8192, age=5)
        make_proc(self.proc, 100, "node-MainThread", ["node", QWEN_SCRIPT, "-m", "model-x", "-p", "x"],
                  fds={1: log, 2: log})
        workers, daemons = radar.scan_workers(self.proc, self.home, self.now)
        self.assertEqual(len(workers), 1)
        w = workers[0]
        self.assertEqual(w["task"], "HYGIENE_AUDIT")
        self.assertEqual(w["model"], "model-x")
        self.assertEqual(w["log_path"], log)
        self.assertAlmostEqual(w["log_kb"], 8.0, places=1)
        self.assertLessEqual(w["heartbeat_age_s"], 6.0)
        self.assertFalse(w["stall"])
        self.assertEqual(daemons, [])

    def test_stall_flag_over_180s(self):
        log = self.make_log("LANE2_FINISH_qwen.log", age=400)
        make_proc(self.proc, 101, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "x"], fds={1: log})
        workers, _ = radar.scan_workers(self.proc, self.home, self.now)
        self.assertTrue(workers[0]["stall"])
        self.assertGreaterEqual(workers[0]["heartbeat_age_s"], 399.0)

    def test_parent_shell_log_attribution(self):
        log = self.make_log("CORPUS_PASS105_r2_qwen.log")
        script = f'EXP=/x\nLOG="{log}"\nqwen -m model-x -p "go" > "$LOG" 2>&1'
        make_proc(self.proc, 200, "bash", ["bash", "-c", script])
        make_proc(self.proc, 201, "node-MainThread", ["node", QWEN_SCRIPT, "-m", "model-x", "-p", "go"], ppid=200)
        workers, _ = radar.scan_workers(self.proc, self.home, self.now)
        self.assertEqual(len(workers), 1)
        self.assertEqual(workers[0]["task"], "CORPUS_PASS105")
        self.assertEqual(workers[0]["log_path"], log)

    def test_same_harness_child_deduped(self):
        make_proc(self.proc, 300, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "x"])
        make_proc(self.proc, 301, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "subagent"], ppid=300)
        workers, _ = radar.scan_workers(self.proc, self.home, self.now)
        self.assertEqual([w["pid"] for w in workers], [300])

    def test_daemons_separated_from_workers(self):
        make_proc(self.proc, 400, "opencode", ["opencode.exe", "serve"])
        make_proc(self.proc, 401, "opencode-pty", ["opencode-pty", "daemon"])
        workers, daemons = radar.scan_workers(self.proc, self.home, self.now)
        self.assertEqual(workers, [])
        self.assertEqual({d["pid"] for d in daemons}, {400, 401})
        self.assertTrue(all(d["kind"] == "daemon" for d in daemons))

    def test_metrics_and_vanished_pids(self):
        make_proc(self.proc, 500, "claude", ["claude", "-p", "x", "--model", "model-a"],
                  utime=5000, stime=1000, starttime=9900 * 100, rss_kb=512 * 1024)
        workers, _ = radar.scan_workers(self.proc, self.home, self.now)
        w = workers[0]
        self.assertAlmostEqual(w["elapsed_s"], 100.0, delta=1.0)
        self.assertGreater(w["cpu_pct"], 1.0)
        self.assertAlmostEqual(w["rss_mb"], 512.0, places=1)
        empty = radar.scan_workers(os.path.join(self.root, "missing"), self.home, self.now)
        self.assertEqual(empty, ([], []))

    def test_interactive_tui_label(self):
        make_proc(self.proc, 600, "claude", ["claude"], cwd=self.home)
        workers, _ = radar.scan_workers(self.proc, self.home, self.now)
        self.assertEqual(workers[0]["kind"], "tui")
        self.assertEqual(workers[0]["task"], "interactive")


class TestSwarm(ProcFixture):
    def write_members(self, session, payload, age=0.0):
        directory = os.path.join(self.home, ".gemini", "antigravity-cli", "brain", session, ".system_generated", "swarm")
        os.makedirs(directory, exist_ok=True)
        path = os.path.join(directory, "members.json")
        with open(path, "w") as fh:
            json.dump(payload, fh)
        stamp = self.now - age
        os.utime(path, (stamp, stamp))
        return path

    def test_state_working_format(self):
        raw = json.dumps({"members": {"w1": {"state": "working", "model": "m1"},
                                      "w2": {"state": "idle", "model": "m2"}}}).encode()
        out = radar.parse_swarm(raw, 1.0)
        self.assertEqual([w["task"] for w in out], ["w1"])
        self.assertEqual(out[0]["harness"], "antigravity")

    def test_phase_running_format_and_coordinator(self):
        raw = json.dumps({"members": {
            "coordinator": {"phase": "RUNNING", "role": "coordinator", "applied_model": "swarm-model-a"},
            "dead": {"phase": "KILLED", "killed": True},
            "worker-a": {"phase": "RUNNING", "role": "worker", "model": "swarm-model-b"}}}).encode()
        out = radar.parse_swarm(raw, 2.0)
        kinds = {w["task"]: w["kind"] for w in out}
        self.assertEqual(kinds, {"coordinator": "coordinator", "worker-a": "worker"})

    def test_latest_session_wins_and_cache(self):
        self.write_members("old", {"members": {"a": {"state": "working"}}}, age=500)
        self.write_members("new", {"members": {"b": {"state": "working", "model": "mx"}}}, age=1)
        out = radar.scan_swarm(self.home, self.now)
        self.assertEqual([w["task"] for w in out], ["b"])
        cached = radar.scan_swarm(self.home, self.now)
        self.assertEqual([w["task"] for w in cached], ["b"])
        self.write_members("new", {"members": {"c": {"state": "working"}}}, age=0)
        refreshed = radar.scan_swarm(self.home, self.now + 1)
        self.assertEqual([w["task"] for w in refreshed], ["c"])

    def test_missing_brain_graceful(self):
        self.assertEqual(radar.scan_swarm(self.home, self.now), [])


class TestGpuLock(ProcFixture):
    def test_lock_holders_parsing(self):
        text = ("1: POSIX  ADVISORY  WRITE 1100 00:1a:6127 0 EOF\n"
                "2: FLOCK  ADVISORY  WRITE 4242 00:1e:206850 0 EOF\n"
                "3: FLOCK  ADVISORY  WRITE 1522 00:4f:112 0 EOF\n")
        self.assertEqual(radar.lock_holders(text, "00:1e:206850"), [4242])
        self.assertEqual(radar.lock_holders(text, "ff:ff:ffffff"), [])

    def test_real_flock_is_found_in_real_proc_locks(self):
        """The fixtures above can't tell whether the format matches the kernel's; this can."""
        import fcntl
        for relative in (".cache/aletheia-locks/heavy_model_loader.lock", "mlos.lock"):
            path = os.path.join(self.home, relative)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as fh, \
                    mock.patch.dict(os.environ, {"MLOS_GPU_LEASE_LOCK": os.path.join(self.home, "mlos.lock")}), \
                    mock.patch.object(radar, "gpu_compute_apps", return_value=[]):
                self.assertFalse(radar.scan_gpu_lock("/proc", self.home)["held"])
                fcntl.flock(fh, fcntl.LOCK_EX)
                out = radar.scan_gpu_lock("/proc", self.home)
                self.assertEqual((out["held"], out["holders"], out["lock_path"]), (True, [os.getpid()], path))

    def test_btrfs_device_mismatch_uses_open_files(self):
        text = "1: FLOCK  ADVISORY  WRITE 42 00:1b:500 0 EOF\n2: FLOCK  ADVISORY  WRITE 43 00:1b:500 0 EOF\n"
        self.assertEqual(radar.lock_holders(text, "00:2f:500"), [])
        self.assertEqual(radar.lock_holders(text, "00:2f:500", lambda pid: pid == 43), [43])

    def test_refresh_survives_python_without_spawn_setsid(self):
        with mock.patch.object(radar.os, "posix_spawn", side_effect=NotImplementedError), \
                mock.patch("subprocess.Popen") as popen:
            radar.spawn_gpu_refresh()
        self.assertTrue(popen.call_args.kwargs["start_new_session"])

    def test_held_lock_triggers_gpu_query(self):
        lock_dir = os.path.join(self.home, ".cache", "aletheia-locks")
        os.makedirs(lock_dir)
        lock = os.path.join(lock_dir, "heavy_model_loader.lock")
        open(lock, "w").close()
        devino = radar.lock_devino(lock)
        with open(os.path.join(self.proc, "locks"), "w") as fh:
            fh.write(f"1: FLOCK  ADVISORY  WRITE 7777 {devino} 0 EOF\n")
        fake_apps = [{"pid": 7777, "name": "python3", "vram_mb": 6000}]
        with mock.patch.object(radar, "gpu_compute_apps", return_value=fake_apps) as gpu_mock:
            out = radar.scan_gpu_lock(self.proc, self.home)
        self.assertTrue(out["held"])
        self.assertEqual(out["holders"], [7777])
        self.assertEqual(out["gpu_apps"], fake_apps)
        gpu_mock.assert_called_once()

    def test_unheld_lock_skips_gpu_query(self):
        lock_dir = os.path.join(self.home, ".cache", "aletheia-locks")
        os.makedirs(lock_dir)
        open(os.path.join(lock_dir, "heavy_model_loader.lock"), "w").close()
        with open(os.path.join(self.proc, "locks"), "w") as fh:
            fh.write("1: FLOCK  ADVISORY  WRITE 1 00:ff:999 0 EOF\n")
        with mock.patch.object(radar, "gpu_compute_apps") as gpu_mock:
            out = radar.scan_gpu_lock(self.proc, self.home)
        self.assertFalse(out["held"])
        self.assertEqual(out["gpu_apps"], [])
        gpu_mock.assert_not_called()

    def test_gpu_cache_roundtrip_and_staleness(self):
        payload = {"held": True, "holders": [5], "gpu_apps": [], "lock_path": "/x"}
        radar.write_gpu_cache(self.home, payload, self.now)
        fresh, stale = radar.read_gpu_cache(self.home, self.now + 1)
        self.assertFalse(stale)
        self.assertEqual(fresh["holders"], [5])
        _, stale_old = radar.read_gpu_cache(self.home, self.now + radar.GPU_CACHE_TTL + 1)
        self.assertTrue(stale_old)
        missing, stale_missing = radar.read_gpu_cache(os.path.join(self.root, "nope"), self.now)
        self.assertIsNone(missing)
        self.assertTrue(stale_missing)


class TestOutputs(ProcFixture):
    def snapshot_with(self, workers=(), gpu=None, daemons=()):
        return radar.snapshot(self.proc, self.home, self.now,
                              gpu=gpu or {"held": False, "holders": [], "gpu_apps": [], "lock_path": ""},
                              async_refresh=False)

    def test_idle_bar_and_class(self):
        snap = self.snapshot_with()
        self.assertEqual(radar.bar_text(snap), "◈ 0")
        self.assertEqual(snap["class"], "idle")
        self.assertIn("safe to logout", radar.tooltip_text(snap))

    def test_active_bar_counts(self):
        make_proc(self.proc, 100, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "x"])
        make_proc(self.proc, 101, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "y"])
        make_proc(self.proc, 102, "claude", ["claude", "-p", "z"])
        snap = self.snapshot_with()
        self.assertEqual(snap["total"], 3)
        self.assertEqual(snap["by_harness"], {"qwen": 2, "claude": 1})
        self.assertEqual(radar.bar_text(snap), "◈ 3 · qwen×2 claude×1")
        self.assertEqual(snap["class"], "claude-active")

    def test_gpu_active_class_precedence(self):
        make_proc(self.proc, 100, "claude", ["claude", "-p", "z"])
        snap = self.snapshot_with(gpu={"held": True, "holders": [9], "gpu_apps": [], "lock_path": ""})
        self.assertEqual(snap["class"], "gpu-active")

    def test_waybar_payload_shape_and_sanitization(self):
        make_proc(self.proc, 100, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "x"],
                  fds={1: self.make_log("EVIL<img>_qwen.log")})
        snap = self.snapshot_with()
        payload = radar.waybar_payload(snap)
        self.assertEqual(set(payload), {"text", "tooltip", "class", "total"})
        self.assertNotIn("<", payload["tooltip"])
        self.assertNotIn(">", payload["tooltip"])
        self.assertEqual(payload["total"], 1)

    def test_json_shape(self):
        snap = self.snapshot_with()
        for key in ("total", "by_harness", "gpu_lock", "workers", "daemons", "class", "ts"):
            self.assertIn(key, snap)
        json.dumps(snap)

    def test_hud_render_stall_and_columns(self):
        log = self.make_log("STALLED_TASK_qwen.log", age=500)
        make_proc(self.proc, 100, "node-MainThread", ["node", QWEN_SCRIPT, "-p", "x"], fds={1: log})
        snap = self.snapshot_with()
        frame = radar.render_hud(snap)
        for column in ("HARNESS", "MODEL", "TASK", "PID", "ELAPSED", "CPU%", "RAM", "LOG KB/HB", "GPU/LOCK"):
            self.assertIn(column, frame)
        self.assertIn("STALL?", frame)
        self.assertIn("STALLED_TASK", frame)
        self.assertIn("q/Esc quit", frame)


class TestLiveCli(unittest.TestCase):
    def run_radar(self, *args):
        proc = subprocess.run([sys.executable, "-I", "-S", "-B", RADAR_PATH, *args],
                              capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return proc.stdout

    def test_json_mode(self):
        data = json.loads(self.run_radar("--json"))
        self.assertIsInstance(data["total"], int)
        self.assertIsInstance(data["by_harness"], dict)
        self.assertIn("held", data["gpu_lock"])
        self.assertIsInstance(data["workers"], list)

    def test_bar_mode_single_line(self):
        out = self.run_radar("--bar")
        self.assertEqual(len(out.strip().splitlines()), 1)
        self.assertTrue(out.startswith("◈"))

    def test_waybar_mode(self):
        data = json.loads(self.run_radar("--waybar"))
        self.assertIn("text", data)
        self.assertIn("tooltip", data)
        self.assertIn("class", data)
        self.assertIn(data["class"], ("idle", "active", "claude-active", "gpu-active"))

    def test_hud_once_mode(self):
        out = self.run_radar("--once")
        self.assertIn("ALETHEION WORKER RADAR", out)
        self.assertIn("HARNESS", out)

    def test_unknown_option_rejected(self):
        proc = subprocess.run([sys.executable, "-I", "-S", "-B", RADAR_PATH, "--bogus"],
                              capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 2)


if __name__ == "__main__":
    unittest.main()
