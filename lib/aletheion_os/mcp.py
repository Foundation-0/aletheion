"""MCP server: this machine's GPU queue, experiment ledger and local models as agent tools.

Speaks newline-delimited JSON-RPC on stdio, both the stateless 2026-07-28 protocol and
the older ones that open with `initialize`.
"""

import argparse
import json
import sys

from . import __version__, core, doctor, gguf, infer, jobs, lab

MODERN = "2026-07-28"
LEGACY = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
META = "io.modelcontextprotocol/"
INSTRUCTIONS = (
    "Tools for this workstation. Call machine_status before heavy work. Never start GPU work directly: "
    "submit it with job_submit (gpu=true), which queues it behind other agents. Use experiment_submit for "
    "anything whose result you will report, and experiment_compare before claiming one configuration beats another.")
TEXT, INT, BOOL = {"type": "string"}, {"type": "integer"}, {"type": "boolean"}
TOOLS = {}


def tool(name, description, properties=None, required=(), read_only=True):
    def register(fn):
        TOOLS[name] = (fn, {
            "name": name, "description": description,
            "inputSchema": {"type": "object", "properties": properties or {}, "required": list(required),
                            "additionalProperties": False},
            "annotations": {"readOnlyHint": read_only, "destructiveHint": not read_only, "openWorldHint": False}})
        return fn
    return register


def described(schema, text):
    return {**schema, "description": text}


COMMAND = {"type": "array", "items": TEXT, "minItems": 1,
           "description": "Program and arguments, run without a shell. For shell syntax use [\"bash\", \"-c\", \"...\"]."}
CWD = described(TEXT, "Absolute working directory.")
QUEUE = {"gpu": described(BOOL, "Run under the exclusive GPU lease."),
         "min_free_mib": described(INT, "Wait until this much VRAM is free."),
         "timeout_s": described(INT, "Stop the job after this many seconds."),
         "priority": described(INT, "Higher runs first. Default 0.")}


@tool("machine_status", "RAM, disk, GPU memory, who holds the GPU lease, queued jobs and running local models.")
def machine_status():
    return doctor.status()


@tool("machine_doctor", "Check sandbox, GPU, containers, snapshots and services, with a fix for each problem.")
def machine_doctor():
    return doctor.examine()


def _submit(command, cwd, name, gpu=False, min_free_mib=0, timeout_s=0, priority=0):
    if not cwd.startswith("/"):
        raise core.AletheionError("cwd must be an absolute path")
    job_id = jobs.submit(command, name=name, cwd=cwd, use_gpu=gpu, min_free_mib=min_free_mib, timeout_s=timeout_s,
                         priority=priority)
    out = {"job_id": job_id, "state": "queued"}
    if not jobs.worker_running():
        out["warning"] = "no worker is running; the user can start it with: systemctl --user start aletheion-jobs"
    return out


@tool("job_submit", "Queue a command and return at once. Check on it with job_status.",
      {"command": COMMAND, "cwd": CWD, "name": TEXT, **QUEUE}, ("command", "cwd"), read_only=False)
def job_submit(command, cwd, name="", **queue):
    return _submit(command, cwd, name, **queue)


@tool("job_status", "One job's state and the end of its output.",
      {"job_id": INT, "lines": described(INT, "Output lines to return, up to 500. Default 40.")}, ("job_id",))
def job_status(job_id, lines=40):
    return {**jobs.get(job_id), "output_tail": jobs.tail(job_id, max(1, min(lines, 500)))}


@tool("job_list", "Recent jobs from every agent, newest first.",
      {"state": {"type": "string", "enum": ["queued", "running", *jobs.FINAL]}, "limit": INT})
def job_list(state=None, limit=20):
    return jobs.listing(state, max(1, min(limit, 200)))


@tool("job_cancel", "Stop a running job or remove a queued one. Only cancel jobs you submitted.",
      {"job_id": INT}, ("job_id",), read_only=False)
def job_cancel(job_id):
    return jobs.cancel(job_id)


