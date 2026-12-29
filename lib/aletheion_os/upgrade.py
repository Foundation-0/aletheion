"""Upgrade this running Omarchy system in place: no installer, boot drive or reboot.

`plan` shows what would change and changes nothing. `apply` takes an Omarchy snapshot
before installing packages, backs up every file it replaces, and undoes its own file
changes if a step fails. `rollback` undoes an upgrade later.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

from . import core

SKILL_DIRS = (".agents/skills", ".claude/skills", ".codex/skills", ".pi/agent/skills", ".gemini/config/skills",
              ".hermes/skills")
MCP_CLIENTS = ("claude", "codex")
# Omarchy ships its own kernel and matching NVIDIA module; replacing either breaks its updates.
FORBIDDEN = ("linux", "nvidia")
ALLOWED_NVIDIA = ("nvidia-container-toolkit",)


def load_profiles():
    data = json.loads((core.REPO / "upgrade/profiles.json").read_text(encoding="utf-8"))
    for name, profile in data["profiles"].items():
        for package in profile.get("packages", []):
            if package.startswith(FORBIDDEN) and package not in ALLOWED_NVIDIA:
                raise core.AletheionError(f"profile {name} asks for {package}; kernels and drivers belong to Omarchy")
    return data["profiles"]


def has_nvidia():
    for path in Path("/sys/bus/pci/devices").glob("*/vendor"):
        try:
            if path.read_text(encoding="ascii").strip() == "0x10de":
                if (path.parent / "class").read_text(encoding="ascii").startswith("0x03"):
                    return True
        except OSError:
            continue
    return False


def is_zenbook_duo():
    try:
        name = Path("/sys/class/dmi/id/product_name").read_text(encoding="utf-8").upper()
    except OSError:
        return False
    return any(model in name for model in ("UX581", "UX582"))


REQUIREMENTS = {"nvidia": (has_nvidia, "an NVIDIA GPU"), "zenbook-duo": (is_zenbook_duo, "a ZenBook Pro Duo")}


def expand(target):
    if target.startswith("$CONFIG/"):
        return core.config_home() / target[len("$CONFIG/"):]
    return core.home() / target.removeprefix("~/")


def missing_packages(packages):
    if not packages:
        return []
    if not shutil.which("pacman"):
        raise core.AletheionError("pacman was not found: package upgrades need Omarchy or Arch (--no-packages skips them)")
    # -T accepts a package that provides the name, such as mise-bin for mise.
    _, out = core.capture(["pacman", "-T", *packages], timeout=30)
    return out.split()


def mcp_registered(client):
    try:
        if client == "claude":
            data = json.loads((core.home() / ".claude.json").read_text(encoding="utf-8"))
            return "aletheion" in data.get("mcpServers", {})
        data = tomllib.loads((core.home() / ".codex/config.toml").read_text(encoding="utf-8"))
        return "aletheion" in data.get("mcp_servers", {})
    except (OSError, ValueError, AttributeError, TypeError):
        return False


def has_line(path, line):
    try:
        return line in [row.strip() for row in path.read_text(encoding="utf-8").splitlines()]
    except OSError:
        return False


def choose(names, profiles):
    """Selected profile names. A default that doesn't suit this machine is skipped; a named one fails."""
    explicit = bool(names)
    names = names or [n for n, p in profiles.items() if p.get("default")]
    for name in names:
        if name not in profiles:
            raise core.AletheionError(f"no profile {name!r}; choose from {', '.join(profiles)}", 2)
    chosen = []
    for name in profiles:
        if name not in names:
            continue
        needed = profiles[name].get("requires")
        if needed and not REQUIREMENTS[needed][0]():
            if explicit:
                raise core.AletheionError(f"profile {name} needs {REQUIREMENTS[needed][1]}, which this machine lacks", 2)
            continue
        chosen.append(name)
    return chosen


