"""Run an agent or command where it can write its workspace and little else.

bubblewrap gives it a home of its own (kept between runs, shared by sandboxes only),
the toolchains read-only, and the workspace. Your SSH keys, browser profiles, agent
logins, other repositories, the session bus and the GPU stay outside unless asked for.
An agent signs in once inside; its settings can't reach the ones you use outside, where
a planted hook or MCP server would run unsandboxed.
"""

import argparse
import os
import shlex
import shutil
import sys
from pathlib import Path

from . import core, gpu

# Agents the sandbox can start, with the keys each reads from the environment.
HARNESSES = {
    "claude": ["ANTHROPIC_API_KEY", "CLAUDE_CODE_OAUTH_TOKEN"],
    "codex": ["OPENAI_API_KEY"],
    "opencode": [],
    "pi": [],
    "qwen": [],
    "vibe": ["MISTRAL_API_KEY"],
    "agy": ["GEMINI_API_KEY"],
}
HOME_READ_ONLY = [".local/bin", ".local/share/mise", ".config/mise", ".local/share/uv", ".elan", ".cargo/bin",
                  ".rustup", ".gitconfig", ".config/git/config", ".config/git/ignore", ".agents/skills",
                  ".claude/skills", ".codex/skills"]
ENV_KEEP = ("TERM", "COLORTERM", "LANG", "LC_ALL", "TZ", "USER", "LOGNAME", "OMP_NUM_THREADS",
            "OPENBLAS_NUM_THREADS")
ETC_RUNTIME = ("/run/systemd/resolve", "/run/NetworkManager/resolv.conf")
NVIDIA_NODES = ("nvidiactl", "nvidia-uvm", "nvidia-uvm-tools", "nvidia-modeset", "nvidia-caps")


def _git(workspace, *args):
    code, out = core.capture(["git", "-C", str(workspace), "rev-parse", "--path-format=absolute", *args])
    return Path(out.strip()) if code == 0 and out.strip() else None


def git_binds(workspace):
    """Mounts that let the sandbox commit but not plant code git would run outside it.

    Hooks and config (core.fsmonitor, core.hooksPath, filters) execute commands, so they
    are read-only. The git directory is its own mount so it can't be renamed away and
    replaced by a copy with different ones.
    """
    top = _git(workspace, "--show-toplevel")
    common = _git(workspace, "--git-common-dir")
    if top is None or common is None:
        return []
    if top != workspace:
        raise core.AletheionError(f"run the sandbox from the repository root {top}, not a folder inside it", 2)
    binds = [("--bind", common)]
    hooks = common / "hooks"
    hooks.mkdir(exist_ok=True)
    binds.append(("--ro-bind", hooks))
    for name in ("config", "config.worktree"):
        if (common / name).exists():
            binds.append(("--ro-bind", common / name))
    # These files say where git looks for its config; repointing one would undo the above.
    for admin in sorted((common / "worktrees").glob("*")):
        for name in ("commondir", "gitdir", "config.worktree"):
            if (admin / name).exists():
                binds.append(("--ro-bind", admin / name))
    if (workspace / ".git").is_file():
        binds.append(("--ro-bind", workspace / ".git"))
    return binds


def add_worktree(repo, name):
    """A new branch agent/<name> checked out under the state directory."""
    if not name.replace("-", "").replace("_", "").replace(".", "").isalnum() or name.startswith((".", "-")):
        raise core.AletheionError(f"invalid worktree name {name!r}", 2)
    top = _git(repo, "--show-toplevel")
    if top is None:
        raise core.AletheionError(f"{repo} is not a git repository", 2)
    tag = core.sha256_bytes(os.fsencode(top))[:8]
    path = core.state_dir() / "worktrees" / f"{top.name}-{tag}" / name
    if path.exists():
        return path
    core.private_dir(path.parent)
    code, _ = core.capture(["git", "-C", str(top), "worktree", "add", "-b", f"agent/{name}", str(path)], timeout=300)
    if code != 0:
        raise core.AletheionError(f"git worktree add failed; does branch agent/{name} already exist?")
    return path


def check_workspace(path):
    workspace = Path(path).resolve()
    if not workspace.is_dir():
        raise core.AletheionError(f"workspace {workspace} is not a directory", 2)
    home = core.home().resolve()
    if workspace == home or workspace in home.parents:
        raise core.AletheionError(f"refusing to expose {workspace}: it contains your whole home directory", 2)
    if workspace in {Path(p) for p in ("/usr", "/etc", "/var", "/boot", "/dev", "/proc", "/sys", "/run")}:
        raise core.AletheionError(f"refusing to use {workspace} as a workspace", 2)
    return workspace


def _tty_needs_new_session():
    """Without this sysctl off, a sandboxed program could type into the parent terminal."""
    try:
        return Path("/proc/sys/dev/tty/legacy_tiocsti").read_text(encoding="ascii").strip() != "0"
    except OSError:
        return True


