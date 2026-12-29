"""Plan, serve and measure local models.

`fit` says whether a GGUF fits this GPU before you load it. `serve` runs llama-server
on localhost under the GPU lease. `bench` measures any OpenAI-compatible endpoint.
"""

import argparse
import json
import math
import os
import shlex
import shutil
import statistics
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from . import core, gguf, gpu

# llama-server's current and former default, Ollama, vLLM, LM Studio.
PROBE_PORTS = ((9931, "llama-server"), (8080, "llama-server"), (11434, "ollama"), (8000, "vllm"), (1234, "lm-studio"))
MAX_CTX = 1 << 24


class NoRedirect(urllib.request.HTTPRedirectHandler):
    """A redirect would send the API key and prompts somewhere the caller didn't name."""

    def redirect_request(self, *_args, **_kwargs):
        return None


# Local endpoints must not go through a proxy.
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect)
PROXIED = urllib.request.build_opener(NoRedirect)


def http(url, body=None, key=None, timeout=5):
    parts = urllib.parse.urlsplit(url)
    if parts.scheme not in ("http", "https") or not parts.hostname:
        raise core.AletheionError(f"{url!r} is not an http(s) URL", 2)
    headers = {"Content-Type": "application/json"}
    if key:
        headers["Authorization"] = f"Bearer {key}"
    request = urllib.request.Request(url, json.dumps(body).encode() if body is not None else None, headers)
    local = parts.hostname in ("localhost", "::1") or parts.hostname.startswith("127.")
    return (OPENER if local else PROXIED).open(request, timeout=timeout)


def omarchy_models():
    """Models set up by `omarchy models`, from the status file its engine publishes."""
    path = core.home() / ".local/state/omarchy/agent-local/status.json"
    try:
        models = json.loads(path.read_text(encoding="utf-8")).get("models", {})
        return [{"source": "omarchy", "endpoint": m["endpoint"], "models": [name], "state": m.get("unit")}
                for name, m in models.items() if m.get("kind", "text") == "text" and m.get("endpoint")]
    except (OSError, ValueError, AttributeError, KeyError, TypeError):
        return []


def omarchy_key(endpoint):
    """Omarchy's local key, only for an endpoint Omarchy itself lists."""
    if endpoint.rstrip("/") not in {m["endpoint"].rstrip("/") for m in omarchy_models()}:
        return None
    try:
        return (core.config_home() / "omarchy/agent-local/key").read_text(encoding="utf-8").strip() or None
    except OSError:
        return None


def endpoints():
    found = omarchy_models()
    known = {urllib.parse.urlsplit(m["endpoint"]).port for m in found}
    for port, kind in PROBE_PORTS:
        if port in known:
            continue
        base = f"http://127.0.0.1:{port}/v1"
        try:
            with http(base + "/models", timeout=1) as reply:
                rows = json.loads(reply.read(1 << 20)).get("data", [])
            found.append({"source": kind, "endpoint": base, "models": [r["id"] for r in rows], "state": "active"})
        except (OSError, ValueError, AttributeError, KeyError, TypeError):
            continue
    return found


def pick_endpoint(endpoint, model):
    if endpoint:
        endpoint = endpoint.rstrip("/")
        if not model:
            try:
                with http(endpoint + "/models", key=api_key(endpoint)) as reply:
                    model = json.loads(reply.read(1 << 20))["data"][0]["id"]
            except (OSError, ValueError, KeyError, IndexError, TypeError) as exc:
                raise core.AletheionError(f"{endpoint} did not list a model; pass --model") from exc
        return endpoint, model
    for item in endpoints():
        if item["state"] == "active" and item["models"] and (not model or model in item["models"]):
            return item["endpoint"], model or item["models"][0]
    raise core.AletheionError("no local model is running; try: omarchy models list, or aletheion infer serve")


def api_key(endpoint):
    return os.environ.get("ALETHEION_API_KEY") or omarchy_key(endpoint)


def chat(prompt, *, endpoint=None, model=None, max_tokens=1024, system=None, timeout=600):
    """One reply from a local model."""
    endpoint, model = pick_endpoint(endpoint, model)
    messages = [{"role": "system", "content": system}] if system else []
    body = {"model": model, "messages": [*messages, {"role": "user", "content": prompt}], "max_tokens": max_tokens}
    try:
        with http(endpoint + "/chat/completions", body, api_key(endpoint), timeout) as reply:
            data = json.loads(reply.read(1 << 26))
        choice = data["choices"][0]
        return {"model": model, "endpoint": endpoint, "text": choice["message"].get("content") or "",
                "finish_reason": choice.get("finish_reason"), "usage": data.get("usage")}
    except urllib.error.HTTPError as exc:
        raise core.AletheionError(f"{endpoint} answered {exc.code}: {exc.read(500).decode('utf-8', 'replace')}") from exc
    except (OSError, ValueError, KeyError, IndexError, TypeError) as exc:
        raise core.AletheionError(f"{endpoint} failed: {exc}") from exc


