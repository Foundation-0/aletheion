#!/usr/bin/env python3
"""Tests for the `aletheion` command: GPU lease, jobs, ledger, inference, MCP, sandbox, upgrade.

Stdlib only, run against throwaway homes; nothing here touches the real one.
"""
import fcntl
import http.server
import io
import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "lib"))
from aletheion_os import core, gguf, gpu, infer, jobs, lab, mcp, sandbox, upgrade  # noqa: E402

CLI = [sys.executable, "-I", "-B", str(REPO / "bin/aletheion")]


class Home(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="aletheion_os_")).resolve()
        self.addCleanup(shutil.rmtree, self.root)
        self.home = self.root / "home"
        self.home.mkdir()
        env = {k: v for k, v in os.environ.items() if not k.startswith(("XDG_", "ALETHEION_", "HYPRLAND_"))}
        env.update(HOME=str(self.home), MLOS_GPU_LEASE_LOCK=str(self.root / "mlos.lock"))
        patch = mock.patch.dict(os.environ, env, clear=True)
        patch.start()
        self.addCleanup(patch.stop)
        cwd = os.getcwd()
        self.addCleanup(os.chdir, cwd)
        os.chdir(self.root)

    def repo(self, name="work"):
        path = self.root / name
        path.mkdir()
        (path / "code.py").write_text("x = 1\n")
        for cmd in (["init", "-q"], ["config", "user.email", "t@example.com"], ["config", "user.name", "t"],
                    ["add", "."], ["commit", "-qm", "first"]):
            subprocess.run(["git", "-C", str(path), *cmd], check=True)
        return path


class TestGpuLease(Home):
    def test_excludes_both_other_conventions(self):
        for path in gpu.lock_paths():
            path.parent.mkdir(parents=True, exist_ok=True)
            with open(path, "w") as other:
                fcntl.flock(other, fcntl.LOCK_EX)
                lease = gpu.Lease("eval")
                self.assertFalse(lease.try_acquire(), path)
                self.assertEqual(lease.fds, [])
                self.assertEqual(gpu.lease_status()["holders"], [os.getpid()])
        self.assertFalse(gpu.lease_status()["held"])

    def test_metadata_is_readable_by_mlos_and_removed(self):
        meta = Path(str(gpu.mlos_lock_path()) + ".meta.json")
        with gpu.Lease("train", "x").acquire():
            data = json.loads(meta.read_text())
            self.assertEqual((data["mode"], data["holder_pid"]), ("train", os.getpid()))
            with self.assertRaises(gpu.LeaseBusy):
                gpu.Lease("eval").acquire()
        self.assertFalse(meta.exists())

    def test_survives_a_dead_parent_until_the_child_exits(self):
        lease = gpu.Lease("eval").acquire()
        child = subprocess.Popen(["sleep", "30"], pass_fds=lease.fds)
        lease.release()
        self.assertFalse(gpu.Lease("eval").try_acquire())
        child.kill()
        child.wait()
        with gpu.Lease("eval").acquire():
            pass


