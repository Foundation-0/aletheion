#!/usr/bin/env python3
"""
Zero-HTTP Python Agent Client for Aletheion Native Cockpit Stage.

Reads POSIX mmap arena header directly (Spliceware-aligned binary ABI) and taps
the AF_UNIX SOCK_DGRAM doorbell (<100 us) or delegates geometry/GLSL/QML pushes
to `build/cockpit-stage push`. 100% stdlib, zero bare asserts, 3x -I clean.
"""
from __future__ import annotations

import argparse
import json
import mmap
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time
from typing import Any


ARENA_MAGIC = 0x414C5448434B5054
DOORBELL_MAGIC = 0x4442454C
DB_GEOMETRY = 1 << 0
DB_SHADER = 1 << 1
DB_QML = 1 << 2
DB_PARAMS = 1 << 3
DB_LAYOUT = 1 << 4


def default_runtime_dir() -> Path:
    override = os.environ.get("ALETHEION_COCKPIT_RUNTIME_DIR", "").strip()
    if override:
        return Path(override)
    xdg = os.environ.get("XDG_RUNTIME_DIR", "").strip()
    base = Path(xdg) if xdg else Path(f"/run/user/{os.getuid()}")
    return base / "aletheion-cockpit"


def inspect_arena_mmap(arena_path: Path) -> dict[str, Any]:
    if not arena_path.is_file() or arena_path.is_symlink():
        return {"ok": False, "error": f"arena file not found: {arena_path}"}
    with arena_path.open("rb") as fh:
        with mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ) as mm:
            # First 64 bytes of CockpitArena:
            # Q magic, I version, I active_geom_slot, Q seqlock, Q generation,
            # Q shader_gen, Q qml_gen, Q updated_ns, I scene_id, I layout_mode,
            # I steklov_n, I polytope_index
            hdr = struct.unpack_from("<QIIQQQQQIIII", mm, 0)
            magic, ver, slot, seqlock, gen, sgen, qgen, upd_ns, scene_id, lm, stek_n, poly_idx = hdr
            return {
                "ok": magic == ARENA_MAGIC,
                "magic_hex": hex(magic),
                "version": ver,
                "active_geom_slot": slot,
                "seqlock": seqlock,
                "generation": gen,
                "shader_gen": sgen,
                "qml_gen": qgen,
                "updated_ns": upd_ns,
                "scene_id": scene_id,
                "layout_mode": lm,
                "steklov_n": stek_n,
                "polytope_index": poly_idx,
                "mapped_bytes": len(mm),
            }


def ring_doorbell(sock_path: Path, flags: int, generation: int) -> dict[str, Any]:
    t0 = time.monotonic_ns()
    pkt = struct.pack("<IIQ", DOORBELL_MAGIC, flags, generation)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    try:
        sock.setblocking(False)
        sent = sock.sendto(pkt, str(sock_path))
        dt_us = (time.monotonic_ns() - t0) / 1000.0
        return {"ok": sent == 16, "sent_bytes": sent, "elapsed_us": dt_us}
    except OSError as exc:
        return {"ok": False, "error": str(exc)}
    finally:
        sock.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Zero-HTTP POSIX mmap + AF_UNIX client for cockpit-stage")
    parser.add_argument("--arena", default=str(default_runtime_dir() / "stage_arena.shm"))
    parser.add_argument("--doorbell", default=str(default_runtime_dir() / "doorbell.sock"))
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("inspect", help="Read CockpitArena header directly via POSIX mmap")

    p_ring = sub.add_parser("ring", help="Tap the 16-byte AF_UNIX doorbell directly")
    p_ring.add_argument("--flags", type=int, default=DB_PARAMS)
    p_ring.add_argument("--gen", type=int, default=1)

    p_push = sub.add_parser("push", help="Push scene/GLSL/QML via native binary into mmap + doorbell")
    p_push.add_argument("--scene", type=int, default=None)
    p_push.add_argument("--polytope", type=int, default=None)
    p_push.add_argument("--N", type=int, default=None)
    p_push.add_argument("--frag", default=None)
    p_push.add_argument("--qml", default=None)
    p_push.add_argument("--callout", default=None)

    args = parser.parse_args(argv)
    if args.cmd == "inspect":
        res = inspect_arena_mmap(Path(args.arena))
        print(json.dumps(res, indent=2, sort_keys=True))
        return 0 if res.get("ok") else 1

    if args.cmd == "ring":
        res = ring_doorbell(Path(args.doorbell), args.flags, args.gen)
        print(json.dumps(res, indent=2, sort_keys=True))
        return 0 if res.get("ok") else 1

    native_bin = Path(__file__).resolve().parent.parent / "build" / "cockpit-stage"
    if not native_bin.is_file():
        sys.stderr.write(f"ERROR: native binary not built yet ({native_bin}); run ./bin/build\n")
        return 1
    cmd = [str(native_bin), "push", "--arena", args.arena, "--doorbell", args.doorbell]
    if args.scene is not None:
        cmd.extend(["--scene", str(args.scene)])
    if args.polytope is not None:
        cmd.extend(["--polytope", str(args.polytope)])
    if args.N is not None:
        cmd.extend(["--N", str(args.N)])
    if args.frag is not None:
        cmd.extend(["--frag", args.frag])
    if args.qml is not None:
        cmd.extend(["--qml", args.qml])
    if args.callout is not None:
        cmd.extend(["--callout", args.callout])
    proc = subprocess.run(cmd, check=False)
    return proc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
