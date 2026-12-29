"""Read a GGUF file's header and estimate the memory llama.cpp needs to run it.

Tensor sizes come from the gaps between data offsets rather than a table of
quantization types, so new types need no change here.
"""

import os
import re
import struct

from . import core

MAGIC = b"GGUF"
SCALARS = {0: "B", 1: "b", 2: "H", 3: "h", 4: "I", 5: "i", 6: "f", 7: "?", 10: "Q", 11: "q", 12: "d"}
STRING, ARRAY = 8, 9
MAX_STRING, MAX_COUNT, KEEP_ITEMS = 1 << 28, 1 << 26, 4096
# Bytes per element as a ratio: the q types store 32 values plus one 16-bit scale.
CACHE_TYPES = {"f32": (4, 1), "f16": (2, 1), "bf16": (2, 1), "q8_0": (34, 32), "q5_0": (22, 32), "q4_0": (18, 32)}
MIB = 1 << 20
# A file name ending like this is one part of a split model.
SPLIT = re.compile(r"-(\d{5})-of-(\d{5})\.gguf$")


class Reader:
    def __init__(self, fh):
        self.fh = fh

    def take(self, size):
        data = self.fh.read(size)
        if len(data) != size:
            raise core.AletheionError("GGUF header is truncated")
        return data

    def scalar(self, code):
        fmt = "<" + SCALARS[code]
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))[0]

    def count(self, code=10):
        value = self.scalar(code)
        if value > MAX_COUNT:
            raise core.AletheionError("GGUF header is damaged: implausible count")
        return value

    def string(self):
        size = self.scalar(10)
        if size > MAX_STRING:
            raise core.AletheionError("GGUF header is damaged: implausible string length")
        return self.take(size).decode("utf-8", "replace")

    def value(self, code, depth=0):
        if code == STRING:
            return self.string()
        if code == ARRAY:
            if depth > 4:
                raise core.AletheionError("GGUF header is damaged: arrays nested too deeply")
            inner, count = self.scalar(4), self.count()
            # Vocabularies hold hundreds of thousands of entries nobody asks for.
            keep = []
            for i in range(count):
                item = self.value(inner, depth + 1)
                if i < KEEP_ITEMS:
                    keep.append(item)
            return keep
        if code not in SCALARS:
            raise core.AletheionError(f"GGUF metadata type {code} is unknown")
        return self.scalar(code)


def read_one(path):
    size = os.path.getsize(path)
    with open(path, "rb") as fh:
        reader = Reader(fh)
        if fh.read(4) != MAGIC:
            raise core.AletheionError(f"{path} is not a GGUF file")
        version = reader.scalar(4)
        if version not in (2, 3):
            raise core.AletheionError(f"{path}: GGUF version {version} is not supported")
        tensors, pairs = reader.count(), reader.count()
        meta = {}
        for _ in range(pairs):
            key = reader.string()
            meta[key] = reader.value(reader.scalar(4))
        infos = []
        for _ in range(tensors):
            name, dims = reader.string(), reader.scalar(4)
            if dims > 8:
                raise core.AletheionError("GGUF header is damaged: implausible tensor shape")
            shape = [reader.scalar(10) for _ in range(dims)]
            reader.scalar(4)
            infos.append((reader.scalar(10), name, shape))
        align = meta.get("general.alignment", 32)
        if not isinstance(align, int) or align <= 0:
            raise core.AletheionError("GGUF header is damaged: bad alignment")
        data = size - (fh.tell() + (-fh.tell()) % align)
    infos.sort()
    if infos and infos[-1][0] > data:
        raise core.AletheionError(f"{path} is incomplete: tensor data is missing")
    ends = [info[0] for info in infos[1:]] + [data]
    return meta, {name: end - start for (start, name, _), end in zip(infos, ends)}


def read(path):
    """(metadata, {tensor: bytes}), following every part of a split model."""
    path = str(path)
    match = SPLIT.search(path)
    if not match:
        return read_one(path)
    meta, tensors = {}, {}
    for part in range(1, int(match[2]) + 1):
        piece = f"{path[:match.start()]}-{part:05d}-of-{match[2]}.gguf"
        if not os.path.exists(piece):
            raise core.AletheionError(f"split model is missing {os.path.basename(piece)}")
        part_meta, part_tensors = read_one(piece)
        meta = {**part_meta, **meta}
        tensors.update(part_tensors)
    return meta, tensors