class TestJobs(Home):
    def work(self, slots=2):
        with redirect_stdout(io.StringIO()):
            jobs.run_worker(slots, True)

    def test_states_logs_and_secret_cleanup(self):
        ok = jobs.submit(["sh", "-c", 'echo "key=$KEY cuda=[$CUDA_VISIBLE_DEVICES]"'], env={"KEY": "s3cret"})
        bad, gone = jobs.submit(["sh", "-c", "exit 3"]), jobs.submit(["/no/such/program"])
        slow = jobs.submit(["sleep", "60"], timeout_s=1)
        self.assertEqual(jobs.get(ok)["env"].count("KEY"), 1)
        self.assertNotIn("s3cret", json.dumps(jobs.get(ok)))
        self.work(4)
        got = {i: (jobs.get(i)["state"], jobs.get(i)["exit_code"]) for i in (ok, bad, gone, slow)}
        self.assertEqual(got, {ok: ("succeeded", 0), bad: ("failed", 3), gone: ("failed", 127),
                               slow: ("timeout", -signal.SIGTERM)})
        self.assertEqual(jobs.tail(ok), "key=s3cret cuda=[]")
        self.assertEqual(jobs.get(ok)["env"], [])

    def test_gpu_jobs_never_overlap(self):
        script = f'echo in >> {self.root}/order; sleep 0.3; echo out >> {self.root}/order'
        for _ in range(3):
            jobs.submit(["sh", "-c", script], use_gpu=True)
        self.work(4)
        self.assertEqual((self.root / "order").read_text().split(), ["in", "out"] * 3)
        self.assertFalse(gpu.lease_status()["held"])

    def test_priority_then_order(self):
        for name, priority in (("a", 0), ("b", 5), ("c", 0)):
            jobs.submit(["sh", "-c", f"echo {name} >> {self.root}/order"], use_gpu=True, priority=priority)
        self.work()
        self.assertEqual((self.root / "order").read_text().split(), ["b", "a", "c"])

    def test_leftover_children_are_killed_and_lease_freed(self):
        pidfile = self.root / "pid"
        jobs.submit(["sh", "-c", f"sleep 60 & echo $! > {pidfile}"], use_gpu=True)
        self.work()
        self.assertFalse(gpu.lease_status()["held"])
        stat = Path(f"/proc/{pidfile.read_text().strip()}/stat")
        self.assertTrue(not stat.exists() or stat.read_text().rpartition(")")[2].split()[0] == "Z")

    def test_waits_for_vram(self):
        job = jobs.submit(["true"], use_gpu=True, min_free_mib=4000)
        worker = jobs.Worker(1)
        self.addCleanup(worker.conn.close)
        with mock.patch.object(gpu, "query", return_value=[{"memory_free": 1000}]):
            worker.fill()
        self.assertEqual(jobs.get(job)["state"], "queued")
        self.assertIn("4000 MiB", jobs.get(job)["reason"])
        self.assertFalse(gpu.lease_status()["held"])

    def test_cancel_queued_and_running(self):
        queued = jobs.submit(["true"])
        self.assertEqual(jobs.cancel(queued)["state"], "cancelled")
        running = jobs.submit(["sleep", "60"])

        def loop():
            inner = jobs.Worker(1)
            inner.loop(until_idle=True, poll=0.05)
            inner.conn.close()

        worker = threading.Thread(target=loop)
        with redirect_stdout(io.StringIO()):
            worker.start()
            while jobs.get(running)["state"] == "queued":
                time.sleep(0.02)
            jobs.cancel(running)
            worker.join(15)
        self.assertEqual(jobs.get(running)["state"], "cancelled")

    def test_stopping_the_worker_stops_jobs_and_a_crash_marks_them_lost(self):
        job = jobs.submit(["sleep", "60"])
        for sig, state in ((signal.SIGTERM, "cancelled"), (signal.SIGKILL, "lost")):
            proc = subprocess.Popen([*CLI, "job", "worker"], stdout=subprocess.DEVNULL)
            while jobs.get(job)["state"] != "running":
                time.sleep(0.02)
            self.assertTrue(jobs.worker_running())
            pid = jobs.get(job)["pid"]
            proc.send_signal(sig)
            proc.wait(15)
            if sig == signal.SIGKILL:
                os.killpg(pid, signal.SIGKILL)
                self.work()
            self.assertEqual(jobs.get(job)["state"], state)
            job = jobs.submit(["sleep", "60"]) if sig == signal.SIGTERM else job

    def test_the_service_does_not_limit_threads(self):
        # Jobs inherit the worker's environment, so a limit there would slow down every experiment.
        self.assertNotIn("Environment=", (REPO / "systemd/aletheion-jobs.service").read_text())

    def test_only_one_worker(self):
        with open(jobs.jobs_dir() / "worker.lock", "w") as fh:
            fcntl.flock(fh, fcntl.LOCK_EX)
            with self.assertRaises(core.AletheionError):
                jobs.run_worker(1, True)


