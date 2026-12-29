"""An experiment ledger: what ran, on which code and machine, and what it measured.

`run` records the git commit and any uncommitted diff, the lock files, the hardware, the
command, its log and its metrics. Records are hash-chained and
checked by `verify`. A program reports metrics by appending JSON objects to the file in
$ALETHEION_METRICS, or by printing lines such as `metric: loss=0.25`.

The chain shows that a record was edited, removed or reordered. It can't show that the
newest records were cut off, or that someone rebuilt the whole file; to guard against
that, keep the last hash somewhere else.
"""

import argparse
import itertools
import json
import math
import os
import platform
import random
import re
import signal
import statistics
import subprocess
import sys
import time
from pathlib import Path

from . import core, gpu

LOCK_FILES = ("uv.lock", "pylock.toml", "poetry.lock", "requirements.txt", "conda-lock.yml", "pyproject.toml",
              "Cargo.lock", "package-lock.json", "flake.lock", "lake-manifest.json", "lean-toolchain", "Manifest.toml")
METRIC_LINE = re.compile(r"^metric:\s*([A-Za-z_][\w./@-]*)\s*=\s*(\S+)\s*$")
GENESIS = "0" * 64
EXACT_LIMIT = 200_000
RESAMPLES = 100_000


def lab_dir():
    override = os.environ.get("ALETHEION_LAB_DIR")
    return Path(override) if override else core.data_dir() / "lab"


def ledger_path():
    return lab_dir() / "ledger.jsonl"


def git_state(cwd, run_dir):
    def git(*args, raw=False):
        return core.capture(["git", "-C", str(cwd), *args], timeout=60, raw=raw)

    code, commit = git("rev-parse", "HEAD")
    if code != 0:
        return None
    _, branch = git("rev-parse", "--abbrev-ref", "HEAD")
    # Fixed options, so a user's diff settings can't change the recorded patch.
    diff_code, diff = git("-c", "core.quotepath=off", "diff", "HEAD", "--binary", "--no-ext-diff", "--no-textconv", "--no-color",
                          raw=True)
    _, untracked = git("ls-files", "--others", "--exclude-standard", "--full-name", ":/")
    state = {"commit": commit.strip(), "branch": branch.strip(), "dirty": bool(diff or untracked.strip()),
             "untracked": untracked.splitlines()[:200]}
    if diff_code != 0:
        raise core.AletheionError("git diff failed, so this run could not be tied to its code")
    if diff:
        core.atomic_write(run_dir / "uncommitted.patch", diff, 0o600)
        state["patch_sha256"] = core.sha256_file(run_dir / "uncommitted.patch")
    return state


def host_state():
    cpu = ""
    try:
        for line in Path("/proc/cpuinfo").read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("model name"):
                cpu = line.partition(":")[2].strip()
                break
    except OSError:
        pass
    return {"kernel": platform.release(), "cpu": cpu, "cpus": os.cpu_count(), "python": platform.python_version(),
            "gpus": [{k: g[k] for k in ("name", "driver_version", "memory_total")} for g in gpu.query()]}


def lock_hashes(cwd):
    return {name: core.sha256_file(cwd / name) for name in LOCK_FILES if (cwd / name).is_file()}


def parse_params(items):
    params = {}
    for item in items:
        key, sep, value = item.partition("=")
        if not sep or not key:
            raise core.AletheionError(f"--param needs key=value, got {item!r}", 2)
        params[key] = value
    return params