def build_plan(names, packages=True):
    """The steps still needed, in order. An up-to-date machine gives an empty list."""
    profiles = load_profiles()
    steps, reload_units = [], False
    wanted = [p for n in names for p in profiles[n].get("packages", [])] if packages else []
    if missing := missing_packages(list(dict.fromkeys(wanted))):
        steps.append({"kind": "packages", "names": missing})
    for name in names:
        profile = profiles[name]
        links = {src: expand(dst) for src, dst in profile.get("links", {}).items()}
        pairs = list(links.items())
        for skill in profile.get("skills", []):
            pairs += [(skill, core.home() / folder / Path(skill).name) for folder in SKILL_DIRS]
        for src, dst in pairs:
            source = core.REPO / src
            if not (dst.is_symlink() and os.readlink(dst) == str(source)):
                steps.append({"kind": "link", "src": str(source), "dst": str(dst)})
        for src, target in profile.get("copies", {}).items():
            source, dst = core.REPO / src, expand(target)
            if dst.is_symlink() or not dst.is_file() or dst.read_bytes() != source.read_bytes():
                steps.append({"kind": "copy", "src": str(source), "dst": str(dst)})
                reload_units |= "/systemd/user/" in str(dst)
        for target, line in profile.get("lines", {}).items():
            dst = expand(target)
            # No file means this isn't Omarchy's Lua setup, and creating it would shadow a working one.
            if dst.is_file() and not has_line(dst, line):
                steps.append({"kind": "line", "dst": str(dst), "line": line})
    if reload_units:
        steps.append({"kind": "reload"})
    for name in names:
        for unit in profiles[name].get("enable", []):
            if core.capture(["systemctl", "--user", "is-enabled", unit])[0] != 0:
                steps.append({"kind": "enable", "unit": unit})
        if profiles[name].get("mcp"):
            steps += [{"kind": "mcp", "client": c} for c in MCP_CLIENTS if shutil.which(c) and not mcp_registered(c)]
    return steps


def describe(step):
    kind = step["kind"]
    if kind == "packages":
        return f"install packages  {' '.join(step['names'])}"
    if kind == "link":
        return f"link              {step['dst']}"
    if kind == "copy":
        return f"{'replace' if Path(step['dst']).exists() else 'write  '}           {step['dst']}"
    if kind == "line":
        return f"add line          {step['line']}  to {step['dst']}"
    if kind == "enable":
        return f"enable service    {step['unit']}"
    if kind == "mcp":
        return f"register MCP      aletheion tools in {step['client']}"
    return "reload            user systemd units"


def run(cmd, what):
    print(f"  $ {' '.join(cmd)}", flush=True)
    try:
        code = subprocess.run(cmd, check=False).returncode
    except OSError as exc:
        raise core.AletheionError(f"{what} failed: {exc.strerror}") from exc
    if code != 0:
        raise core.AletheionError(f"{what} failed (exit {code})")


def upgrades_dir():
    return core.state_dir() / "upgrades"


class Journal:
    """What an upgrade did, written before each change so an interrupted one can be undone."""

    def __init__(self, path, data):
        self.path, self.data = path, data

    @classmethod
    def create(cls, profiles):
        stamp = core.utcnow().replace("-", "").replace(":", "")
        base = core.private_dir(upgrades_dir())
        number = 0
        while (path := base / (stamp + (f"-{number}" if number else ""))).exists():
            number += 1
        core.private_dir(path / "backup")
        journal = cls(path, {"id": path.name, "profiles": profiles, "state": "running", "changes": []})
        journal.save()
        return journal

    @classmethod
    def load(cls, name):
        path = upgrades_dir() / name
        try:
            return cls(path, json.loads((path / "journal.json").read_text(encoding="utf-8")))
        except (OSError, ValueError) as exc:
            raise core.AletheionError(f"no upgrade {name}") from exc

    def save(self):
        core.atomic_write(self.path / "journal.json", json.dumps(self.data, indent=2) + "\n", 0o600)

    def add(self, change):
        self.data["changes"].append(change)
        self.save()

    def backup(self, dst):
        """Record what is at dst now, so it can be put back."""
        if dst.is_symlink():
            return {"was": "link", "target": os.readlink(dst)}
        if not dst.exists():
            return {"was": "absent"}
        if not dst.is_file():
            raise core.AletheionError(f"{dst} is a folder of yours; move it away first")
        saved = self.path / "backup" / str(len(self.data["changes"]))
        shutil.copy2(dst, saved)
        return {"was": "file", "saved": str(saved)}


