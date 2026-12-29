"""GPU state and the exclusive lease shared with ml-os and the swarm's model loader.

Two lock files are already in use on these machines: ml-os `gpu-lease` takes one
under /run/mlos or /tmp, and the swarm's heavy-model loader takes one in ~/.cache.
Neither knows about the other, so a lease here holds both, always in the same order.
"""

import fcntl
import json
import os
import time
from pathlib import Path

from . import core

LEASE_MODES = ("infer", "train", "eval", "benchmark")


class LeaseBusy(core.AletheionError):
    def __init__(self, status):
        holders = ", ".join(str(h) for h in status["holders"]) or "unknown pid"
        super().__init__(f"GPU lease is held by {holders} ({status['lock_path']})", 75)
        self.status = status


def heavy_lock_path():
    return core.home() / ".cache" / "aletheia-locks" / "heavy_model_loader.lock"


def mlos_lock_path():
    """Same resolution order as ml-os `_default_lock_path` on Linux."""
    override = os.environ.get("MLOS_GPU_LEASE_LOCK")
    if override:
        return Path(override)
    run_dir = Path("/run/mlos")
    if run_dir.is_dir() and os.access(run_dir, os.W_OK):
        return run_dir / "gpu.lease.lock"
    return Path("/tmp/mlos-gpu.lease.lock")


def lock_paths():
    return [heavy_lock_path(), mlos_lock_path()]


def lock_holders(path, proc_root="/proc"):
    """PIDs holding a flock/POSIX lock on path, without touching the lock itself.

    /proc/locks prints the inode in decimal. Its device is the superblock's, which on
    Btrfs differs from st_dev, so the inode picks candidates and the holder's own open
    files decide.
    """
    try:
        target = os.stat(path)
        with open(f"{proc_root}/locks", encoding="ascii", errors="replace") as fh:
            lines = fh.readlines()
    except OSError:
        return []
    device = f"{os.major(target.st_dev):02x}:{os.minor(target.st_dev):02x}"
    pids = []
    for line in lines:
        fields = line.split()
        if len(fields) < 8 or fields[1] == "->":
            continue
        major_minor, _, inode = fields[5].rpartition(":")
        if inode != str(target.st_ino) or not fields[4].lstrip("-").isdigit():
            continue
        pid = int(fields[4])
        if major_minor == device or _has_open(proc_root, pid, target):
            pids.append(pid)
    return sorted(set(pids))


def _has_open(proc_root, pid, target):
    base = f"{proc_root}/{pid}/fd"
    try:
        entries = os.listdir(base)
    except OSError:
        return False
    for entry in entries:
        try:
            st = os.stat(f"{base}/{entry}")
        except OSError:
            continue
        if (st.st_dev, st.st_ino) == (target.st_dev, target.st_ino):
            return True
    return False


def lease_status():
    for path in lock_paths():
        holders = lock_holders(path)
        if holders:
            return {"held": True, "lock_path": str(path), "holders": holders, "holder": _read_meta(path)}
    return {"held": False, "lock_path": None, "holders": [], "holder": None}


def _meta_path(path):
    return path.with_name(path.name + ".meta.json")


def _read_meta(path):
    try:
        data = json.loads(_meta_path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return data if isinstance(data, dict) else None


class Lease:
    """Exclusive GPU lease. `fds` can be inherited so the lease outlives a dead parent."""

    def __init__(self, mode, label=""):
        if mode not in LEASE_MODES:
            raise core.AletheionError(f"unknown lease mode {mode!r}; use one of {', '.join(LEASE_MODES)}", 2)
        self.mode, self.label, self.fds = mode, label, []

    def try_acquire(self):
        for path in lock_paths():
            try:
                path.parent.mkdir(parents=True, exist_ok=True)
                fd = os.open(path, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC | os.O_NOFOLLOW, 0o600)
            except OSError as exc:
                self.release()
                raise core.AletheionError(f"cannot open GPU lock {path}: {exc.strerror}") from exc
            self.fds.append(fd)
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                self.release()
                return False
        # ml-os reads this file to report who holds the lease.
        meta = {"mode": self.mode, "holder_pid": os.getpid(), "acquired_utc": core.utcnow(),
                "label": self.label, "owner": "aletheion"}
        core.atomic_write(_meta_path(mlos_lock_path()), json.dumps(meta, sort_keys=True) + "\n", 0o600)
        return True

    def acquire(self, wait=False, poll=2):
        while not self.try_acquire():
            if not wait:
                raise LeaseBusy(lease_status())
            time.sleep(poll)
        return self

    def release(self):
        if len(self.fds) == len(lock_paths()):
            meta = _read_meta(mlos_lock_path())
            if meta and meta.get("holder_pid") == os.getpid():
                _meta_path(mlos_lock_path()).unlink(missing_ok=True)
        for fd in reversed(self.fds):
            os.close(fd)
        self.fds = []

    def unlock(self):
        """Drop the lease even if a leftover child still has the descriptors open."""
        for fd in self.fds:
            fcntl.flock(fd, fcntl.LOCK_UN)
        self.release()

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.release()


GPU_FIELDS = ("index", "name", "driver_version", "memory.total", "memory.used", "memory.free",
              "utilization.gpu", "temperature.gpu")


def query():
    """NVIDIA GPUs with memory in MiB; [] without a working driver. [N/A] becomes None."""
    code, out = core.capture(["nvidia-smi", "--query-gpu=" + ",".join(GPU_FIELDS),
                              "--format=csv,noheader,nounits"], timeout=5)
    if code != 0:
        return []
    gpus = []
    for line in out.splitlines():
        cols = [c.strip() for c in line.split(",")]
        if len(cols) != len(GPU_FIELDS):
            continue
        row = {}
        for field, value in zip(GPU_FIELDS, cols):
            key = field.replace(".", "_")
            if field in ("name", "driver_version"):
                row[key] = value
            else:
                row[key] = int(value) if value.isdigit() else None
        gpus.append(row)
    return gpus
