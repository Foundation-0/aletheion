---
name: aletheion-research
description: >
  Use on an Aletheion/Omarchy workstation before running anything heavy or experimental: GPU jobs, training,
  benchmarks, local model serving, long computations, or any result that will be reported or compared. Covers the
  shared GPU queue, the experiment ledger, comparing configurations, planning a local model for limited VRAM,
  benchmarking an endpoint, and sandboxing another agent. Triggers: run an experiment, benchmark, train, evaluate,
  does this model fit, serve a GGUF, tokens per second, is A better than B, run an agent unattended.
---

# Working on this machine

Other agents share this machine and its one GPU. Everything below is the `aletheion` command; the same operations
are MCP tools when the `aletheion` server is connected. `aletheion <command> --help` has every option.

Start with `aletheion status`: free RAM and VRAM, who holds the GPU, queued jobs, local models.

## GPU and long work: queue it

Never start GPU work directly, and don't wrap a queued job in `mlos gpu-lease`: the queue already holds that lease.

```bash
aletheion job submit --gpu --name probe --timeout 3600 -- python train.py   # prints the job id
aletheion job show 12        # state
aletheion job logs 12        # output
```

CPU jobs (without `--gpu`) can't see the GPU. Cancel only jobs you submitted. Don't pass secrets as arguments;
`--env NAME` hands over a variable's value.

## Anything you will report: record it

```bash
aletheion job submit --gpu --name base -- aletheion lab run --name base --repeat 5 --param lr=3e-4 -- python train.py
```

The ledger keeps the commit, the uncommitted diff, hardware, log and metrics. In the program, print
`metric: loss=0.25` lines and take the seed from `$ALETHEION_SEED`; without that, repeats measure nothing.

Before saying one configuration beats another:

```bash
aletheion lab compare base variant --metric loss
```

- Report n, both means, the difference and p. With fewer than 4 runs each, say that it is preliminary.
- Say how many configurations you tried. The best of 20 will look significant by chance; rerun it with new seeds.
- Failed runs are counted in the output. Mention them.
- Cite the run ids. `aletheion lab verify` checks that nothing was altered since.

## Local models

```bash
aletheion infer endpoints                                   # what is running
aletheion infer fit model.gguf --ctx 16384 --cache-type q8_0
aletheion infer serve model.gguf --ctx 16384 --cache-type q8_0
aletheion infer bench --concurrency 1,2,4 --max-tokens 128 --ignore-eos
```

`omarchy models list` has ready-made recipes; use `infer serve` for a model of your own. A server holds the GPU
lease until it stops, so GPU jobs wait behind it.

To compare inference settings, record the benchmark itself:
`aletheion lab run --name q8 --repeat 5 -- aletheion infer bench --json`, then compare `c1.decode_tok_s_p50`.
Numbers count only for the same prompt length, output length and concurrency, on an otherwise idle machine.

## Handing work to an unattended agent

```bash
aletheion sandbox --worktree try-idea --harness claude
```

It gets a new branch `agent/try-idea` in its own checkout and a separate home. It can't read SSH keys or other
repositories, push, or change git hooks. It does have network access unless you add `--no-net`. Review its branch
before merging or running it: the files it wrote are untrusted.

## Changing the system

`aletheion upgrade plan` shows what is missing; `aletheion doctor` says what is broken. Ask the user before
`upgrade apply`: it installs packages. Never install kernel or NVIDIA driver packages; Omarchy provides them.