def collect_metrics(metrics_file, log_file):
    """Last value of each metric. A value that isn't a finite number is reported, not dropped."""
    metrics, rejected = {}, []

    def take(key, value):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
            rejected.append(str(key)[:80])
        else:
            metrics[str(key)] = value

    with open(log_file, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if match := METRIC_LINE.match(line):
                try:
                    take(match[1], float(match[2]))
                except ValueError:
                    rejected.append(match[1])
    if metrics_file.is_file():
        with open(metrics_file, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                if not line.strip():
                    continue
                try:
                    row = json.loads(line)
                except ValueError:
                    rejected.append(line.strip()[:80])
                    continue
                for key, value in row.items() if isinstance(row, dict) else [(line.strip(), None)]:
                    take(key, value)
    return metrics, sorted(set(rejected))


def read_ledger():
    try:
        with open(ledger_path(), encoding="utf-8") as fh:
            return [json.loads(line) for line in fh if line.strip()]
    except FileNotFoundError:
        return []
    except ValueError as exc:
        raise core.AletheionError(f"{ledger_path()} is damaged ({exc}); run: aletheion lab verify") from exc


def append(record):
    """Seal a record to the one before it and add it to the ledger."""
    with core.file_lock(lab_dir() / "ledger.lock"):
        rows = read_ledger()
        record["prev"] = rows[-1]["hash"] if rows else GENESIS
        record["hash"] = core.sha256_bytes(core.canonical(record))
        with open(ledger_path(), "ab") as fh:
            fh.write(core.canonical(record) + b"\n")
            fh.flush()
            os.fsync(fh.fileno())
    return record


def new_run_dir(name):
    stamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    run_id = f"{stamp}-{name}-{os.urandom(3).hex()}"
    return run_id, core.private_dir(lab_dir() / "runs" / run_id)


def run_once(name, argv, params, artifacts, seed, quiet=False):
    if not re.fullmatch(r"[A-Za-z0-9][\w.@-]{0,63}", name):
        raise core.AletheionError("--name may use letters, digits and . _ - @, up to 64 characters", 2)
    cwd = Path.cwd()
    run_id, run_dir = new_run_dir(name)
    log_file, metrics_file = run_dir / "output.log", run_dir / "metrics.jsonl"
    record = {"schema": "aletheion-lab/v1", "id": run_id, "name": name, "argv": argv, "cwd": str(cwd),
              "params": params, "seed": seed, "git": git_state(cwd, run_dir), "locks": lock_hashes(cwd),
              "host": host_state(), "started_utc": core.utcnow()}
    env = {**os.environ, "ALETHEION_METRICS": str(metrics_file), "ALETHEION_RUN_ID": run_id,
           "ALETHEION_SEED": str(seed)}
    start = time.monotonic()
    try:
        with open(log_file, "wb") as log:
            proc = subprocess.Popen(argv, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            old = signal.signal(signal.SIGTERM, lambda *_: proc.terminate())
            try:
                while chunk := proc.stdout.read1(65536):
                    log.write(chunk)
                    if not quiet:
                        sys.stdout.buffer.write(chunk)
                        sys.stdout.buffer.flush()
                code = proc.wait()
            except KeyboardInterrupt:
                code = proc.wait()
            finally:
                signal.signal(signal.SIGTERM, old)
    except OSError as exc:
        raise core.AletheionError(f"could not run {argv[0]}: {exc.strerror}", 127) from exc
    record["duration_s"] = round(time.monotonic() - start, 3)
    record["exit_code"] = code
    record["metrics"], rejected = collect_metrics(metrics_file, log_file)
    if rejected:
        record["metrics_rejected"] = rejected
    record["log_sha256"] = core.sha256_file(log_file)
    record["artifacts"] = {}
    for item in artifacts:
        path = Path(item).resolve()
        record["artifacts"][str(path)] = core.sha256_file(path) if path.is_file() else None
        if record["artifacts"][str(path)] is None:
            print(f"[lab] artifact {path} was not produced", file=sys.stderr)
    return append(record)


def find(run_id):
    hits = [r for r in read_ledger() if r["id"] == run_id or r["id"].startswith(run_id)]
    if len(hits) != 1:
        raise core.AletheionError(f"no run {run_id}" if not hits else f"{run_id} matches {len(hits)} runs")
    return hits[0]


def verify():
    """Every problem found: broken chain, edited record, or changed log, patch or artifact."""
    problems, prev = [], GENESIS
    try:
        lines = ledger_path().read_text(encoding="utf-8").splitlines()
    except FileNotFoundError:
        return 0, []
    for number, line in enumerate(lines, 1):
        try:
            row = json.loads(line)
            sealed = row.pop("hash")
            digest = core.sha256_bytes(core.canonical(row))
        except (ValueError, KeyError, AttributeError, TypeError):
            problems.append(f"line {number}: not a ledger record")
            continue
        if digest != sealed:
            problems.append(f"{row.get('id')}: record was edited")
        if row.get("prev") != prev:
            problems.append(f"{row.get('id')}: chain broken; a record before it was removed, added or edited")
        prev = sealed
        run_dir = lab_dir() / "runs" / str(row.get("id"))
        files = [(run_dir / "output.log", row.get("log_sha256")),
                 (run_dir / "uncommitted.patch", (row.get("git") or {}).get("patch_sha256"))]
        files += [(Path(p), h) for p, h in row.get("artifacts", {}).items()]
        for path, expected in files:
            if expected is None:
                continue
            if not path.is_file():
                problems.append(f"{row.get('id')}: {path} is missing")
            elif core.sha256_file(path) != expected:
                problems.append(f"{row.get('id')}: {path} has changed")
    return len(lines), problems


def permutation_p(a, b, seed=0):
    """Two-sided permutation test on the difference of means: (p, method).

    Exact when the number of splits is small enough to list, otherwise seeded Monte Carlo
    with the +1 correction, so it never returns 0.
    """
    pool, n = a + b, len(a)
    total, size = math.fsum(pool), len(pool)

    def gap(chosen):
        return abs(chosen / n - (total - chosen) / (size - n))

    observed = gap(math.fsum(a))
    # Equal splits must count as equal despite rounding.
    threshold = observed - 1e-12 * max(1.0, abs(observed), max(abs(x) for x in pool))
    splits = math.comb(size, n)
    if splits <= EXACT_LIMIT:
        hits = sum(gap(math.fsum(c)) >= threshold for c in itertools.combinations(pool, n))
        return hits / splits, f"exact, {splits} splits"
    rng = random.Random(seed)
    hits = sum(gap(math.fsum(rng.sample(pool, n))) >= threshold for _ in range(RESAMPLES))
    return (hits + 1) / (RESAMPLES + 1), f"Monte Carlo, {RESAMPLES} resamples"


def compare(name_a, name_b, metric):
    rows = read_ledger()

    def values(name):
        runs = [r for r in rows if r["name"] == name]
        good = [r["metrics"][metric] for r in runs if r["exit_code"] == 0 and metric in r["metrics"]]
        if not good:
            raise core.AletheionError(f"no successful run named {name} reported {metric}")
        # Failed runs are counted: leaving them out silently would flatter a configuration.
        return good, len(runs) - len(good)

    (a, lost_a), (b, lost_b) = values(name_a), values(name_b)

    def side(name, vals, lost):
        return {"name": name, "n": len(vals), "excluded_runs": lost, "mean": statistics.fmean(vals),
                "stdev": statistics.stdev(vals) if len(vals) > 1 else None}

    out = {"metric": metric, "a": side(name_a, a, lost_a), "b": side(name_b, b, lost_b)}
    out["difference"] = out["b"]["mean"] - out["a"]["mean"]
    out["relative"] = out["difference"] / abs(out["a"]["mean"]) if out["a"]["mean"] else None
    smallest = 2 / math.comb(len(a) + len(b), len(a))
    if min(len(a), len(b)) < 2:
        out["p_value"], out["method"] = None, "needs at least two runs of each"
    else:
        out["p_value"], out["method"] = permutation_p(a, b)
        if len(a) == len(b) and smallest > 0.05:
            out["warning"] = f"with this few runs p can't go below {smallest:.3g}; use --repeat 4 or more"
    return out


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion lab", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="action", required=True)
    p = sub.add_parser("run", help="run a command and record it")
    p.add_argument("--name", required=True, help="configuration name; repeats share it")
    p.add_argument("--param", action="append", default=[], metavar="K=V")
    p.add_argument("--artifact", action="append", default=[], metavar="PATH", help="output file to hash")
    p.add_argument("--seed", type=int, default=0, help="first value of $ALETHEION_SEED")
    p.add_argument("--repeat", type=int, default=1, help="run N times with consecutive seeds")
    p.add_argument("command", nargs=argparse.REMAINDER)
    p = sub.add_parser("list", help="recent runs")
    p.add_argument("--name")
    p.add_argument("--limit", type=int, default=20)
    p.add_argument("--json", action="store_true")
    sub.add_parser("show", help="one run as JSON").add_argument("id")
    p = sub.add_parser("compare", help="does configuration B differ from A?")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("--metric", required=True)
    p.add_argument("--json", action="store_true")
    sub.add_parser("verify", help="check the ledger, logs and artifacts")
    args = parser.parse_args(argv)

    if args.action == "run":
        command = core.strip_separator(args.command)
        if not command or args.repeat < 1:
            raise core.AletheionError("lab run needs a command after -- and --repeat of at least 1", 2)
        params, worst = parse_params(args.param), 0
        for seed in range(args.seed, args.seed + args.repeat):
            record = run_once(args.name, command, params, args.artifact, seed)
            shown = " ".join(f"{k}={v:.6g}" for k, v in record["metrics"].items())
            print(f"[lab] {record['id']} exit={record['exit_code']} {record['duration_s']}s {shown}", file=sys.stderr)
            if record.get("metrics_rejected"):
                print(f"[lab] not finite numbers, so not recorded: {', '.join(record['metrics_rejected'])}",
                      file=sys.stderr)
            code = record["exit_code"]
            worst = worst or (128 - code if code < 0 else code)
        return worst
    if args.action == "list":
        rows = [r for r in read_ledger() if not args.name or r["name"] == args.name][::-1][:args.limit]
        if args.json:
            core.print_json(rows)
        else:
            for r in rows:
                shown = " ".join(f"{k}={v:.6g}" for k, v in r["metrics"].items())
                dirty = "*" if (r["git"] or {}).get("dirty") else ""
                commit = (r["git"] or {}).get("commit", "-")[:8]
                print(f"{r['id']:<44} exit={r['exit_code']:<3} {commit}{dirty:<1} seed={r['seed']} {shown}")
    elif args.action == "show":
        core.print_json(find(args.id))
    elif args.action == "compare":
        out = compare(args.a, args.b, args.metric)
        if args.json:
            core.print_json(out)
        else:
            for side in (out["a"], out["b"]):
                spread = f" ± {side['stdev']:.3g}" if side["stdev"] is not None else ""
                lost = f", {side['excluded_runs']} failed or without the metric" if side["excluded_runs"] else ""
                print(f"{side['name']:<28} {side['mean']:.6g}{spread}  (n={side['n']}{lost})")
            rel = f" ({out['relative']:+.2%})" if out["relative"] is not None else ""
            p_text = "-" if out["p_value"] is None else f"{out['p_value']:.4g}"
            print(f"difference {out['difference']:+.6g}{rel}  p={p_text}  [{out['method']}]")
            if "warning" in out:
                print(f"note: {out['warning']}")
    elif args.action == "verify":
        count, problems = verify()
        for problem in problems:
            print(problem)
        print(f"{count} runs, {len(problems)} problems")
        return 1 if problems else 0
    return 0
