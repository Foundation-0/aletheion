"""A durable queue so many agents can share one GPU without fighting over it.

`submit` returns at once; one worker per user (the aletheion-jobs service) runs GPU
jobs one at a time under the exclusive lease, and CPU jobs beside them.
"""

import argparse
import fcntl
import json
import os
import shlex
import signal
import sqlite3
import subprocess
import sys
import time
from pathlib import Path

from . import core, gpu

SCHEMA = """
CREATE TABLE IF NOT EXISTS jobs (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL, argv TEXT NOT NULL, cwd TEXT NOT NULL, env TEXT NOT NULL,
  gpu INTEGER NOT NULL, mode TEXT NOT NULL, min_free_mib INTEGER NOT NULL,
  priority INTEGER NOT NULL, timeout_s INTEGER NOT NULL,
  state TEXT NOT NULL, reason TEXT NOT NULL DEFAULT '',
  submitted_utc TEXT NOT NULL, started_utc TEXT, finished_utc TEXT,
  pid INTEGER, exit_code INTEGER, cancel INTEGER NOT NULL DEFAULT 0
)"""
FINAL = ("succeeded", "failed", "cancelled", "timeout", "lost")
COLUMNS = ("name", "argv", "cwd", "env", "gpu", "mode", "min_free_mib", "priority", "timeout_s")
KILL_GRACE_S = 10
VRAM_RETRY_S = 5
# The service has a bare environment; these make a job find the same tools as its submitter.
ENV_DEFAULT = ("PATH", "VIRTUAL_ENV", "CONDA_PREFIX", "LANG")


def jobs_dir():
    return core.private_dir(core.state_dir() / "jobs")


def connect():
    conn = sqlite3.connect(jobs_dir() / "queue.db", timeout=30, isolation_level=None)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA journal_mode=WAL")
    conn.execute(SCHEMA)
    return conn


def log_path(job_id):
    return jobs_dir() / f"{job_id}.log"


def as_dict(row):
    job = dict(row)
    job["argv"] = json.loads(job["argv"])
    # Values may be keys or tokens, so only the names are ever shown.
    job["env"] = sorted(json.loads(job["env"]))
    job["gpu"], job["cancel"] = bool(job["gpu"]), bool(job["cancel"])
    job["log"] = str(log_path(job["id"]))
    return job


def submit(argv, *, name="", cwd=None, use_gpu=False, mode="eval", min_free_mib=0, priority=0,
           timeout_s=0, env=None):
    if not argv or not all(isinstance(a, str) and "\0" not in a for a in argv):
        raise core.AletheionError("a job needs a command", 2)
    cwd = Path(cwd or os.getcwd()).resolve()
    if not cwd.is_dir():
        raise core.AletheionError(f"working directory {cwd} does not exist", 2)
    if mode not in gpu.LEASE_MODES:
        raise core.AletheionError(f"unknown GPU mode {mode!r}", 2)
    if min_free_mib < 0 or timeout_s < 0:
        raise core.AletheionError("--min-free-mib and --timeout can't be negative", 2)
    saved = {k: os.environ[k] for k in ENV_DEFAULT if k in os.environ} | (env or {})
    values = (name or Path(argv[0]).name, json.dumps(argv), str(cwd), json.dumps(saved), int(use_gpu), mode,
              min_free_mib, priority, timeout_s)
    conn = connect()
    try:
        cur = conn.execute(f"INSERT INTO jobs ({','.join(COLUMNS)}, state, submitted_utc) "
                           f"VALUES ({','.join('?' * len(COLUMNS))}, 'queued', ?)", (*values, core.utcnow()))
        return cur.lastrowid
    finally:
        conn.close()


def get(job_id):
    conn = connect()
    try:
        row = conn.execute("SELECT * FROM jobs WHERE id = ?", (job_id,)).fetchone()
    finally:
        conn.close()
    if row is None:
        raise core.AletheionError(f"no job {job_id}")
    return as_dict(row)


def listing(state=None, limit=20):
    conn = connect()
    try:
        where, params = ("WHERE state = ?", [state]) if state else ("", [])
        rows = conn.execute(f"SELECT * FROM jobs {where} ORDER BY id DESC LIMIT ?", (*params, limit)).fetchall()
    finally:
        conn.close()
    return [as_dict(r) for r in rows]


def counts():
    conn = connect()
    try:
        return dict(conn.execute("SELECT state, COUNT(*) FROM jobs WHERE state IN ('queued','running') "
                                 "GROUP BY state").fetchall())
    finally:
        conn.close()


def cancel(job_id):
    """A queued job ends now; a running one is stopped by the worker within a second."""
    conn = connect()
    try:
        conn.execute("UPDATE jobs SET state='cancelled', finished_utc=?, env='{}' WHERE id=? AND state='queued'",
                     (core.utcnow(), job_id))
        conn.execute("UPDATE jobs SET cancel=1 WHERE id=? AND state='running'", (job_id,))
    finally:
        conn.close()
    return get(job_id)


