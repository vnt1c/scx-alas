# scx-alas: Adaptive-Boost LAS

A Linux CPU scheduler written from scratch as a [sched_ext](https://docs.kernel.org/scheduler/sched-ext.html)
BPF program, with a userspace controller that tunes its wakeup priority online to meet a p99
wakeup-latency target. Course project for CSE 506 (Operating Systems), Stony Brook University, Fall 2026.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="results/ec2/full/figures/fig_arch_dark.png">
  <img alt="Architecture of scx_alas" src="results/ec2/full/figures/fig_arch.png">
</picture>

## How it works

- **Ordering.** Each task's score is its CPU time, decayed with a 1 s half-life. The runnable task with
  the lowest score runs next (decayed least attained service). Nice values give proportional shares.
- **Head start `B`.** A waking task is placed at `max(score, front - B)`, at most `B` ahead of the
  queue, and may preempt a running task with a higher score.
- **Controller.** The BPF side records runnable-to-running latency in a histogram, optionally for one
  cgroup only. Every 100 ms the loader reads the p99 and adjusts `B` with AIMD. Without a target, `B`
  stays fixed.
- **Stable queue keys.** sched_ext fixes a task's queue key at insertion, so scores use forward decay:
  new charges are scaled up instead of old scores scaled down, and queued keys never go stale.
- **Starvation bound.** Tasks waiting longer than `T_max` (250 ms) move to an urgent queue.

## Results

On a 96-CPU EC2 c7i.metal-24xl (Linux 7.0), 5 runs per configuration, compared with EEVDF,
scx_simple, scx_flash and fixed values of `B`:

- The controller settles within 0.4 s of a load change and keeps 90–97% of 100 ms intervals under a
  feasible target, without being told where the right `B` is.
- On most workloads a large fixed `B` costs nothing, so the controller matches it but cannot beat it.
- On hackbench at 96 CPUs, `B` trades throughput for latency. The controller reaches the default
  setting's latency in 24–33% less time, but not as fast as a hand-tuned `B`: its 5 ms step is too
  coarse.
- The single shared queue is the main scaling cost: at parity with EEVDF at 8 CPUs, about 6×
  slower on hackbench at 96.

Full numbers and verdicts: [docs/RESULTS.md](docs/RESULTS.md).
Summaries: [results/ec2/full/summary/](results/ec2/full/summary/).

## Build and run

Needs Linux with `CONFIG_SCHED_CLASS_EXT=y` and BTF, clang, gcc, make, bpftool, libbpf, libelf, zlib.

```sh
make               # build/scx_alas, plus the probe and waker test tools
make test          # host unit tests, no root needed

sudo ./build/scx_alas                          # fixed B = 20 ms
sudo ./build/scx_alas --target-us 500 \
     --target-cgroup /sys/fs/cgroup/app        # adapt B to hold the app's p99 under 500 us
```

`vmlinux.h` is generated from the running kernel on first build (`make vmlinux` regenerates it).
Ctrl-C detaches the scheduler. `--help` lists all options. Times are in microseconds.

## Reproducing the evaluation

```sh
eval/setup/ec2_setup.sh                        # packages, kernel source, baselines, sanity tests
eval/run.sh --plan --rate 4.284                # list runs, estimated hours and cost
sudo eval/run.sh                               # full matrix, 5 reps -> results/full/
python3 eval/summarize.py results/full         # CSV summaries and plots
python3 eval/figures.py results/full           # paper figures
```

Resumable, and validates each run as it finishes. Instance choice and costs are in
[eval/EC2_GUIDE.md](eval/EC2_GUIDE.md). The raw runs behind `results/ec2/full/` (31 MB) are not
in the repository.

## Tests

`make test` runs the host unit tests for the decay math, histogram and controller. The system
tests need root and fail if the scheduler is ejected:

| Script | Checks |
|---|---|
| `tests/smoke.sh` | survives hackbench and stress-ng |
| `tests/weight.sh` | CPU share follows nice weight |
| `tests/starve.sh` | the `T_max` bound holds |
| `tests/latency.sh` | the latency histogram agrees with schbench |
| `tests/controller.sh` | the controller meets a p99 target starting from B = 0 and B = 1 s |

## Layout

```
src/           BPF scheduler, loader, and shared headers (decay, histogram, controller)
tests/         unit tests, system tests, workload tools (probe, waker)
eval/          evaluation harness: run.sh, configs, workloads, summaries, figures
eval/sweeps/   design-time parameter sweeps (B, preemption guard)
results/       EC2 summaries and paper figures
docs/          RESULTS.md
include/       sched_ext headers from Linux v7.0
```

## License

GPL-2.0. See [LICENSE](LICENSE).