def build(workspace, command, *, harness=None, network=True, use_gpu=False, ro=(), rw=(), env_names=()):
    """(argv, environment). Values travel in the environment because argv is world-readable."""
    home = core.home().resolve()
    args = ["bwrap", "--die-with-parent", "--unshare-user", "--unshare-pid", "--unshare-ipc", "--unshare-uts",
            "--unshare-cgroup-try", "--hostname", "aletheion-sandbox"]
    # systemd-run needs these to reach the user manager; the sandbox must not.
    for name in ("XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS"):
        args += ["--unsetenv", name]
    if _tty_needs_new_session():
        args.append("--new-session")
    if not network:
        args.append("--unshare-net")
    args += ["--ro-bind", "/usr", "/usr", "--ro-bind", "/etc", "/etc"]
    for name in ("bin", "sbin", "lib", "lib64"):
        path = Path("/") / name
        if path.is_symlink():
            args += ["--symlink", os.readlink(path), str(path)]
        elif path.is_dir():
            args += ["--ro-bind", str(path), str(path)]
    args += ["--ro-bind-try", "/opt", "/opt", "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp",
             "--tmpfs", "/run", "--tmpfs", "/var", "--dir", "/var/tmp"]
    if network:
        # /etc/resolv.conf is usually a link into /run.
        for path in ETC_RUNTIME:
            args += ["--ro-bind-try", path, path]
    args += ["--bind", str(core.private_dir(core.state_dir() / "sandbox-home")), str(home)]
    for rel in HOME_READ_ONLY:
        if (home / rel).exists():
            args += ["--ro-bind", str((home / rel).resolve()), str(home / rel)]
    # ~/.local/bin/aletheion and the skill are links into this checkout.
    if core.REPO != workspace and core.REPO not in workspace.parents and Path("/usr") not in core.REPO.parents:
        args += ["--ro-bind", str(core.REPO), str(core.REPO)]

    env = {name: os.environ[name] for name in ENV_KEEP if name in os.environ}
    env.update({"HOME": str(home), "SHELL": "/bin/bash", "TMPDIR": "/tmp", "ALETHEION_SANDBOX": "1",
                "PATH": f"{home}/.local/bin:{home}/.local/share/mise/shims:{home}/.elan/bin:{home}/.cargo/bin:"
                        "/usr/local/bin:/usr/bin:/bin"})
    wanted = list(env_names)
    if harness is not None:
        wanted += HARNESSES[harness]
    for name in wanted:
        if name in os.environ:
            env[name] = os.environ[name]

    if use_gpu:
        nodes = [Path("/dev") / n for n in NVIDIA_NODES] + sorted(Path("/dev").glob("nvidia[0-9]*"))
        for node in nodes:
            args += ["--dev-bind-try", str(node), str(node)]
        args += ["--ro-bind-try", "/sys", "/sys"]
    for path in ro:
        path = Path(path).resolve(strict=True)
        if path == home or path in home.parents:
            raise core.AletheionError(f"refusing to expose {path}: it contains your whole home directory", 2)
        args += ["--ro-bind", str(path), str(path)]
    for path in rw:
        path = check_workspace(path)
        args += ["--bind", str(path), str(path)]
    args += ["--bind", str(workspace), str(workspace)]
    for flag, path in git_binds(workspace):
        args += [flag, str(path), str(path)]
    return args + ["--chdir", str(workspace), "--", *command], env


def slice_prefix():
    """Put the sandbox in the agents' memory slice when a user systemd is running."""
    if not shutil.which("systemd-run") or core.capture(["systemctl", "--user", "show-environment"], 3)[0] != 0:
        return []
    return ["systemd-run", "--user", "--scope", "--quiet", "--collect", "--slice=app-aletheion.slice", "--"]


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion sandbox", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--workspace", default=".", help="folder the command may write (default: here)")
    parser.add_argument("--worktree", metavar="NAME", help="work on a new branch agent/NAME in its own checkout")
    parser.add_argument("--harness", choices=sorted(HARNESSES), help="start this agent, and pass its API key if one is set")
    parser.add_argument("--no-net", action="store_true", help="no network at all, not even localhost")
    parser.add_argument("--gpu", action="store_true", help="expose the NVIDIA GPU, under the exclusive lease")
    parser.add_argument("--ro", action="append", default=[], metavar="PATH", help="extra read-only path")
    parser.add_argument("--rw", action="append", default=[], metavar="PATH", help="extra writable path")
    parser.add_argument("--env", action="append", default=[], metavar="NAME", help="pass this variable through")
    parser.add_argument("--dry-run", action="store_true", help="print the command instead of running it")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args(argv)
    command = core.strip_separator(args.command)
    if not command:
        command = [args.harness] if args.harness else ["/bin/bash"]
    if not shutil.which("bwrap"):
        raise core.AletheionError("bubblewrap is missing; run: aletheion upgrade apply --profile agents", 126)
    for path in args.ro:
        if not Path(path).exists():
            raise core.AletheionError(f"--ro path {path} does not exist", 2)
    source = check_workspace(args.workspace)
    if args.worktree and args.dry_run:
        raise core.AletheionError("--worktree creates a checkout, so it can't be combined with --dry-run", 2)
    workspace = add_worktree(source, args.worktree) if args.worktree else source
    if args.worktree:
        print(f"[aletheion] worktree {workspace} on branch agent/{args.worktree}", file=sys.stderr)
    cmd, env = build(workspace, command, harness=args.harness, network=not args.no_net, use_gpu=args.gpu,
                ro=args.ro, rw=args.rw, env_names=args.env)
    if args.dry_run:
        print(shlex.join(cmd))
        return 0
    cmd = slice_prefix() + cmd
    if args.gpu:
        lease = gpu.Lease("eval", "sandbox").acquire()
        for fd in lease.fds:
            os.set_inheritable(fd, True)
    for name in ("XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS"):
        if name in os.environ:
            env[name] = os.environ[name]
    os.execvpe(shutil.which(cmd[0]), cmd, env)