def tail(job_id, lines=50, max_bytes=65536):
    get(job_id)
    try:
        with open(log_path(job_id), "rb") as fh:
            size = fh.seek(0, os.SEEK_END)
            fh.seek(max(0, size - max_bytes))
            text = fh.read().decode("utf-8", "replace")
    except FileNotFoundError:
        return ""
    return "\n".join(text.splitlines()[-lines:])


def worker_running():
    return bool(gpu.lock_holders(jobs_dir() / "worker.lock"))


class Worker:
    def __init__(self, cpu_slots):
        self.cpu_slots, self.running, self.stopping, self.gpu_retry = cpu_slots, {}, False, 0
        self.conn = connect()

    def finish(self, job_id, state, code=None, reason=""):
        # Saved variables may hold keys, so they don't outlive the job.
        self.conn.execute("UPDATE jobs SET state=?, exit_code=?, reason=?, finished_utc=?, env='{}' WHERE id=?",
                          (state, code, reason, core.utcnow(), job_id))
        print(f"[jobs] {job_id} {state}" + (f" exit={code}" if code is not None else "")
              + (f" ({reason})" if reason else ""), flush=True)

    def recover(self):
        """Jobs still marked running belong to a worker that died; this one holds the lock now."""
        for row in self.conn.execute("SELECT id FROM jobs WHERE state='running'").fetchall():
            self.finish(row["id"], "lost", reason="the worker stopped while this job was running")

    def note(self, job_id, reason):
        self.conn.execute("UPDATE jobs SET reason=? WHERE id=? AND reason IS NOT ?", (reason, job_id, reason))

    def start(self, row):
        lease = None
        if row["gpu"]:
            lease = gpu.Lease(row["mode"], f"job {row['id']} {row['name']}")
            if not lease.try_acquire():
                self.note(row["id"], "waiting for the GPU lease")
                return False
            if row["min_free_mib"]:
                free = [g["memory_free"] for g in gpu.query() if g["memory_free"] is not None]
                if not free or max(free) < row["min_free_mib"]:
                    lease.release()
                    self.gpu_retry = time.monotonic() + VRAM_RETRY_S
                    self.note(row["id"], f"waiting for {row['min_free_mib']} MiB of free VRAM"
                                         + (f" (now {max(free)})" if free else " (no GPU found)"))
                    return False
        env = {**os.environ, **json.loads(row["env"]), "ALETHEION_JOB_ID": str(row["id"])}
        if lease:
            env["MLOS_ACTIVE_GPU_LEASE_MODE"] = row["mode"]
        else:
            # A CPU job must not quietly take VRAM from the job that holds the lease.
            env["CUDA_VISIBLE_DEVICES"] = ""
        try:
            with open(log_path(row["id"]), "ab") as log:
                # The job inherits the lease, so it stays held if this worker is killed.
                proc = subprocess.Popen(json.loads(row["argv"]), cwd=row["cwd"], env=env, stdout=log, stderr=log,
                                        stdin=subprocess.DEVNULL, start_new_session=True,
                                        pass_fds=lease.fds if lease else ())
        except OSError as exc:
            if lease:
                lease.release()
            self.finish(row["id"], "failed", 127, f"could not start: {exc.strerror}")
            return True
        self.conn.execute("UPDATE jobs SET state='running', pid=?, started_utc=?, reason='' WHERE id=?",
                          (proc.pid, core.utcnow(), row["id"]))
        self.running[row["id"]] = {"proc": proc, "lease": lease, "since": time.monotonic(),
                                   "timeout": row["timeout_s"], "why": None, "killed_at": 0}
        print(f"[jobs] {row['id']} started pid={proc.pid} {row['name']}", flush=True)
        return True

    def signal(self, job, sig):
        try:
            os.killpg(job["proc"].pid, sig)
        except ProcessLookupError:
            pass

    def reap(self):
        for job_id, job in list(self.running.items()):
            now = time.monotonic()
            # Look without reaping: the pid, and so the process group, can't be reused yet.
            if os.waitid(os.P_PID, job["proc"].pid, os.WEXITED | os.WNOHANG | os.WNOWAIT) is None:
                if job["why"] is None:
                    if self.stopping or self.conn.execute("SELECT cancel FROM jobs WHERE id=?",
                                                          (job_id,)).fetchone()[0]:
                        job["why"] = "cancelled"
                    elif job["timeout"] and now - job["since"] > job["timeout"]:
                        job["why"] = "timeout"
                    if job["why"]:
                        job["killed_at"] = now
                        self.signal(job, signal.SIGTERM)
                elif now - job["killed_at"] > KILL_GRACE_S:
                    self.signal(job, signal.SIGKILL)
                continue
            # Children the job left behind would keep its VRAM.
            self.signal(job, signal.SIGKILL)
            code = job["proc"].wait()
            if job["lease"]:
                job["lease"].unlock()
            del self.running[job_id]
            reason = "the worker was stopped" if job["why"] and self.stopping else ""
            self.finish(job_id, job["why"] or ("succeeded" if code == 0 else "failed"), code, reason)

    def fill(self):
        gpu_busy = any(j["lease"] for j in self.running.values())
        cpu_used = sum(1 for j in self.running.values() if not j["lease"])
        for row in self.conn.execute("SELECT * FROM jobs WHERE state='queued' ORDER BY priority DESC, id").fetchall():
            if row["gpu"]:
                # Only the first GPU job may try, so small jobs can't starve a big one.
                if not gpu_busy and time.monotonic() >= self.gpu_retry:
                    gpu_busy = True
                    self.start(row)
            elif cpu_used < self.cpu_slots:
                cpu_used += 1
                self.start(row)

    def loop(self, until_idle=False, poll=0.5):
        self.recover()
        while True:
            self.reap()
            if self.stopping:
                if not self.running:
                    return
            else:
                self.fill()
                if until_idle and not self.running and not counts().get("queued"):
                    return
            time.sleep(poll)