class TestLab(Home):
    def record(self, name, *lines, seed=0, code=0):
        with redirect_stderr(io.StringIO()):
            return lab.run_once(name, ["sh", "-c", "; ".join([*(f"echo '{x}'" for x in lines), f"exit {code}"])],
                                {}, [], seed, quiet=True)

    def test_records_code_state_and_metrics(self):
        os.chdir(self.repo())
        Path("code.py").write_bytes(b"x = 2\n# caf\xe9\n")
        Path("new.txt").write_text("n")
        row = self.record("a", "metric: loss=0.5", "metric: loss=2.5e-1", "metric: bad=nan", "metric: worse=abc")
        self.assertEqual(row["metrics"], {"loss": 0.25})
        self.assertEqual(row["metrics_rejected"], ["bad", "worse"])
        self.assertTrue(row["git"]["dirty"])
        self.assertEqual(row["git"]["untracked"], ["new.txt"])
        patch = lab.lab_dir() / "runs" / row["id"] / "uncommitted.patch"
        # The patch must restore the exact bytes, even when they aren't UTF-8.
        subprocess.run(["git", "checkout", "-q", "."], check=True)
        subprocess.run(["git", "apply", str(patch)], check=True)
        self.assertEqual(Path("code.py").read_bytes(), b"x = 2\n# caf\xe9\n")

    def test_metrics_file_and_exit_code_through_the_cli(self):
        script = "import json,os;open(os.environ['ALETHEION_METRICS'],'a').write(json.dumps({'acc':int(os.environ['ALETHEION_SEED'])})+'\\n')"
        done = subprocess.run([*CLI, "lab", "run", "--name", "m", "--repeat", "2", "--seed", "7", "--", sys.executable,
                               "-c", script], capture_output=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual([r["metrics"]["acc"] for r in lab.read_ledger()], [7, 8])
        done = subprocess.run([*CLI, "lab", "run", "--name", "m", "--", "sh", "-c", "exit 4"], capture_output=True, check=False)
        self.assertEqual(done.returncode, 4)

    def test_verify_finds_each_kind_of_tampering(self):
        rows = [self.record("a", f"metric: x={i}") for i in range(3)]
        self.assertEqual(lab.verify(), (3, []))
        path, original = lab.ledger_path(), lab.ledger_path().read_text()
        path.write_text(original.replace('"x":1.0', '"x":9.0'))
        self.assertIn("edited", " ".join(lab.verify()[1]))
        lines = original.splitlines(keepends=True)
        path.write_text(lines[0] + lines[2])
        self.assertIn("chain broken", " ".join(lab.verify()[1]))
        path.write_text(original)
        (lab.lab_dir() / "runs" / rows[0]["id"] / "output.log").write_text("other")
        self.assertIn("has changed", " ".join(lab.verify()[1]))

    def test_parallel_runs_keep_one_chain(self):
        procs = [subprocess.Popen([*CLI, "lab", "run", "--name", "p", "--", "true"], stderr=subprocess.DEVNULL)
                 for _ in range(6)]
        self.assertEqual([p.wait() for p in procs], [0] * 6)
        self.assertEqual(lab.verify(), (6, []))

    def test_permutation_test(self):
        # Fully separated groups of 4: only the two extreme splits of C(8,4)=70 are as far apart.
        self.assertAlmostEqual(lab.permutation_p([1, 2, 3, 4], [5, 6, 7, 8])[0], 2 / 70)
        self.assertEqual(lab.permutation_p([0.1, 0.2, 0.3], [0.3, 0.2, 0.1])[0], 1.0)
        a, b = [float(i) for i in range(12)], [float(i) + 0.5 for i in range(12)]
        p, method = lab.permutation_p(a, b)
        self.assertIn("Monte Carlo", method)
        self.assertTrue(0.6 < p < 0.9, p)
        self.assertEqual(p, lab.permutation_p(a, b)[0])

    def test_compare_counts_failures(self):
        for i in range(2):
            self.record("a", f"metric: x={i}")
            self.record("b", f"metric: x={i + 5}")
        self.record("b", "metric: x=100", code=1)
        out = lab.compare("a", "b", "x")
        self.assertEqual((out["b"]["n"], out["b"]["excluded_runs"], out["difference"]), (2, 1, 5.0))
        self.assertIn("warning", out)


def write_gguf(path, meta, tensors, *, cut=0):
    """tensors: {name: bytes}. A minimal version 3 file."""
    def text(s):
        return struct.pack("<Q", len(s)) + s.encode()

    def value(v):
        if isinstance(v, str):
            return struct.pack("<I", 8) + text(v)
        if isinstance(v, list):
            return struct.pack("<IIQ", 9, 4, len(v)) + b"".join(struct.pack("<I", x) for x in v)
        return struct.pack("<II", 4, v)

    head = b"GGUF" + struct.pack("<IQQ", 3, len(tensors), len(meta))
    head += b"".join(text(k) + value(v) for k, v in meta.items())
    offset, body = 0, b""
    for name, size in tensors.items():
        head += text(name) + struct.pack("<IQIQ", 1, size, 0, offset)
        body += b"\0" * (size + -size % 32)
        offset = len(body)
    head += b"\0" * (-len(head) % 32)
    path.write_bytes((head + body)[:len(head + body) - cut])


class TestGguf(Home):
    META = {"general.architecture": "llama", "llama.block_count": 4, "llama.context_length": 8192,
            "llama.embedding_length": 64, "llama.attention.head_count": 8, "llama.attention.head_count_kv": 2}

    def model(self, tensors=None, **extra):
        path = self.root / "m.gguf"
        tensors = tensors or {"token_embd.weight": 3200, **{f"blk.{i}.w": 6400 for i in range(4)}}
        write_gguf(path, {**self.META, **extra}, tensors)
        return path

    def test_sizes_and_cache(self):
        info = gguf.summary(*gguf.read(self.model()))
        self.assertEqual((info["other_bytes"], info["block_bytes"]), (3200, [6400] * 4))
        # 4 layers x (K+V) x 2 KV heads x 8 per head x 1024 tokens x 2 bytes
        self.assertEqual(gguf.cache_bytes(info, 1024), 4 * 2 * 16 * 1024 * 2)
        self.assertEqual(gguf.cache_bytes(info, 1024, "q8_0", "q8_0"), 4 * 2 * 16 * 1024 * 34 // 32)

    def test_plans(self):
        mib = 1 << 20
        info = {"layers": 4, "context_length": 4096, "file_bytes": 40 * mib, "block_bytes": [10 * mib] * 4,
                "expert_bytes": [8 * mib] * 4, "kv_elements": [(512, 512)] * 4, "moe": True, "inexact": []}
        self.assertEqual(gguf.fit(info, 100, 1024, overhead_mib=0)["plan"], "full")
        moe = gguf.fit(info, 30, 1024, overhead_mib=0)
        self.assertEqual((moe["plan"], moe["cpu_moe_layers"]), ("experts-on-cpu", 3))
        dense = gguf.fit({**info, "moe": False}, 25, 1024, overhead_mib=0)
        self.assertEqual((dense["plan"], dense["gpu_layers"]), ("partial", 2))
        self.assertEqual(gguf.fit({**info, "moe": False}, 5, 1024, overhead_mib=0)["plan"], "cpu")

    def test_damaged_files_are_refused(self):
        bad = self.root / "bad.gguf"
        good = self.model().read_bytes()
        for data in (b"", b"GGML" + good[4:], good[:40], b"GGUF" + struct.pack("<IQQ", 3, 1 << 60, 1),
                     b"GGUF" + struct.pack("<IQQQ", 3, 0, 1, 1 << 62), good[:-9000]):
            bad.write_bytes(data)
            with self.assertRaises(core.AletheionError):
                gguf.read(bad)
        with self.assertRaises(core.AletheionError):
            gguf.summary({"general.architecture": "clip"}, {})

    def test_split_model(self):
        write_gguf(self.root / "s-00001-of-00002.gguf", self.META, {"blk.0.w": 640})
        with self.assertRaises(core.AletheionError):
            gguf.read(self.root / "s-00001-of-00002.gguf")
        write_gguf(self.root / "s-00002-of-00002.gguf", {"split.no": 1}, {"blk.1.w": 320})
        self.assertEqual(gguf.summary(*gguf.read(self.root / "s-00001-of-00002.gguf"))["file_bytes"], 960)

    def test_options_after_the_model_reach_us_not_the_server(self):
        out = io.StringIO()
        with redirect_stdout(out):
            infer.main(["serve", str(self.model()), "--ctx", "512", "--dry-run", "--", "--threads", "4"])
        self.assertIn("--ctx-size 512", out.getvalue())
        self.assertTrue(out.getvalue().strip().endswith("--threads 4"))


class FakeModel(http.server.BaseHTTPRequestHandler):
    mode, seen = "ok", []

    def log_message(self, *_args):
        pass

    def reply(self, body, kind="application/json", code=200):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()

    def do_GET(self):
        self.reply(json.dumps({"data": [{"id": "fake"}]}).encode())

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        type(self).seen.append((self.headers.get("Authorization"), body))
        if self.mode == "redirect":
            self.send_response(307)
            self.send_header("Location", "http://127.0.0.1:1/steal")
            self.end_headers()
            return
        if not body.get("stream"):
            self.reply(json.dumps({"choices": [{"message": {"content": "hi"}, "finish_reason": "stop"}]}).encode())
            return
        time.sleep(0.05)
        self.reply(b'data: {"choices":[{"delta":{"role":"assistant"}}]}\n\n', "text/event-stream")
        for _ in range(5):
            self.wfile.write(b'data: {"choices":[{"delta":{"content":"x"}}]}\n\n')
            self.wfile.flush()
            time.sleep(0.05)
        if self.mode != "cut":
            self.wfile.write(b'data: {"choices":[],"usage":{"completion_tokens":10,"prompt_tokens":7}}\n\ndata: [DONE]\n\n')


class TestInfer(Home):
    def setUp(self):
        super().setUp()
        FakeModel.mode, FakeModel.seen = "ok", []
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeModel)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        self.url = f"http://127.0.0.1:{server.server_port}/v1"

    def test_bench_measures_tokens_not_chunks(self):
        row = infer.bench(self.url, None, levels=[2], requests=4, words=4, max_tokens=10)["levels"][0]
        self.assertEqual((row["failed"], row["output_tokens_mean"], row["prompt_tokens_mean"]), (0, 10, 7))
        self.assertGreater(row["ttft_ms_p50"], 45)
        # 9 tokens after the first over about 200 ms make 45 tok/s; counting the 5 chunks would give 20.
        self.assertTrue(25 < row["decode_tok_s_p50"] < 60, row)
        prompts = [b["messages"][0]["content"].split("]")[0] for _, b in FakeModel.seen]
        self.assertEqual(len(prompts), len(set(prompts)), "a repeated prefix would hit the server's cache")

    def test_cut_streams_fail_loudly(self):
        FakeModel.mode = "cut"
        with self.assertRaisesRegex(core.AletheionError, "cut off"):
            infer.bench(self.url, "fake", requests=1, words=4)

    def test_key_goes_only_to_omarchys_endpoint_and_redirects_are_refused(self):
        state = self.home / ".local/state/omarchy/agent-local"
        key = self.home / ".config/omarchy/agent-local/key"
        for path in (state, key.parent):
            path.mkdir(parents=True)
        key.write_text("local-key\n")
        self.assertEqual(infer.chat("q", endpoint=self.url)["text"], "hi")
        self.assertIsNone(FakeModel.seen[-1][0])
        (state / "status.json").write_text(json.dumps(
            {"models": {"r": {"kind": "text", "endpoint": self.url, "unit": "active"}}}))
        infer.chat("q", endpoint=self.url)
        self.assertEqual(FakeModel.seen[-1][0], "Bearer local-key")
        FakeModel.mode = "redirect"
        with self.assertRaises(core.AletheionError):
            infer.chat("q", endpoint=self.url)

    def test_percentile(self):
        self.assertEqual(infer.percentile([4, 1, 3, 2], .5), 2.5)
        self.assertEqual(infer.percentile([5], .99), 5)


class TestMcp(Home):
    def ask(self, method, params=None, **extra):
        return json.loads(mcp.respond(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                  "params": params or {}, **extra})))

    MODERN = {"_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28"}}

    def test_both_protocol_eras(self):
        new = self.ask("server/discover", self.MODERN)["result"]
        self.assertEqual((new["resultType"], new["supportedVersions"]), ("complete", ["2026-07-28"]))
        self.assertIn("ttlMs", self.ask("tools/list", self.MODERN)["result"])
        old = self.ask("initialize", {"protocolVersion": "2025-06-18"})["result"]
        self.assertEqual(old["protocolVersion"], "2025-06-18")
        self.assertNotIn("resultType", self.ask("tools/list")["result"])
        wrong = {"_meta": {"io.modelcontextprotocol/protocolVersion": "1999-01-01"}}
        self.assertEqual(self.ask("tools/list", wrong)["error"]["code"], -32022)
        self.assertEqual(self.ask("nope")["error"]["code"], -32601)
        self.assertIsNone(mcp.respond(b'{"jsonrpc":"2.0","method":"notifications/initialized"}'))
        for junk in (b"{", b"[]", b"[" * 100000, b'{"id":1}', b"\xff"):
            self.assertIn("error", json.loads(mcp.respond(junk)))

    def call(self, tool, /, **arguments):
        result = self.ask("tools/call", {"name": tool, "arguments": arguments})["result"]
        return result["isError"], result["content"][0]["text"]

    def test_tool_schemas_match_functions(self):
        import inspect
        for name, (fn, spec) in mcp.TOOLS.items():
            params = inspect.signature(fn).parameters
            props = set(spec["inputSchema"]["properties"])
            named = {k for k, p in params.items() if p.kind is not p.VAR_KEYWORD}
            self.assertTrue(named <= props, name)
            if len(named) == len(params):
                self.assertEqual(named, props, name)
            needed = {k for k in named if params[k].default is inspect.Parameter.empty}
            self.assertEqual(needed, set(spec["inputSchema"]["required"]), name)

    def test_bad_arguments_are_explained(self):
        for arguments, text in (({"command": "ls", "cwd": "/"}, "type array"), ({"cwd": "/"}, "missing"),
                                ({"command": [], "cwd": "/"}, "empty"), ({"command": ["a"], "cwd": "x"}, "absolute"),
                                ({"command": ["a"], "cwd": "/", "gpu": 1}, "boolean"),
                                ({"command": ["a"], "cwd": "/", "shell": True}, "unknown")):
            failed, message = self.call("job_submit", **arguments)
            self.assertTrue(failed)
            self.assertIn(text, message)

    def test_experiment_from_submit_to_comparison(self):
        for name, base in (("a", 1), ("b", 2)):
            failed, text = self.call("experiment_submit", name=name, cwd=str(self.root), repeat=4, params={"k": 1},
                                     command=["sh", "-c", f'echo "metric: y={base}.$ALETHEION_SEED"'])
            self.assertFalse(failed, text)
        with redirect_stdout(io.StringIO()):
            jobs.run_worker(1, True)
        self.assertEqual({j["state"] for j in jobs.listing()}, {"succeeded"}, jobs.tail(1))
        failed, text = self.call("experiment_compare", a="a", b="b", metric="y")
        self.assertFalse(failed, text)
        self.assertAlmostEqual(json.loads(text)["difference"], 1.0)

    def test_stdio_stays_clean(self):
        lines = b'{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"machine_status"}}\n\n'
        done = subprocess.run([*CLI, "mcp"], input=lines, capture_output=True, check=True)
        self.assertEqual(len(done.stdout.splitlines()), 1)
        self.assertFalse(json.loads(done.stdout)["result"]["isError"])