def percentile(values, q):
    """Linear interpolation between ranks, as numpy's default does."""
    ordered = sorted(values)
    pos = (len(ordered) - 1) * q
    low = math.floor(pos)
    return ordered[low] + (ordered[min(low + 1, len(ordered) - 1)] - ordered[low]) * (pos - low)


def stream_once(endpoint, model, prompt, max_tokens, key, timeout, ignore_eos):
    """Timestamps of one streamed reply. A chunk with no text (a role, usage) is not a token."""
    body = {"model": model, "messages": [{"role": "user", "content": prompt}], "max_tokens": max_tokens,
            "stream": True, "stream_options": {"include_usage": True}, "temperature": 0}
    if ignore_eos:
        body["ignore_eos"] = True
    start, stamps, usage, done = time.perf_counter(), [], None, False
    with http(endpoint + "/chat/completions", body, key, timeout) as reply:
        for raw in reply:
            if not raw.startswith(b"data:"):
                continue
            data = raw[5:].strip()
            if data == b"[DONE]":
                done = True
                break
            event = json.loads(data)
            if "error" in event:
                raise ValueError(str(event["error"])[:200])
            usage = event.get("usage") or usage
            for choice in event.get("choices") or []:
                delta = choice.get("delta") or {}
                # Servers name a reasoning model's thinking text differently.
                if delta.get("content") or delta.get("reasoning_content") or delta.get("reasoning"):
                    stamps.append(time.perf_counter())
    if not stamps:
        raise ValueError("the reply had no text")
    if not done:
        raise ValueError("the stream was cut off")
    counted = (usage or {}).get("completion_tokens")
    return {"ttft": stamps[0] - start, "end": stamps[-1], "start": start, "e2e": stamps[-1] - start,
            "tokens": counted or len(stamps), "exact": bool(counted), "prompt_tokens": (usage or {}).get("prompt_tokens"),
            "decode_s": stamps[-1] - stamps[0], "gaps": [b - a for a, b in zip(stamps, stamps[1:])]}


def make_prompt(words, salt):
    # The salt comes first so a prefix cache can't answer for the prefill being measured.
    filler = ("tensor", "lattice", "enzyme", "orbit", "kernel", "proof", "signal", "field")
    return f"[{salt}] " + " ".join(filler[(i * 5 + salt) % len(filler)] for i in range(words)) + \
        "\nWrite a long, detailed explanation of how these ideas connect."