def install_step(step, journal):
    kind = step["kind"]
    if kind == "packages":
        journal.add({"kind": "packages", "names": step["names"]})
        run(["sudo", "pacman", "-S", "--needed", "--noconfirm", "--", *step["names"]], "installing packages")
    elif kind in ("link", "copy", "line"):
        dst = Path(step["dst"])
        if kind == "line":
            # Edit the file a dotfiles link points at rather than replacing the link.
            dst = dst.resolve()
        before = journal.backup(dst)
        if kind == "link":
            after = {"link": step["src"]}
        else:
            if kind == "copy":
                data = Path(step["src"]).read_bytes()
            else:
                data = dst.read_bytes()
                data += (b"" if data.endswith(b"\n") or not data else b"\n") + step["line"].encode() + b"\n"
            after = {"sha256": core.sha256_bytes(data)}
        journal.add({"kind": "file", "dst": str(dst), "before": before, "after": after})
        dst.parent.mkdir(parents=True, exist_ok=True)
        if kind == "link":
            temporary = dst.with_name(f".{dst.name}.aletheion")
            temporary.unlink(missing_ok=True)
            temporary.symlink_to(step["src"])
            os.replace(temporary, dst)
        else:
            core.atomic_write(dst, data, (Path(step["src"]) if kind == "copy" else dst).stat().st_mode & 0o755)
    elif kind == "reload":
        run(["systemctl", "--user", "daemon-reload"], "reloading user units")
    elif kind == "enable":
        journal.add({"kind": "enable", "unit": step["unit"]})
        run(["systemctl", "--user", "enable", "--now", step["unit"]], f"enabling {step['unit']}")
    elif kind == "mcp":
        journal.add({"kind": "mcp", "client": step["client"]})
        scope = ["--scope", "user"] if step["client"] == "claude" else []
        run([step["client"], "mcp", "add", *scope, "aletheion", "--", str(core.home() / ".local/bin/aletheion"), "mcp"],
            f"registering with {step['client']}")


def check_hyprland(steps):
    """A broken config leaves the user without keybindings, so ask the compositor before keeping it."""
    if not any("/hypr/" in s.get("dst", "") for s in steps) or not os.environ.get("HYPRLAND_INSTANCE_SIGNATURE"):
        return
    core.capture(["hyprctl", "reload"])
    code, out = core.capture(["hyprctl", "configerrors"])
    if code == 0 and out.strip() and "no errors" not in out.lower():
        raise core.AletheionError(f"Hyprland rejected the new configuration: {out.strip()[:300]}")


def snapshot():
    if not shutil.which("omarchy-snapshot"):
        raise core.AletheionError("omarchy-snapshot was not found; pass --no-snapshot to install packages without one")
    print("  $ omarchy-snapshot create", flush=True)
    if subprocess.run(["omarchy-snapshot", "create"], check=False).returncode != 0:
        raise core.AletheionError("the snapshot failed, so nothing was changed; --no-snapshot continues without one")


def apply(names, steps, take_snapshot=True):
    if take_snapshot and any(s["kind"] == "packages" for s in steps):
        snapshot()
    journal = Journal.create(names)
    try:
        for step in steps:
            print(f"- {describe(step)}", flush=True)
            install_step(step, journal)
        check_hyprland(steps)
    except (core.AletheionError, OSError, KeyboardInterrupt) as exc:
        print(f"[aletheion] {exc or 'interrupted'}; undoing file and service changes", file=sys.stderr)
        undo(journal)
        raise core.AletheionError("upgrade failed and was undone (packages already installed stay)") from exc
    journal.data["state"] = "applied"
    journal.save()
    return journal


def undo(journal):
    """Reverse every change, newest first. A file edited since is the user's now, so it stays."""
    kept = []
    changes = journal.data["changes"]
    for change in reversed(changes):
        if change["kind"] == "enable":
            core.capture(["systemctl", "--user", "disable", "--now", change["unit"]], timeout=60)
        elif change["kind"] == "mcp":
            scope = ["--scope", "user"] if change["client"] == "claude" else []
            core.capture([change["client"], "mcp", "remove", *scope, "aletheion"], timeout=60)
        elif change["kind"] == "file":
            dst, before, after = Path(change["dst"]), change["before"], change["after"]
            if "link" in after:
                ours = dst.is_symlink() and os.readlink(dst) == after["link"]
            else:
                ours = dst.is_file() and core.sha256_file(dst) == after["sha256"]
            if not ours:
                if dst.exists() or dst.is_symlink():
                    unchanged = before["was"] == "file" and dst.is_file() and \
                        dst.read_bytes() == Path(before["saved"]).read_bytes()
                    if not unchanged:
                        kept.append(str(dst))
                continue
            if before["was"] == "file":
                saved = Path(before["saved"])
                core.atomic_write(dst, saved.read_bytes(), saved.stat().st_mode & 0o777)
            else:
                dst.unlink()
                if before["was"] == "link":
                    dst.symlink_to(before["target"])
    if any("/systemd/user/" in c.get("dst", "") for c in changes):
        core.capture(["systemctl", "--user", "daemon-reload"], timeout=30)
    if os.environ.get("HYPRLAND_INSTANCE_SIGNATURE") and any("/hypr/" in c.get("dst", "") for c in changes):
        core.capture(["hyprctl", "reload"])
    journal.data["state"] = "undone"
    journal.save()
    for path in kept:
        print(f"[aletheion] kept {path}: it was changed after the upgrade", file=sys.stderr)
    return kept


