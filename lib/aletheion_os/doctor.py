"""Check that this machine can do what the other commands promise, and say how to fix what can't."""

import argparse
import os
import shutil
from pathlib import Path

from . import core, gpu, infer, jobs, upgrade


def meminfo():
    out = {}
    try:
        for line in Path("/proc/meminfo").read_text(encoding="ascii").splitlines():
            key, _, value = line.partition(":")
            out[key] = int(value.split()[0]) // 1024
    except (OSError, ValueError, IndexError):
        pass
    return out


def status():
    """What an agent should know before it starts work."""
    mem, disk = meminfo(), shutil.disk_usage(core.home())
    _, version = core.capture(["pacman", "-Q", "omarchy"])
    load = os.getloadavg()
    return {"omarchy": version.partition(" ")[2].strip() or None, "kernel": os.uname().release,
            "cpus": os.cpu_count(), "load": [round(x, 2) for x in load],
            "memory_mib": {"total": mem.get("MemTotal"), "available": mem.get("MemAvailable"),
                           "swap_free": mem.get("SwapFree")},
            "disk_free_gib": disk.free >> 30, "gpus": gpu.query(), "gpu_lease": gpu.lease_status(),
            "jobs": {**counts(), "worker_running": jobs.worker_running()}, "models": infer.endpoints(),
            "sandboxed": os.environ.get("ALETHEION_SANDBOX") == "1"}


def counts():
    found = jobs.counts()
    return {"queued": found.get("queued", 0), "running": found.get("running", 0)}


def _bwrap():
    if not shutil.which("bwrap"):
        return "fail", "bubblewrap is not installed", "aletheion upgrade apply --profile agents"
    code, _ = core.capture(["bwrap", "--unshare-user", "--unshare-pid", "--ro-bind", "/", "/", "true"])
    if code != 0:
        return "fail", "bubblewrap can't create a sandbox", "check: sysctl user.max_user_namespaces"
    return "ok", "sandboxes work", ""


def _gpu():
    if not upgrade.has_nvidia():
        return "ok", "no NVIDIA GPU; CPU and other GPUs only", ""
    rows = gpu.query()
    if not rows:
        return "fail", "the NVIDIA driver isn't answering", "reboot if it was just updated, then: nvidia-smi"
    row = rows[0]
    return "ok", f"{row['name']}, {row['memory_free']} of {row['memory_total']} MiB free, driver {row['driver_version']}", ""


def _containers():
    if not upgrade.has_nvidia():
        return None
    if any(p.exists() for p in (Path("/etc/cdi/nvidia.yaml"), Path("/var/run/cdi/nvidia.yaml"))):
        return "ok", "containers can use the GPU", ""
    return "warn", "containers can't use the GPU, so `omarchy models` can't either", \
        "aletheion upgrade apply --profile inference"


def _snapshots():
    if not shutil.which("omarchy-snapshot"):
        return "warn", "omarchy-snapshot is missing, so package upgrades can't be rolled back", "is this Omarchy?"
    if not shutil.which("snapper"):
        return "warn", "snapper is missing, so snapshots can't be taken", "omarchy pkg add snapper"
    return "ok", "snapshots available", ""


def _worker():
    if jobs.worker_running():
        return "ok", "job worker running", ""
    return "warn", "no job worker, so submitted jobs will wait", "systemctl --user enable --now aletheion-jobs"


def _links():
    broken = [d for d in (core.home() / ".local/bin").glob("aletheion*") if d.is_symlink() and not d.exists()]
    if broken:
        return "fail", f"{broken[0]} points at a checkout that moved", "run aletheion upgrade apply from the new checkout"
    if not shutil.which("aletheion"):
        return "warn", "aletheion is not on PATH", f"{core.REPO}/bin/aletheion upgrade apply"
    return "ok", "command installed", ""


def _upgrades():
    names = upgrade.choose([], upgrade.load_profiles())
    try:
        steps = upgrade.build_plan(names)
    except core.AletheionError as exc:
        return "warn", str(exc), ""
    if steps:
        return "warn", f"{len(steps)} upgrade steps waiting", "aletheion upgrade plan"
    return "ok", "upgrades applied", ""


def _memory():
    total = meminfo().get("MemTotal", 0)
    free = shutil.disk_usage(core.home()).free >> 30
    if free < 20:
        return "warn", f"only {free} GiB of disk free", "omarchy models list; du -xh ~ | sort -h | tail"
    return "ok", f"{total // 1024} GiB RAM, {free} GiB disk free", ""


def _models():
    active = [m for m in infer.endpoints() if m["state"] == "active"]
    if active:
        return "ok", f"local model at {active[0]['endpoint']}", ""
    return "info", "no local model running", "omarchy models list"


CHECKS = (("command", _links), ("upgrades", _upgrades), ("snapshots", _snapshots), ("sandbox", _bwrap), ("gpu", _gpu),
          ("gpu containers", _containers), ("job worker", _worker), ("local model", _models), ("resources", _memory))


def examine():
    rows = []
    for name, check in CHECKS:
        result = check()
        if result:
            rows.append(dict(zip(("check", "state", "detail", "fix"), (name, *result))))
    return rows


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion doctor", description=__doc__)
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--problems", action="store_true", help="print only what is broken")
    args = parser.parse_args(argv)
    rows = examine()
    failed = any(r["state"] == "fail" for r in rows)
    if args.problems:
        rows = [r for r in rows if r["state"] == "fail"]
    if args.json:
        core.print_json(rows)
    else:
        for row in rows:
            print(f"{row['state']:<5} {row['check']:<15} {row['detail']}" + (f"\n{'':<21} -> {row['fix']}" if row["fix"] else ""))
    return 1 if failed else 0


def main_status(argv):
    parser = argparse.ArgumentParser(prog="aletheion status", description="This machine's state right now, as JSON.")
    parser.parse_args(argv)
    core.print_json(status())
    return 0