def run_worker(cpu_slots, until_idle):
    fd = os.open(jobs_dir() / "worker.lock", os.O_RDWR | os.O_CREAT | os.O_CLOEXEC, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError as exc:
        raise core.AletheionError("another job worker is already running", 75) from exc
    worker = Worker(cpu_slots)

    def stop(_sig, _frame):
        worker.stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    try:
        worker.loop(until_idle=until_idle)
    finally:
        worker.conn.close()
        os.close(fd)
    return 0


def wait(job_id):
    while (job := get(job_id))["state"] not in FINAL:
        time.sleep(0.5)
    return job


def print_table(rows):
    print(f"{'ID':>5}  {'STATE':<10} {'GPU':<4} {'NAME':<24} DETAIL")
    for job in rows:
        detail = job["reason"] or shlex.join(job["argv"])
        print(f"{job['id']:>5}  {job['state']:<10} {'yes' if job['gpu'] else '-':<4} {job['name'][:24]:<24} {detail[:90]}")


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion job", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="action", required=True)
    p = sub.add_parser("submit", help="queue a command")
    p.add_argument("--name", default="")
    p.add_argument("--cwd", default=None)
    p.add_argument("--gpu", action="store_true", help="run under the exclusive GPU lease")
    p.add_argument("--mode", choices=gpu.LEASE_MODES, default="eval", help="lease mode, as ml-os names them")
    p.add_argument("--min-free-mib", type=int, default=0, help="wait for this much free VRAM")
    p.add_argument("--priority", type=int, default=0, help="higher runs first")
    p.add_argument("--timeout", type=int, default=0, metavar="S", help="stop the job after S seconds")
    p.add_argument("--env", action="append", default=[], metavar="NAME", help="save this variable's value for the job")
    p.add_argument("--wait", action="store_true", help="wait, print the log, and exit with the job's status")
    p.add_argument("command", nargs=argparse.REMAINDER)
    p = sub.add_parser("list", help="recent jobs")
    p.add_argument("--state", choices=("queued", "running", *FINAL))
    p.add_argument("--limit", type=int, default=20)
    p.add_argument("--json", action="store_true")
    for action, text in (("show", "one job as JSON"), ("cancel", "stop or unqueue a job")):
        sub.add_parser(action, help=text).add_argument("id", type=int)
    p = sub.add_parser("logs", help="the end of a job's output")
    p.add_argument("id", type=int)
    p.add_argument("-n", "--lines", type=int, default=50)
    p = sub.add_parser("worker", help="run queued jobs (the aletheion-jobs service does this)")
    p.add_argument("--cpu-slots", type=int, default=max(1, (os.cpu_count() or 2) // 4))
    p.add_argument("--until-idle", action="store_true", help="exit once the queue is empty")
    args = parser.parse_args(argv)

    if args.action == "submit":
        missing = [name for name in args.env if name not in os.environ]
        if missing:
            raise core.AletheionError(f"--env {missing[0]} is not set", 2)
        job_id = submit(core.strip_separator(args.command), name=args.name, cwd=args.cwd, use_gpu=args.gpu,
                        mode=args.mode, min_free_mib=args.min_free_mib, priority=args.priority,
                        timeout_s=args.timeout, env={name: os.environ[name] for name in args.env})
        if not worker_running():
            print("[aletheion] no worker is running: systemctl --user start aletheion-jobs", file=sys.stderr)
        if not args.wait:
            print(job_id)
            return 0
        job = wait(job_id)
        print(tail(job_id, 1000))
        code = job["exit_code"]
        return 1 if code is None or code < 0 or job["state"] not in ("succeeded", "failed") else code
    if args.action == "list":
        rows = listing(args.state, args.limit)
        core.print_json(rows) if args.json else print_table(rows)
    elif args.action == "show":
        core.print_json(get(args.id))
    elif args.action == "cancel":
        job = cancel(args.id)
        print(f"{job['id']} {'stopping' if job['state'] == 'running' else job['state']}")
    elif args.action == "logs":
        print(tail(args.id, args.lines))
    elif args.action == "worker":
        return run_worker(max(1, args.cpu_slots), args.until_idle)
    return 0