def sandbox_works():
    return bool(shutil.which("bwrap")) and subprocess.run(
        ["bwrap", "--unshare-user", "--ro-bind", "/", "/", "true"], capture_output=True, check=False).returncode == 0


class TestSandbox(Home):
    def test_refuses_to_expose_home(self):
        for path in (self.home, self.root, Path("/"), Path("/etc")):
            with self.assertRaises(core.AletheionError):
                sandbox.check_workspace(path)
        with self.assertRaises(core.AletheionError):
            sandbox.build(self.repo(), ["true"], ro=[self.root])

    def test_keys_never_reach_argv(self):
        with mock.patch.dict(os.environ, {"ANTHROPIC_API_KEY": "sk-secret", "OTHER_SECRET": "zzz"}):
            argv, env = sandbox.build(self.repo(), ["true"], harness="claude")
        self.assertNotIn("sk-secret", " ".join(argv))
        self.assertEqual(env["ANTHROPIC_API_KEY"], "sk-secret")
        self.assertNotIn("OTHER_SECRET", env)

    @unittest.skipUnless(sandbox_works(), "bubblewrap can't run here")
    def test_escape_routes_are_closed(self):
        (self.home / ".ssh").mkdir()
        (self.home / ".ssh/id").write_text("SECRET")
        work, other = self.repo(), self.repo("other")
        script = f"""
            cat ~/.ssh/id {other}/code.py && echo LEAK
            echo x > .git/hooks/post-checkout && echo HOOK
            git config core.fsmonitor evil && echo CONFIG
            mv .git .git2 && echo RENAME
            touch /usr/x /etc/x && echo SYSTEM
            [ -S "$DBUS_SESSION_BUS_ADDRESS" ] && echo BUS
            [ -e /dev/nvidia0 ] && echo GPU
            echo y > new && git add new && git commit -qm inside && echo COMMITTED
        """
        done = subprocess.run([*CLI, "sandbox", "--no-net", "--workspace", str(work), "--", "sh", "-c", script],
                              capture_output=True, text=True, check=False)
        self.assertEqual(done.stdout.split(), ["COMMITTED"], done.stderr)

    @unittest.skipUnless(sandbox_works(), "bubblewrap can't run here")
    def test_worktree_cannot_repoint_git(self):
        script = 'echo x > .git && echo GITFILE; echo /evil > "$(git rev-parse --git-dir)/commondir" && echo COMMON; ' \
                 'git commit -q --allow-empty -m inside && git branch --show-current'
        done = subprocess.run([*CLI, "sandbox", "--workspace", str(self.repo()), "--worktree", "try", "--", "sh", "-c",
                               script], capture_output=True, text=True, check=False)
        self.assertEqual(done.stdout.split(), ["agent/try"], done.stderr)


