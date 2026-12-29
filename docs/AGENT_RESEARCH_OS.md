# Agents, experiments and local inference on a running Omarchy system

`aletheion` upgrades an installed Omarchy machine in place. It needs no installer, boot drive or reboot, and it
adds what many agents need to share one GPU and produce results you can trust.

```bash
git clone https://github.com/foundation-0/aletheion ~/Projects/aletheion
cd ~/Projects/aletheion
./bin/aletheion upgrade plan      # shows every change, makes none
./bin/aletheion upgrade apply     # asks first
aletheion doctor                  # checks the result and says how to fix problems
```

Keep the checkout: the installed commands are links into it, so `git pull` updates them. Run `aletheion upgrade
apply` after a pull to update the copied files too. It needs Omarchy 4.6 or later for the desktop profile.

## Upgrade profiles

Without `--profile`, the first three are applied. Add others with `--profile inference --profile science`.

| Profile | Adds |
|---|---|
| `core` | `aletheion`, worker radar, an agent skill for every harness, a check after each Omarchy update |
| `agents` | sandbox, job queue service, memory limits for jobs and sandboxed agents, MCP registration |
| `desktop` | worker radar in the top bar; `SUPER+SHIFT+W` opens it, replacing Omarchy's Omawrite shortcut |
| `inference` | NVIDIA container support for `omarchy models`, `nvtop`, model downloads |
| `science` | `uv`, DuckDB, OpenBLAS, HDF5, Z3, CaDiCaL, `perf`, `gdb`, Typst and others |
| `cuda` | CUDA, cuDNN, Nsight Compute (about 8 GiB) |
| `zenbook` | brightness sync, ScreenPad keys and thermal guard; refused on other hardware |

`apply` takes an Omarchy snapshot before installing packages and backs up each file it replaces. If a step fails, it
undoes its own file changes. `aletheion upgrade rollback` undoes an upgrade later and keeps any file you have edited
since. Packages stay installed; use the snapshot to remove them all.

No profile installs kernel or NVIDIA driver packages. Omarchy ships its own driver module, and
`nvidia-open-dkms` conflicts with it.

## GPU queue

```bash
aletheion job submit --gpu --name probe --timeout 3600 -- python train.py
aletheion job list
aletheion job logs 12
```

GPU jobs run one at a time, highest `--priority` first. The queue holds the same locks as `mlos gpu-lease` and this
repo's heavy-model loader, so all three exclude one another. A program that takes none of these locks, such as a game
or a model started by `omarchy models`, isn't excluded; `--min-free-mib` makes a job wait for free VRAM as well.

The worker is a user service, so it stops when you log out. `loginctl enable-linger` keeps it running.

## Experiments

```bash
aletheion lab run --name base    --repeat 5 --param lr=3e-4 -- python train.py
aletheion lab run --name variant --repeat 5 --param lr=1e-3 -- python train.py
aletheion lab compare base variant --metric loss
```

Print `metric: loss=0.25` or append JSON to `$ALETHEION_METRICS`, and seed from `$ALETHEION_SEED`. Each run records the
commit, uncommitted diff, lock files, hardware, log and metrics. `compare` uses a permutation test, which assumes the
runs are independent but not that they are normally distributed.

Records are hash-chained, so `aletheion lab verify` finds edits, removals and reordering. It can't tell that the
newest records were cut off or that the whole file was rebuilt. Keep the last hash elsewhere if that matters. The
contents of untracked files are not saved, only their names.

## Local inference

```bash
aletheion infer fit model.gguf --ctx 16384 --cache-type q8_0
aletheion infer serve model.gguf --ctx 16384 --cache-type q8_0
aletheion infer bench --concurrency 1,2,4 --max-tokens 128 --ignore-eos
```

`fit` reads the file header and says whether the model fits in VRAM, whether a mixture-of-experts model fits with its
experts in RAM, or how many layers fit. The weights and KV cache are calculated; the 768 MiB allowance for everything
else is an estimate, so leave some room.

`serve` needs `llama-server`, which Omarchy doesn't install. Build [llama.cpp](https://github.com/ggml-org/llama.cpp)
with `-DGGML_CUDA=ON` after applying the `cuda` profile, or review and install a third-party AUR package. For models
with an Omarchy recipe, `omarchy models` needs neither.

`bench` works with any OpenAI-compatible endpoint. It takes token counts from the server, and each request has a
unique prefix so the prompt cache doesn't flatter the result.

## Sandboxed agents

```bash
aletheion sandbox --worktree try-idea --harness claude
```

The agent gets a checkout on a new branch, `agent/try-idea`, and a home of its own. You sign in once inside; it
doesn't share your usual login or settings. It can't read your SSH keys or other repositories, reach the session bus,
or change git hooks or git config.

Limits to know about:

- It has network access unless you pass `--no-net`, so it can send out anything it can read.
- It can commit to any branch of the repository it works in, but has no credentials to push with.
- Files it writes are untrusted until you review them, including build scripts, editor settings and submodules.
- It can't reach the job queue or ledger. Submit its work yourself after review.
- It relies on the kernel, like any container. Don't run code you believe is hostile.

## MCP

`upgrade apply` registers `aletheion mcp` with Claude Code and Codex if they are installed. Other clients can start
`aletheion mcp` over stdio. The tools cover machine status, jobs, experiments, model fit and asking a local model.
`job_submit` runs commands as you, outside the sandbox, so let your harness ask before each call.
