# scx-alas: Adaptive-Boost LAS

A Linux CPU scheduler written from scratch as a [sched_ext](https://docs.kernel.org/scheduler/sched-ext.html)
BPF program, plus a userspace loader with a feedback controller. It is a course project for CSE 506
(Operating Systems) at Stony Brook University, Fall 2026.

**Question:** can a scheduler tune its own wakeup priority online to meet an explicit wakeup-latency
target, instead of using a fixed boost that operators rarely retune?

## Policy

- **Ordering by decayed attained service (LAS).** Each task's score is its recent CPU time, halved
  every half-life `h`. The runnable task with the lowest score runs next.
- **Weights.** Running for `dt` adds `dt * 100 / weight` to the score, so nice values and cgroup
  weights give proportional CPU shares.
- **Wakeup placement.** A waking task is placed at `max(score, front - B)`, where `front` is about
  the lowest score among runnable tasks. It can jump at most `B` ahead of the queue. New tasks start
  at `front`.
- **Starvation bound.** Any task that has waited longer than `T_max` runs next, whatever its score.
- **Adaptive head start.** The BPF side records every wakeup latency into a histogram. Every 100 ms
  the loader reads the p99 and adjusts `B` with AIMD: if the smoothed p99 is above target, it adds
  a step to `B`; if it is clearly below target, it multiplies `B` by a factor below 1. Without a
  target, `B` stays fixed, which gives the ablation baseline.

```
            +---------------------- BPF (kernel) ----------------------+
 wakeup --> | enqueue: decay, place at max(s, front - B), vtime DSQ    |
            | running: record wakeup latency --> histogram map         |
            +-------------------------------------------^--------------+
                         |  read every 100 ms           | write boost_ns
                         v                              |
            +------------------- loader (userspace) -------------------+
            | p99 of window -> EWMA -> AIMD step -> clamp to [min,max] |
            +----------------------------------------------------------+
```

## Implementation notes

- **Decay without stale keys.** sched_ext vtime DSQs fix a task's key at insert time, so naive
  lazy decay would compare scores decayed to different moments. This scheduler goes the other way:
  it scales every new charge up by `m(t) = 2^((t - gen_start) / h)`, so every queued key decays by
  the same factor and comparisons stay valid. `m` comes from a 65-entry Q16 table with linear
  interpolation plus a shift. It uses only integers and passes the verifier, with relative error
  about 2e-5 ([src/decay.h](src/decay.h)).
- **Generations.** To keep keys bounded, time is split into generations of 16 half-lives. Two DSQs
  alternate by generation parity. A switch happens only once the older DSQ is empty, and is claimed
  with a single CAS. A task's score is shifted down by 16 bits for each generation it missed, when
  it is next touched.
- **Starvation scan.** At most every `T_max / 2`, one CPU walks the DSQs and moves overdue tasks
  to a FIFO urgent DSQ that dispatch serves first. The worst-case wait is about
  `1.5 * T_max + slice`.
- **Wakeup preemption.** Each CPU publishes the score of its running task. A waking task checks its
  previous CPU and one random CPU, and kicks whichever has the higher running score if the waking
  task sorts lower.
- **Measuring one application.** `--target-cgroup` gives the controller a second histogram limited
  to one cgroup. Without it, a batch job's own wakeups would dominate the system-wide p99.
- **Shared, host-tested logic.** The decay math, histogram and controller are header-only. The
  same code is compiled into the BPF program or the loader and into host unit tests.

## Status

Built and tested on a 4-vCPU arm64 VM (kernel 7.0). The fixed-B scheduler, starvation bound,
wakeup preemption and controller all work. The performance evaluation on bare-metal EC2 is in
progress. The VM numbers below are correctness checks, not performance claims:

| Check | Result |
|---|---|
| CPU-time ratio, nice 0 vs nice 5 (expected 3.06) | 2.97 (EEVDF: 3.05) |
| Max wait with `T_max` = 250 ms under 8 wakers + 1 hog on one CPU | 312 ms |
| Probe p99 wakeup latency with CPU hogs, B = 0 / 20 ms / 1 s | 510 / 54 / 25 us |
| Same at B = 20 ms without preemption; EEVDF | 18.9 ms; 958 us |
| Controller, target 150 us, median smoothed p99 over the last 5 s | 39 us (start B = 0), 11 us (start B = 1 s) |

Known limitations:

- On the VM, p99 as a function of `B` is a step: about 470 us below 0.1 ms and about 20 us above.
  No `B` puts p99 near the target, so the controller sawtooths below it. A real latency/throughput
  tradeoff has to be shown on bare metal with cache-sensitive batch work.
- Wakeup preemption can preempt lock holders. On schbench's spin locks this costs about 24%
  throughput, against about 8% for EEVDF.
- A single pair of global DSQs may become a bottleneck at high core counts.

## Requirements

- Linux with `CONFIG_SCHED_CLASS_EXT=y` and BTF (`/sys/kernel/btf/vmlinux`). Developed on 7.0.
- clang (BPF target), gcc, make, bpftool, libbpf, libelf, zlib.
- For the tests: stress-ng, hackbench (`rt-tests`), and optionally
  [schbench](https://git.kernel.org/pub/scm/linux/kernel/git/mason/schbench.git).

## Build

```sh
make            # build/scx_alas, build/probe, build/waker
make test       # host unit tests (no root, no sched_ext needed)
make vmlinux    # regenerate vmlinux.h after a kernel change
```

`vmlinux.h` is generated from the running kernel's BTF on first build and is not tracked.

## Run

```sh
sudo ./build/scx_alas                       # fixed B = 20 ms
sudo ./build/scx_alas --boost 5000          # fixed B = 5 ms
sudo ./build/scx_alas --target-us 150 \
     --target-cgroup /sys/fs/cgroup/app     # adapt B to hold the app's p99 at 150 us
```

Ctrl-C detaches the scheduler and prints totals. Main options (times in microseconds):

| Option | Default | Meaning |
|---|---|---|
| `--slice` | 20000 | time slice |
| `--half-life` | 1000000 | score half-life `h` |
| `--tmax` | 250000 | starvation bound `T_max` |
| `--boost` | 20000 | `B`, or its starting value with `--target-us` |
| `--no-preempt` | off | never preempt on wakeup |
| `--target-us` | off | p99 target; turns the controller on |
| `--target-cgroup` | all tasks | cgroup v2 directory whose wakeups the controller measures |
| `--stats-interval MS` | 1000 | per-window latency and counter line, 0 = off |
| `--csv`, `--ctl-log` | off | per-window stats and per-tick controller CSVs |

`--help` lists the controller tuning options (`--ctl-step`, `--ctl-factor`, `--ctl-low`,
`--ctl-alpha`, `--min-samples`, `--boost-min`, `--boost-max`, `--ctl-interval`).

## Tests

Host unit tests run with `make test`. The system tests load the scheduler, need root, and fail if
it is ejected or restarted:

| Script | Checks |
|---|---|
| `tests/smoke.sh` | survives hackbench and stress-ng |
| `tests/weight.sh` | CPU share follows nice weight |
| `tests/starve.sh` | the `T_max` bound holds |
| `tests/latency.sh` | wakeup histogram agrees with schbench |
| `tests/sweep_boost.sh` | latency and throughput across fixed `B`, with and without preemption, against EEVDF |
| `tests/controller.sh` | the controller meets a p99 target from both B = 0 and B = 1 s |

## Layout

```
src/scx_alas.bpf.c   BPF scheduler (struct_ops "alas")
src/scx_alas.c       loader, stats, controller loop
src/decay.h          fixed-point decay, shared with tests
src/hist.h           log-linear latency histogram, shared with tests
src/ctl.h            AIMD controller, shared with tests
tests/               unit tests, system tests, workload tools (probe, waker)
include/scx/         sched_ext headers from Linux v7.0 tools/sched_ext/include
```

## License

GPL-2.0. See [LICENSE](LICENSE).