@tool("experiment_submit",
      "Queue a recorded experiment: the ledger keeps its git commit, uncommitted diff, hardware, log and metrics. The "
      "program reports metrics by printing `metric: name=value` lines, and should seed itself from $ALETHEION_SEED.",
      {"command": COMMAND, "cwd": CWD,
       "name": described(TEXT, "Configuration name. Runs to be compared as one group share it."),
       "params": {"type": "object", "additionalProperties": {"type": ["string", "number", "boolean"]}},
       "artifacts": {"type": "array", "items": TEXT, "description": "Output files to hash."},
       "repeat": described(INT, "Runs with consecutive seeds. Use 4 or more to compare configurations."),
       **QUEUE}, ("command", "cwd", "name"), read_only=False)
def experiment_submit(command, cwd, name, params=None, artifacts=(), repeat=1, **queue):
    argv = [sys.executable, "-I", "-B", str(core.REPO / "bin/aletheion"), "lab", "run", "--name", name,
            "--repeat", str(repeat)]
    argv += [f"--param={k}={v}" for k, v in (params or {}).items()] + [f"--artifact={a}" for a in artifacts]
    return _submit([*argv, "--", *command], cwd, name, **queue)


@tool("experiment_list", "Recorded runs, newest first, with parameters and metrics.", {"name": TEXT, "limit": INT})
def experiment_list(name=None, limit=20):
    rows = [r for r in lab.read_ledger() if not name or r["name"] == name][::-1][:max(1, min(limit, 200))]
    keys = ("id", "name", "params", "seed", "metrics", "exit_code", "duration_s", "started_utc")
    return [{**{k: r[k] for k in keys}, "commit": (r["git"] or {}).get("commit"),
             "dirty": (r["git"] or {}).get("dirty")} for r in rows]


@tool("experiment_compare", "Compare a metric between two configurations with a permutation test.",
      {"a": TEXT, "b": TEXT, "metric": TEXT}, ("a", "b", "metric"))
def experiment_compare(a, b, metric):
    return lab.compare(a, b, metric)


@tool("model_fit", "Will this GGUF file fit the GPU? Gives weights, cache size, longest context and an offload plan.",
      {"path": TEXT, "ctx": described(INT, "Context tokens."),
       "cache_type": {"type": "string", "enum": sorted(gguf.CACHE_TYPES)},
       "vram_mib": described(INT, "Plan for this much VRAM instead of what is free now.")}, ("path",))
def model_fit(path, ctx=0, cache_type="f16", vram_mib=0):
    return infer.plan(path, ctx, cache_type, vram_mib)


@tool("local_model_ask",
      "Ask a model running on this machine. Free and private; good for bulk summarizing, extraction and second "
      "opinions. It sees only the prompt you send, and is weaker than you, so check its answers.",
      {"prompt": TEXT, "system": TEXT, "model": described(TEXT, "An id from machine_status. Default: the first running."),
       "max_tokens": INT}, ("prompt",))
def local_model_ask(prompt, system=None, model=None, max_tokens=1024):
    return infer.chat(prompt, system=system, model=model, max_tokens=max_tokens)


CHECKS = {"string": str, "integer": int, "boolean": bool, "array": list, "object": dict, "number": (int, float)}


def validate(schema, arguments):
    """Enough of JSON Schema for the schemas above; returns a complaint or None."""
    unknown = sorted(set(arguments) - set(schema["properties"]))
    absent = [k for k in schema["required"] if k not in arguments]
    if unknown:
        return f"unknown argument {unknown[0]}"
    if absent:
        return f"missing argument {absent[0]}"
    for key, value in arguments.items():
        rule = schema["properties"][key]
        if not isinstance(value, CHECKS[rule["type"]]) or (rule["type"] == "integer" and isinstance(value, bool)):
            return f"{key} must be of type {rule['type']}"
        if "enum" in rule and value not in rule["enum"]:
            return f"{key} must be one of {', '.join(rule['enum'])}"
        if rule["type"] == "array" and not all(isinstance(v, str) for v in value):
            return f"{key} must hold strings"
        if len(value if isinstance(value, list) else [0]) < rule.get("minItems", 0):
            return f"{key} must not be empty"
    return None