def bench_level(endpoint, model, concurrency, requests, words, max_tokens, key, timeout, ignore_eos, salt):
    results, errors, lock, todo = [], [], threading.Lock(), list(range(requests))

    def work():
        while True:
            with lock:
                if not todo:
                    return
                index = todo.pop()
            try:
                one = stream_once(endpoint, model, make_prompt(words, salt + index), max_tokens, key, timeout, ignore_eos)
                with lock:
                    results.append(one)
            except (OSError, ValueError) as exc:
                with lock:
                    errors.append(f"{type(exc).__name__}: {exc}"[:200])

    threads = [threading.Thread(target=work, daemon=True) for _ in range(concurrency)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    if not results:
        raise core.AletheionError(f"every request failed: {errors[0] if errors else 'no reply'}")
    wall = max(r["end"] for r in results) - min(r["start"] for r in results)
    gaps = [g for r in results for g in r["gaps"]]
    # The first token belongs to prefill, so decoding covers the ones after it.
    decode = [(r["tokens"] - 1) / r["decode_s"] for r in results if r["tokens"] > 1 and r["decode_s"] > 0]
    prompts = [r["prompt_tokens"] for r in results if r["prompt_tokens"]]

    def ms(values, q):
        return round(percentile(values, q) * 1000, 2) if values else None

    return {"concurrency": concurrency, "requests": requests, "failed": len(errors), "errors": sorted(set(errors))[:3],
            "output_tok_s": round(sum(r["tokens"] for r in results) / wall, 2),
            "decode_tok_s_p50": round(statistics.median(decode), 2) if decode else None,
            "ttft_ms_p50": ms([r["ttft"] for r in results], .5), "ttft_ms_p95": ms([r["ttft"] for r in results], .95),
            "chunk_gap_ms_p50": ms(gaps, .5), "chunk_gap_ms_p99": ms(gaps, .99),
            "e2e_ms_p50": ms([r["e2e"] for r in results], .5),
            "prompt_tokens_mean": round(statistics.fmean(prompts), 1) if prompts else None,
            "output_tokens_mean": round(statistics.fmean([r["tokens"] for r in results]), 1),
            "token_counts": "server" if all(r["exact"] for r in results) else "chunks (server sent no usage)"}


def bench(endpoint, model, *, levels=(1,), requests=8, words=256, max_tokens=128, timeout=600, ignore_eos=False):
    endpoint, model = pick_endpoint(endpoint, model)
    key, salt = api_key(endpoint), time.time_ns() % 1_000_000 * 1000
    try:
        stream_once(endpoint, model, make_prompt(8, salt), 8, key, timeout, False)
    except (OSError, ValueError) as exc:
        raise core.AletheionError(f"{endpoint} failed the warm-up request: {exc}") from exc
    rows = []
    for level in levels:
        salt += requests + 1
        rows.append(bench_level(endpoint, model, level, max(requests, level), words, max_tokens, key, timeout,
                                ignore_eos, salt))
    return {"schema": "aletheion-bench/v1", "endpoint": endpoint, "model": model, "prompt_words": words,
            "max_tokens": max_tokens, "ignore_eos": ignore_eos, "measured_utc": core.utcnow(), "levels": rows}


def emit_metrics(result):
    """Hand the numbers to `aletheion lab run` when it is the one running us."""
    path = os.environ.get("ALETHEION_METRICS")
    if not path:
        return
    with open(path, "a", encoding="utf-8") as fh:
        for row in result["levels"]:
            numbers = {f"c{row['concurrency']}.{k}": v for k, v in row.items()
                       if k != "concurrency" and isinstance(v, (int, float))}
            fh.write(json.dumps(numbers) + "\n")


def vram_budget(given):
    if given:
        return given, "given"
    gpus = [g for g in gpu.query() if g["memory_free"] is not None]
    if gpus:
        return max(g["memory_free"] for g in gpus), "free now"
    raise core.AletheionError("no NVIDIA GPU found; pass --vram-mib to plan for another machine")


def plan(path, ctx=0, cache="f16", vram_mib=0, overhead_mib=768):
    if ctx < 0 or ctx > MAX_CTX or vram_mib < 0 or overhead_mib < 0:
        raise core.AletheionError("--ctx, --vram-mib and --overhead-mib are out of range", 2)
    try:
        info = gguf.summary(*gguf.read(path))
    except OSError as exc:
        raise core.AletheionError(f"cannot read {path}: {exc.strerror}") from exc
    budget, source = vram_budget(vram_mib)
    ctx = ctx or min(info["context_length"] or 8192, 8192)
    return {"model": info["name"] or Path(path).name, "architecture": info["architecture"], "layers": info["layers"],
            "moe": info["moe"], "trained_ctx": info["context_length"], "budget_source": source,
            **gguf.fit(info, budget, ctx, cache, overhead_mib)}


def serve_command(server, path, ctx, cache, port, alias, extra):
    # llama-server places layers itself (--fit); pinning the context keeps it from shrinking that instead.
    cmd = [server, "--model", str(path), "--host", "127.0.0.1", "--port", str(port), "--ctx-size", str(ctx),
           "--parallel", "1", "--alias", alias, "--cache-type-k", cache, "--cache-type-v", cache]
    if cache != "f16":
        cmd += ["--flash-attn", "on"]
    return cmd + list(extra)


def print_plan(p):
    print(f"{p['model']} ({p['architecture']}, {p['layers']} layers)")
    print(f"needs {p['needed_mib']} MiB: weights {p['weights_mib']} + cache {p['kv_mib']} ({p['ctx']} tokens, "
          f"{p['cache_type']}) + about {p['overhead_mib']} for buffers; budget {p['budget_mib']} MiB {p['budget_source']}")
    if p["plan"] == "full":
        print(f"fits entirely on the GPU, up to about {p['max_ctx_full_offload']} tokens of context")
    elif p["plan"] == "experts-on-cpu":
        print(f"fits with the experts of {p['cpu_moe_layers']} layers on the CPU (--n-cpu-moe {p['cpu_moe_layers']})")
    else:
        print(f"{p['gpu_layers']} of {p['layers']} layers fit; the rest would run on the CPU")
        if p["max_ctx_full_offload"]:
            print(f"at {p['max_ctx_full_offload']} tokens of context it would fit entirely")
    for note in p["inexact"]:
        print(f"note: {note}")


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion infer", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="action", required=True)
    p = sub.add_parser("endpoints", help="local models that are set up or answering")
    p.add_argument("--json", action="store_true")
    for action, text in (("fit", "will this GGUF fit?"),
                         ("serve", "run llama-server under the GPU lease; its own options go after --")):
        p = sub.add_parser(action, help=text)
        p.add_argument("model", help="path to a .gguf file (the first part of a split model)")
        p.add_argument("--ctx", type=int, default=0, help="context tokens (default: 8192 or the model's own limit)")
        p.add_argument("--cache-type", choices=sorted(gguf.CACHE_TYPES), default="f16")
        if action == "fit":
            p.add_argument("--vram-mib", type=int, default=0, help="plan for this much VRAM instead of what's free")
            p.add_argument("--overhead-mib", type=int, default=768, help="compute buffers and driver context")
            p.add_argument("--json", action="store_true")
        else:
            p.add_argument("--port", type=int, default=9931)
            p.add_argument("--alias", default="")
            p.add_argument("--no-lease", action="store_true", help="for a CPU-only server")
            p.add_argument("--dry-run", action="store_true")
    p = sub.add_parser("bench", help="latency and throughput of an OpenAI-compatible endpoint")
    p.add_argument("--endpoint", help="base URL ending in /v1 (default: the first local model running)")
    p.add_argument("--model")
    p.add_argument("--concurrency", default="1", help="comma-separated levels, such as 1,2,4")
    p.add_argument("--requests", type=int, default=8, help="requests per level")
    p.add_argument("--prompt-words", type=int, default=256)
    p.add_argument("--max-tokens", type=int, default=128)
    p.add_argument("--ignore-eos", action="store_true", help="fixed output length, on servers that support it")
    p.add_argument("--json", action="store_true")
    # Split here: argparse would hand every option after the model to llama-server.
    cut = argv.index("--") if "--" in argv else len(argv)
    args, extra = parser.parse_args(argv[:cut]), argv[cut + 1:]
    if extra and args.action != "serve":
        parser.error("only serve takes options after --")

    if args.action == "endpoints":
        rows = endpoints()
        if args.json:
            core.print_json(rows)
        else:
            for row in rows:
                print(f"{row['state'] or '?':<10} {row['endpoint']:<32} {row['source']:<13} {', '.join(row['models'])}")
            if not rows:
                print("no local model found")
    elif args.action == "fit":
        result = plan(args.model, args.ctx, args.cache_type, args.vram_mib, args.overhead_mib)
        core.print_json(result) if args.json else print_plan(result)
    elif args.action == "serve":
        info = gguf.summary(*gguf.read(args.model))
        server = shutil.which("llama-server")
        if not server and not args.dry_run:
            raise core.AletheionError("llama-server is not on PATH; see docs/AGENT_RESEARCH_OS.md, or use: omarchy models", 127)
        ctx = args.ctx or min(info["context_length"] or 8192, 8192)
        cmd = serve_command(server or "llama-server", Path(args.model).resolve(), ctx, args.cache_type, args.port,
                            args.alias or Path(args.model).stem, extra)
        if args.dry_run:
            print(shlex.join(cmd))
            return 0
        if not args.no_lease:
            lease = gpu.Lease("infer", f"llama-server {Path(args.model).name}").acquire()
            for fd in lease.fds:
                os.set_inheritable(fd, True)
        os.execv(server, cmd)
    elif args.action == "bench":
        try:
            levels = [int(x) for x in args.concurrency.split(",")]
        except ValueError:
            levels = [0]
        if min(levels) < 1 or args.requests < 1 or args.max_tokens < 2 or args.prompt_words < 1:
            raise core.AletheionError("bench needs positive levels and requests, and --max-tokens of at least 2", 2)
        result = bench(args.endpoint, args.model, levels=levels, requests=args.requests, words=args.prompt_words,
                       max_tokens=args.max_tokens, ignore_eos=args.ignore_eos)
        emit_metrics(result)
        if args.json:
            core.print_json(result)
        else:
            print(f"{result['model']} at {result['endpoint']}")
            print(f"{'conc':>4} {'out tok/s':>10} {'decode/req':>10} {'TTFT p50':>9} {'p95':>9} {'gap p50':>8} {'p99':>8}  failed")
            for r in result["levels"]:
                cells = [r["output_tok_s"], r["decode_tok_s_p50"], r["ttft_ms_p50"], r["ttft_ms_p95"],
                         r["chunk_gap_ms_p50"], r["chunk_gap_ms_p99"]]
                shown = ["-" if c is None else f"{c:.1f}" for c in cells]
                print(f"{r['concurrency']:>4} {shown[0]:>10} {shown[1]:>10} {shown[2]:>9} {shown[3]:>9} {shown[4]:>8} "
                      f"{shown[5]:>8}  {r['failed']}/{r['requests']}")
        return 1 if any(r["failed"] for r in result["levels"]) else 0
    return 0