def summary(meta, tensors):
    arch = meta.get("general.architecture", "")

    def key(name, default=None):
        return meta.get(f"{arch}.{name}", default)

    layers = key("block_count")
    if not arch or not isinstance(layers, int) or layers <= 0:
        raise core.AletheionError("this GGUF has no language-model layers (a projector or adapter?)")
    embed, heads = key("embedding_length", 0), key("attention.head_count", 0)

    def per_layer(value):
        return list(value)[:layers] if isinstance(value, list) else [value] * layers

    heads = per_layer(heads)
    heads_kv = per_layer(key("attention.head_count_kv") or heads)
    k_len, v_len = key("attention.key_length"), key("attention.value_length")
    # Elements of K and V each layer stores per token of context.
    kv = [(n_kv * (k_len or (embed // n if n else 0)), n_kv * (v_len or (embed // n if n else 0)))
          for n, n_kv in zip(heads, heads_kv)]
    blocks, experts, other = [0] * layers, [0] * layers, 0
    for name, size in tensors.items():
        match = re.match(r"blk\.(\d+)\.", name)
        if match and int(match[1]) < layers:
            blocks[int(match[1])] += size
            if "_exps" in name:
                experts[int(match[1])] += size
        else:
            other += size
    inexact = []
    if key("attention.sliding_window"):
        inexact.append("sliding-window layers use less cache than estimated")
    if key("attention.key_length_mla") or key("attention.kv_lora_rank"):
        inexact.append("this model's compressed attention cache may differ from the estimate")
    if any(k.startswith((f"{arch}.ssm.", f"{arch}.rwkv", f"{arch}.wkv")) for k in meta):
        inexact.append("recurrent layers keep a fixed-size state that isn't modelled")
    return {"architecture": arch, "name": meta.get("general.name", ""), "layers": layers,
            "context_length": key("context_length"), "file_bytes": sum(tensors.values()),
            "block_bytes": blocks, "expert_bytes": experts, "other_bytes": other, "kv_elements": kv,
            "moe": any(experts), "inexact": inexact}


def cache_bytes(info, ctx, type_k="f16", type_v="f16"):
    (kn, kd), (vn, vd) = CACHE_TYPES[type_k], CACHE_TYPES[type_v]
    return sum(k * ctx * kn // kd + v * ctx * vn // vd for k, v in info["kv_elements"])


def fit(info, budget_mib, ctx, cache="f16", overhead_mib=768):
    """How to run the model in budget_mib of VRAM: fully, experts on the CPU, or part of the layers."""
    budget = (budget_mib - overhead_mib) * MIB
    weights = info["file_bytes"]
    per_ctx = cache_bytes(info, 1024, cache, cache)
    kv = cache_bytes(info, ctx, cache, cache)
    out = {"ctx": ctx, "cache_type": cache, "weights_mib": weights // MIB, "kv_mib": kv // MIB,
           "overhead_mib": overhead_mib, "budget_mib": budget_mib,
           "needed_mib": (weights + kv) // MIB + overhead_mib, "inexact": info["inexact"]}
    room = budget - weights
    trained = info["context_length"] or 1 << 30
    out["max_ctx_full_offload"] = min(room // per_ctx * 1024, trained) if room > 0 and per_ctx else 0
    if weights + kv <= budget:
        return {**out, "plan": "full", "gpu_layers": info["layers"], "cpu_moe_layers": 0}
    if info["moe"]:
        need = weights + kv
        for count, size in enumerate(info["expert_bytes"], 1):
            need -= size
            if need <= budget:
                return {**out, "plan": "experts-on-cpu", "gpu_layers": info["layers"], "cpu_moe_layers": count}
    # llama.cpp offloads the last layers first, each with its share of the cache.
    used, layers = 0, 0
    for (k, v), size in reversed(list(zip(info["kv_elements"], info["block_bytes"]))):
        one = cache_bytes({"kv_elements": [(k, v)]}, ctx, cache, cache)
        if used + size + one > budget:
            break
        used, layers = used + size + one, layers + 1
    return {**out, "plan": "partial" if layers else "cpu", "gpu_layers": layers, "cpu_moe_layers": 0}
