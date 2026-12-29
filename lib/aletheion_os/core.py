"""Paths, atomic writes, and subprocess helpers shared by every subcommand."""

import fcntl
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


class AletheionError(RuntimeError):
    """An expected failure: printed as one line, never as a traceback."""

    def __init__(self, message, code=1):
        super().__init__(message)
        self.code = code


def home():
    return Path(os.environ.get("HOME") or os.path.expanduser("~"))


def _xdg(var, *default):
    value = os.environ.get(var, "")
    # The XDG spec says a relative value is invalid and must be ignored.
    return Path(value) if value.startswith("/") else home().joinpath(*default)


def config_home():
    return _xdg("XDG_CONFIG_HOME", ".config")


def state_dir():
    return _xdg("XDG_STATE_HOME", ".local", "state") / "aletheion"


def data_dir():
    return _xdg("XDG_DATA_HOME", ".local", "share") / "aletheion"


def private_dir(path):
    path = Path(path)
    path.mkdir(parents=True, exist_ok=True, mode=0o700)
    return path


def utcnow():
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def canonical(obj):
    """Byte-stable JSON used for hashing. NaN/Infinity are not JSON, so they are refused."""
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False,
                      allow_nan=False).encode("utf-8", "surrogatepass")


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as fh:
        while chunk := fh.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def atomic_write(path, data, mode=0o644):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(data, str):
        data = data.encode("utf-8")
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
            os.fsync(fh.fileno())
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except FileNotFoundError:
            pass
        raise


@contextmanager
def file_lock(path):
    path = Path(path)
    private_dir(path.parent)
    fd = os.open(path, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        yield
    finally:
        os.close(fd)


def capture(cmd, timeout=10, cwd=None, env=None, raw=False):
    """(returncode, stdout), decoded unless raw. 127 means the program is missing, 124 that it timed out."""
    try:
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                              stdin=subprocess.DEVNULL, timeout=timeout, cwd=cwd, env=env, check=False)
    except subprocess.TimeoutExpired:
        return 124, b"" if raw else ""
    except OSError:
        return 127, b"" if raw else ""
    return proc.returncode, proc.stdout if raw else proc.stdout.decode("utf-8", "replace")


def print_json(obj):
    json.dump(obj, sys.stdout, indent=2, sort_keys=True, ensure_ascii=False)
    sys.stdout.write("\n")


def strip_separator(argv):
    return argv[1:] if argv and argv[0] == "--" else argv