def history():
    rows = []
    for path in sorted(upgrades_dir().glob("*/journal.json")):
        try:
            rows.append(json.loads(path.read_text(encoding="utf-8")))
        except (OSError, ValueError):
            continue
    return rows


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion upgrade", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="action", required=True)
    for action, text in (("plan", "show what would change"), ("apply", "make the changes")):
        p = sub.add_parser(action, help=text)
        p.add_argument("--profile", action="append", default=[], metavar="NAME", help="repeat for several; see: profiles")
        p.add_argument("--no-packages", action="store_true", help="leave installed packages alone")
        if action == "plan":
            p.add_argument("--json", action="store_true")
        else:
            p.add_argument("--yes", action="store_true", help="don't ask first")
            p.add_argument("--no-snapshot", action="store_true", help="install packages without a snapshot")
    sub.add_parser("profiles", help="list the profiles")
    sub.add_parser("history", help="past upgrades")
    p = sub.add_parser("rollback", help="undo an upgrade's file and service changes")
    p.add_argument("id", nargs="?", help="default: the newest one still in place")
    args = parser.parse_args(argv)

    if args.action == "profiles":
        for name, profile in load_profiles().items():
            needed = profile.get("requires")
            tag = "default" if profile.get("default") else ""
            if needed and not REQUIREMENTS[needed][0]():
                tag = f"needs {REQUIREMENTS[needed][1]}"
            print(f"{name:<10} {profile['summary']}" + (f"  [{tag}]" if tag else ""))
        return 0
    if args.action == "history":
        for row in history():
            print(f"{row['id']}  {row['state']:<8} {', '.join(row['profiles'])}  ({len(row['changes'])} changes)")
        return 0
    if os.geteuid() == 0 and args.action != "plan":
        raise core.AletheionError("run this as your own user, not root; it uses sudo only for packages", 2)
    if args.action == "rollback":
        name = args.id or next((r["id"] for r in reversed(history()) if r["state"] in ("applied", "running")), None)
        if name is None:
            raise core.AletheionError("there is no upgrade to undo")
        if "/" in name or name.startswith("."):
            raise core.AletheionError(f"invalid upgrade id {name!r}", 2)
        journal = Journal.load(name)
        if journal.data["state"] == "undone":
            raise core.AletheionError(f"{name} was already undone")
        undo(journal)
        print(f"undid {name}")
        packages = [p for c in journal.data["changes"] if c["kind"] == "packages" for p in c["names"]]
        if packages:
            print("its packages are still installed; to remove them: sudo pacman -Rs " + " ".join(packages))
        return 0

    names = choose(args.profile, load_profiles())
    steps = build_plan(names, packages=not args.no_packages)
    if args.action == "plan" and args.json:
        core.print_json({"profiles": names, "steps": steps})
        return 0
    if not steps:
        print(f"up to date: {', '.join(names)}")
        return 0
    print(f"profiles: {', '.join(names)}")
    for step in steps:
        print(f"  {describe(step)}")
    if args.action == "plan":
        print("nothing was changed; to go ahead: aletheion upgrade apply"
              + "".join(f" --profile {n}" for n in args.profile))
        return 0
    if not args.yes:
        if not sys.stdin.isatty():
            raise core.AletheionError("not a terminal: read the plan above, then pass --yes", 2)
        if input("apply? [y/N] ").strip().lower() not in ("y", "yes"):
            print("nothing was changed")
            return 1
    journal = apply(names, steps, take_snapshot=not args.no_snapshot)
    print(f"done. To undo: aletheion upgrade rollback {journal.data['id']}")
    return 0