class TestUpgrade(Home):
    def setUp(self):
        super().setUp()
        self.tools = self.root / "tools"
        self.tools.mkdir()
        self.tool("pacman", 'echo "pacman $*" >> $LOG; [ "$1" = -T ] && { shift; for p; do [ -e $PKGS/$p ] || echo $p; done; exit 127; }\n'
                            '[ "$1" = -S ] && { while [ "$1" != -- ]; do shift; done; shift; for p; do touch $PKGS/$p; done; }; exit 0')
        self.tool("sudo", 'exec "$@"')
        self.tool("omarchy-snapshot", 'echo snapshot >> $LOG; exit ${SNAP:-0}')
        self.tool("systemctl", 'case "$*" in *is-enabled*) [ -e $PKGS/unit ];; *" enable "*) [ -z "$BADUNIT" ] && touch $PKGS/unit;; '
                               '*" disable "*) rm -f $PKGS/unit;; esac')
        (self.root / "pkgs").mkdir()
        os.environ.update(PATH=f"{self.tools}:/usr/bin:/bin", LOG=str(self.root / "log"), PKGS=str(self.root / "pkgs"))
        (self.home / "dots").mkdir()
        self.hypr = self.home / "dots/hyprland.lua"
        self.hypr.write_text("-- mine")
        (self.home / ".config/hypr").mkdir(parents=True)
        (self.home / ".config/hypr/hyprland.lua").symlink_to(self.hypr)
        (self.home / ".local/bin").mkdir(parents=True)
        (self.home / ".local/bin/aletheion-worker-radar").write_text("old copy")
        patch = mock.patch.object(upgrade.os, "geteuid", return_value=1000)
        patch.start()
        self.addCleanup(patch.stop)

    def tool(self, name, body):
        (self.tools / name).write_text("#!/bin/sh\n" + body + "\n")
        (self.tools / name).chmod(0o755)

    def tree(self):
        out = {}
        for path in sorted(self.home.rglob("*")):
            rel = str(path.relative_to(self.home))
            if rel.startswith(".local/state") or (path.is_dir() and not path.is_symlink()):
                continue
            out[rel] = os.readlink(path) if path.is_symlink() else path.read_bytes()
        return out

    def run_cli(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            try:
                code = upgrade.main(list(argv))
            except core.AletheionError as exc:
                code, _ = exc.code, err.write(str(exc))
        return code, out.getvalue() + err.getvalue()

    def test_apply_is_idempotent_and_rollback_restores_every_byte(self):
        before = self.tree()
        self.assertEqual(self.run_cli("plan")[0], 0)
        self.assertEqual(self.tree(), before)
        code, text = self.run_cli("apply", "--yes")
        self.assertEqual(code, 0, text)
        log = (self.root / "log").read_text()
        self.assertLess(log.index("snapshot"), log.index("pacman -S"))
        self.assertEqual(self.hypr.read_text(), '-- mine\nrequire("hypr.aletheion")\n')
        self.assertIn("up to date", self.run_cli("plan")[1])
        code, text = self.run_cli("rollback")
        self.assertEqual((code, self.tree()), (0, before), text)

    def test_failure_undoes_files(self):
        before = self.tree()
        with mock.patch.dict(os.environ, BADUNIT="1"):
            self.assertEqual(self.run_cli("apply", "--yes")[0], 1)
        self.assertEqual(self.tree(), before)

    def test_failed_snapshot_changes_nothing(self):
        before = self.tree()
        with mock.patch.dict(os.environ, SNAP="1"):
            self.assertEqual(self.run_cli("apply", "--yes")[0], 1)
        self.assertEqual(self.tree(), before)
        self.assertNotIn("pacman -S", (self.root / "log").read_text())

    def test_rollback_keeps_later_edits(self):
        self.run_cli("apply", "--yes")
        mine = self.home / ".config/hypr/aletheion.lua"
        mine.write_text("-- edited")
        self.assertIn("kept", self.run_cli("rollback")[1])
        self.assertEqual(mine.read_text(), "-- edited")

    def test_needs_consent_without_a_terminal(self):
        with mock.patch.object(sys, "stdin", io.StringIO()):
            self.assertEqual(self.run_cli("apply")[0], 2)
        self.assertFalse((self.home / ".local/bin/aletheion").is_symlink())

    def test_profiles_are_sound(self):
        profiles = upgrade.load_profiles()
        for name, profile in profiles.items():
            for src in [*profile.get("links", {}), *profile.get("copies", {}), *profile.get("skills", [])]:
                self.assertTrue((REPO / src).exists(), f"{name}: {src}")
        bad = json.dumps({"profiles": {"x": {"packages": ["nvidia-open-dkms"]}}})
        with mock.patch.object(Path, "read_text", return_value=bad), self.assertRaises(core.AletheionError):
            upgrade.load_profiles()

    def test_a_profile_for_other_hardware_is_refused(self):
        with mock.patch.dict(upgrade.REQUIREMENTS, {"nvidia": (lambda: False, "an NVIDIA GPU")}):
            self.assertEqual(self.run_cli("plan", "--profile", "cuda")[0], 2)


if __name__ == "__main__":
    unittest.main()