class RpcError(Exception):
    def __init__(self, code, message, data=None):
        super().__init__(message)
        self.code, self.data = code, data


def call_tool(params):
    name, arguments = params.get("name"), params.get("arguments") or {}
    if not isinstance(name, str) or name not in TOOLS:
        raise RpcError(-32602, f"Unknown tool: {name}")
    if not isinstance(arguments, dict):
        raise RpcError(-32602, "arguments must be an object")
    fn, spec = TOOLS[name]
    try:
        if complaint := validate(spec["inputSchema"], arguments):
            raise core.AletheionError(complaint)
        text, failed = json.dumps(fn(**arguments), ensure_ascii=False, sort_keys=True), False
    except Exception as exc:  # The model can correct itself only if it sees the message.
        text, failed = str(exc) or type(exc).__name__, True
    return {"content": [{"type": "text", "text": text}], "isError": failed}


def handle(method, params):
    """The result for a request, or None for a notification."""
    meta = params.get("_meta") if isinstance(params.get("_meta"), dict) else {}
    version = meta.get(META + "protocolVersion")
    modern = version is not None or method == "server/discover"
    if version not in (None, MODERN):
        raise RpcError(-32022, "Unsupported protocol version", {"supported": [MODERN], "requested": version})
    info = {"name": "aletheion", "version": __version__}
    if method == "initialize" and not modern:
        asked = params.get("protocolVersion")
        return {"protocolVersion": asked if asked in LEGACY else LEGACY[0], "capabilities": {"tools": {}},
                "serverInfo": info, "instructions": INSTRUCTIONS}
    if method == "ping" and not modern:
        return {}
    if method == "server/discover":
        result = {"supportedVersions": [MODERN], "capabilities": {"tools": {}}, "instructions": INSTRUCTIONS}
    elif method == "tools/list":
        result = {"tools": [spec for _, spec in TOOLS.values()]}
    elif method == "tools/call":
        result = call_tool(params)
    else:
        raise RpcError(-32601, f"Method not found: {method}")
    if modern:
        result = {"resultType": "complete", **result, "_meta": {META + "serverInfo": info}}
        if method != "tools/call":
            result.update(ttlMs=3_600_000, cacheScope="public")
    return result


def respond(line):
    """One reply line for one message line, or None when there is nothing to answer."""
    ident = None
    try:
        try:
            message = json.loads(line)
        except (ValueError, RecursionError) as exc:
            raise RpcError(-32700, "Parse error") from exc
        if not isinstance(message, dict) or not isinstance(message.get("method"), str):
            raise RpcError(-32600, "Invalid request")
        if "id" not in message:
            return None
        ident = message["id"]
        params = message.get("params", {})
        if not isinstance(params, dict):
            raise RpcError(-32602, "params must be an object")
        reply = {"result": handle(message["method"], params)}
    except RpcError as exc:
        reply = {"error": {"code": exc.code, "message": str(exc)}}
        if exc.data is not None:
            reply["error"]["data"] = exc.data
    return json.dumps({"jsonrpc": "2.0", "id": ident, **reply}, ensure_ascii=False)


def main(argv):
    parser = argparse.ArgumentParser(prog="aletheion mcp", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tools", action="store_true", help="list the tools and exit")
    if parser.parse_args(argv).tools:
        for name, (_, spec) in TOOLS.items():
            print(f"{name:<20} {spec['description']}")
        return 0
    out = sys.stdout
    # A stray print would corrupt the protocol stream.
    sys.stdout = sys.stderr
    for raw in sys.stdin.buffer:
        if raw.strip() and (reply := respond(raw)) is not None:
            out.buffer.write(reply.encode("utf-8", "replace") + b"\n")
            out.buffer.flush()
    return 0
