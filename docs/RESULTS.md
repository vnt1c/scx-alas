# scx-alas: results for the write-up

This file is the source of truth for the paper's numbers and conclusions. Every number below comes from the EC2 full run unless stated otherwise. Numbers from the development VM and the EC2 short pass are not results (see "Numbers not to use").

Paper title: **Adaptive-Boost LAS: A Self-Tuning Wakeup Scheduler Using sched_ext** (CSE 506, Fall 2026, individual project).

Research question: can a scheduler tune its own wakeup priority online to meet an explicit wakeup-latency target, instead of using a fixed clamp that operators rarely retune?

**Short answer:** partly.
- The controller does find a good operating point by itself, and on the one workload with a real tradeoff (hackbench at 96 CPUs) it beats the default fixed B.
- It does not beat a well-chosen fixed B.
- It treats its target as a ceiling, not as a budget to spend on throughput.

## 1. Setup

### Machine
- AWS c7i.metal-24xl, us-east-2c: Intel Xeon Platinum 8488C, 1 socket, 48 cores / 96 threads (SMT on), 1 NUMA node, one 105 MiB L3 (a single LLC), 188 GiB RAM.
- Ubuntu 26.04.1, kernel 7.0.0-1018-aws (`CONFIG_SCHED_CLASS_EXT=y`), performance governor on all CPUs.
- Full description: `results/ec2/full/machine_info.txt`.

### Software
- clang 21.1.8, PostgreSQL 18.6, stress-ng 0.20.01, schbench v1.0-29-g6300b8f.
- scx v1.1.4 (for scx_flash); Linux 7.0 sources (for scx_simple).
- scx_alas revision 1838ab1 for all runs. The scheduler sources (`src/`) did not change after it; later commits only touched the eval tooling and configs.

### Schedulers compared
| Config | What it is |
|---|---|
| `eevdf` | Default Linux scheduler; no sched_ext scheduler loaded |
| `simple` | scx_simple from Linux 7.0 `tools/sched_ext`: weighted vtime, one global DSQ, no wakeup preemption |
| `flash` | scx_flash from scx v1.1.4 |
| `alas-b<B>` | Our scheduler with the controller off and fixed B, in ms (0, 0.1, 0.25, 0.5, 1, 5, 20). B = 20 ms is the default. |
| `alas-nopreempt` | B = 20 ms with wakeup preemption off (`--no-preempt`) |
| `alas-ctl<T>` | Controller on with target T µs, starting at B = 20 ms. 100 and 500 for probe, probe2ms, phasechange, schbench and pgbench; 953 and 511 for mixed; 1000 and 2500 for hackbench (system-wide). |

### Method
- 5 repetitions of each workload × config. Configs are interleaved rep by rep, so slow drift affects all configs equally.
- Reported numbers are medians, with [min–max] over the repetitions.
- Each run is validated right after it finishes: every metric must be numeric, the scheduler must have stayed attached, and controller logs must be present.

| Batch | Matrix file | Runs |
|---|---|---|
| Main full run | `eval/matrix.txt` | 365 (409 min) |
| hackbench CPU-count runs and extra B values | `eval/matrix_extra.txt` | 60 |
| hackbench B sweep between 0 and 1 ms, plus ctl1000/ctl2500 | `eval/matrix_hb_boost.txt` | 25 |

All batches went into `results/ec2/full/`. Every run passed.

### Workloads
| Workload | Description |
|---|---|
| `probe` | 4 timer threads, each waking every 1 ms and doing 50 µs of work, in the target cgroup, plus `nproc` stress-ng CPU hogs. Reports wakeup-to-run latency. |
| `probe2ms` | Same as probe, with a 2 ms interval and 100 µs of work |
| `schbench` | `-m 2 -t nproc/2`, in the target cgroup |
| `kbuild` | Linux 7.0 `defconfig`, `make -j96`, from a clean output dir |
| `mixed` | kbuild outside the cgroup, plus schbench `-m 2 -t 4` and probe inside it, for 0.8 × the warm-up build time. The main interactive-vs-batch scenario. |
| `pgbench` | Select-only (`-S`), 64 clients, scale 100. The target cgroup is the PostgreSQL service cgroup. |
| `hackbench` | `-g 48` (`max(10, nproc/2)`). Reports run time. |
| `phasechange` | Probe through four 30 s phases: idle, hogs, kernel build, idle again. Tests controller convergence. |
| `weight` | Two CPU hogs, nice 0 and nice 5, pinned to one CPU. The expected CPU-time ratio is 3.057. |

CPU-count runs (8 and 32 CPUs) take whole cores offline, both SMT siblings together, and restore all CPUs after each run.

### Where the results are
- **Per run:** `results/ec2/full/<workload>/<config>[@Ncpu]/repN/`, containing `metrics.txt`, `meta.txt`, `loader.log`, `sched.csv` (1 s windows), `ctl.csv` (per 100 ms controller tick), `bpfstats.txt` and the workload logs.
- **Summaries:** `results/ec2/full/summary/`, produced by `python3 eval/summarize.py results/ec2/full`:
  - `headline.txt`: human-readable tables, the main reference.
  - `summary.csv`: median, q1, q3, min and max for every workload / config / metric.
  - `runs.csv`: one row per run.
  - `headline.csv`.
  - `settling.csv`: controller settling time per phasechange phase.

## 2. Design as built

### Policy
- **Ordering.** Tasks are ordered by decayed attained service: each task's score is its recent CPU time, halved every half-life h (1 s). The lowest score runs next.
- **Weights.** Running for dt adds `dt × 100 / weight`, so nice values give proportional shares.
- **Decay without stale keys.** Decay is lazy. Scores are stored scaled up by `m(t) = 2^((t − gen_start)/h)`. Because every task is scaled by the same factor, stored keys compare correctly at any time and dispatch-queue (DSQ) keys never go stale. This resolves the proposal's open issue about lazy decay versus DSQ ordering.
  - `m(t)` uses a Q16 table of `2^(i/64)` with linear interpolation, plus whole-half-life shifts (relative error about 2e-5).
  - To bound the key range, time is divided into generations of 16 half-lives, alternating between two vtime DSQs. Each task's score is shifted right by 16 for every generation that has passed. A generation switch waits until the older DSQ is empty.
- **Placement.**
  - New tasks start at `front`, the highest score of any task that has started running (an approximation of `s_min`).
  - A waking task is placed at `max(score, front − B)`.
  - B is given in ns of current decayed service and converted to key units as `B × m(now)`. This settles the proposal's open question about the units of B.
- **Wakeup preemption** (added; not in the proposal).
  - On a wakeup, the scheduler checks the task's previous CPU and one random allowed CPU. It kicks an idle one, or preempts the one whose running task has the higher current key, if the waking task's key is strictly lower.
  - Two guards:
    - The CPU of a sync waker is never preempted. Without this, pipe ping-pong in hackbench preempted on every message.
    - A task is protected for its first 50 µs of running (`--preempt-min`, "G"). This plays the same role as CFS wakeup granularity and EEVDF run-to-parity.
- **Starvation bound T_max** (250 ms).
  - At most every T_max/2, one CPU scans both DSQs (up to 1024 tasks each) and moves overdue tasks to a FIFO URGENT DSQ, which is served first.
  - Worst-case wait is about 1.5 × T_max + slice ≈ 395 ms.
- **Slice:** 20 ms.

### Measurement inside the scheduler
- A histogram of runnable-to-running latency: 170 log-linear buckets, 12.5% resolution.
- A second histogram records only tasks whose cgroup equals `--target-cgroup`.

### Controller
In userspace; every 100 ms it reads the histogram:
- If there are fewer than 200 samples, it waits. After 1 s without enough samples it holds ("sparse").
- Otherwise it updates an EWMA (α = 0.5) of the window's p99:
  - smoothed p99 > T: B += 5 ms
  - smoothed p99 < 0.8 × T: B ×= 0.9
  - otherwise: hold
- B is clamped to [0, 1 s].

With the controller off, B stays constant (the built-in ablation).

### Size
About 1600 lines of C:

| File | Lines |
|---|---|
| `src/scx_alas.bpf.c` (BPF) | 594 |
| `src/scx_alas.c` (loader and controller driver) | 709 |
| `src/ctl.h`, `decay.h`, `hist.h`, `scx_alas.h` | 286 combined |

Host unit tests: `test_decay`, `test_hist`, `test_ctl`.

### Deviations from the proposal (the paper needs a section on these)
1. **cgroup weights narrowed to nice only.** `p->scx.weight` comes from nice; `cpu.weight` would need the sched_ext cgroup callbacks and per-cgroup accounting. Listed as future work.
2. **Wakeup preemption added**, with the sync-waker exclusion and the 50 µs minimum run.
3. **AIMD dead band.** The proposal shrinks B whenever p99 ≤ target. As built, B shrinks only below 0.8 × target, with an EWMA and a minimum sample count. This addresses the proposal's open issues 3 and 4.
4. **Targeted p99 measurement.** The controller follows the p99 of one cgroup, not the whole system (open issue 5), because in mixed the system-wide p99 is dominated by the build.
5. **Per-LLC DSQs dropped.** Instead, dispatch cost is measured at 8, 32 and 96 CPUs. The test machine has a single LLC anyway, so per-LLC queues would not have sharded anything.

## 3. Units and measurement caveats (state these in the paper)
- **Two latency measures.**
  - "sched p99" is runnable-to-running latency, recorded by the scheduler. `--target-us` is compared against this.
  - "own p99" is the workload's end-to-end figure. It also includes timer interrupt delivery and idle exit, which happen before the task is runnable.

  | Workload | own p99 ÷ sched p99 |
  |---|---|
  | probe / probe2ms, B ≥ 1 ms | ~1.6× (sched 16–18 µs vs probe 26–29 µs) |
  | probe / probe2ms, B = 0 | ~1.0× |
  | schbench | ~2× |
  | mixed, schbench | 0.8–1.8× |
  | phasechange idle phases | 6.3× (sched ~1 µs) |

  Source: the "scheduler-measured vs workload-measured" tables in `headline.txt`.
- **Per-window p99 versus whole-run p99.** The controller acts on per-window p99, which is higher than the pooled whole-run p99. Targets must be picked from the per-window distribution.
  - Example, mixed at B = 20 ms: whole-run p99 is 398 µs, but the per-window median is 500 µs and p90 is 542 µs.
  - This is why ctl511 failed (section 4.1).
- **`bpf ns/dispatch`** is the dispatch callback's own run time per call (from BPF run_time_ns / run_cnt). It includes spinning on the global DSQ lock inside kfuncs.
- **"median B" and "% ticks > target"** are taken over acting ticks only (wait and sparse ticks excluded). The final value of B in the loader log comes after the workload has stopped and is not representative.
- **The pgbench idle-CPU difference** (section 4.3) is explained by a hypothesis, not a measurement.
- **hackbench reports only run time.** Its latency numbers are the scheduler's system-wide wakeup p99.

## 4. Results by hypothesis

### 4.1 H1, mixed build + schbench: "adaptive holds p99 near target while keeping build time within a few percent of the best fixed B"
| config | schbench p99 µs | probe p99 µs | sched p99 µs (target cgroup) | build s | median B | % ticks > target |
|---|---|---|---|---|---|---|
| eevdf | 3004 | 536 | – | 55.2 | – | – |
| simple | 769 | 876 | – | 55.8 | – | – |
| flash | 557 | 904 | – | 65.8 | – | – |
| alas-nopreempt | 709 | 928 | 896 | 55.5 | – | – |
| alas-b0 | 1046 | 1384 | 1081 | 56.3 | – | – |
| alas-b0.1 | 1038 | 1199 | 990 | 56.3 | – | – |
| alas-b1 | 751 | 373 | 507 | 56.3 | – | – |
| alas-b5 | 721 | 174 | 401 | 56.4 | – | – |
| alas-b20 | 713 | 164 | 398 | 56.5 | – | – |
| alas-ctl953 | 747 | 345 | 492 | 56.3 | 1.15 ms | 2.85% |
| alas-ctl511 | 725 | 184 | 410 | 56.3 | 305 ms | 41.6% |

- **Verdict: supported for a feasible target, but the test is weak.**
  - ctl953 kept 97% of ticks under target, at B ≈ 1.15 ms: it found the knee between B = 0.1 ms (990 µs) and 1 ms (507 µs).
  - Build time is flat across all B (56.3–56.5 s), so "within a few percent of the best fixed B" holds trivially.
  - Because B costs nothing here, a large fixed B (b20) is at least as good on every metric. In mixed the controller has nothing to trade.
- **ctl511 shows the per-window caveat.**
  - The target was picked from pooled whole-run p99 (398 µs at b20). But 511 µs sits on the per-window plateau: at b5/b20 the median window is about 500 µs and about 39% of windows exceed 511.
  - So AIMD keeps adding B (median 305 ms). The per-window feasibility floor is 545 µs (p90 at B = 5 ms).
  - `summarize.py` now proposes targets from per-window p99 (it would propose 1157 and 614 µs and flag 511). The runs used 953 and 511, chosen with the earlier pooled method from the pilot `results/ec2/ec2pilot`.
- **Against the baselines:**
  - schbench p99 is about 4× lower than EEVDF's (713 vs 3004 µs) at a +2.4% build time cost.
  - flash has lower schbench p99 (557 µs) but builds 19% slower.
  - B mainly helps the probe (164 µs at b20 vs 1384 at b0; EEVDF 536). schbench p99 changes only 1.5× across B.

### 4.2 H2, phasechange: "under a mid-run load change, adaptive beats any single fixed B"
Probe p99 (µs, own) per phase:

| config | idle | hogs | build | idle2 | median B | % ticks > target |
|---|---|---|---|---|---|---|
| eevdf | 5.6 | 5.5 | 247 | 5.6 | – | – |
| simple | 5.9 | 1130 | 899 | 5.9 | – | – |
| flash | 6.0 | 966 | 1028 | 6.0 | – | – |
| alas-b0 | 6.3 | 324 | 298 | 6.3 | – | – |
| alas-b1 | 6.2 | 28.4 | 177 | 6.3 | – | – |
| alas-b20 | 6.3 | 27.4 | 180 | 6.2 | – | – |
| alas-ctl100 | 6.3 | 28.3 | 192 | 6.2 | 498 µs | 18.8% |
| alas-ctl500 | 6.3 | 322 | 299 | 6.3 | 0 | 0.67% |

- **Verdict: not supported.**
  - The controller matches the best fixed B but does not beat it, because a large fixed B has no latency cost on this curve: higher B is never worse.
  - ctl500's target is above the B = 0 plateau, so it correctly drives B to 0 and behaves like b0.
  - ctl100's ticks above target fall in the build phase, where sched p99 is 143–167 µs at every B, so the target cannot be met there.
- **Settling** (ctl100, time after each phase starts until smoothed p99 ≤ target for 1 s): idle 0.13 s, hogs 0.30 s, build 0.14 s, idle2 0.20 s (`settling.csv`).
- **Against EEVDF:** EEVDF wins in the hogs phase (5.5 vs 27 µs). alas wins in the build phase (177–192 vs 247 µs).

### 4.3 H3: "throughput may regress slightly vs EEVDF with a tight target"
| Workload | EEVDF | alas | Change | Others |
|---|---|---|---|---|
| kbuild time | 53.0 s | 53.4–53.5 s | +0.8% | nopreempt 53.0, simple 53.3, flash 59.8 |
| mixed build time | 55.2 s | 56.3–56.5 s | +2.2% | – |
| pgbench TPS | 1.30M | 1.18M | −9% | B, preemption and the controller make no difference; simple 1.21M, flash 0.96M |
| hackbench, 96 CPUs | 1.21 s | b20 73.9 s (61×); nopreempt 6.97 s (5.8×) | | simple 7.73 s, flash 5.43 s |

**Verdict:** holds for kernel builds; a moderate regression on pgbench; a severe one on hackbench at 96 CPUs (section 5).

**pgbench idle CPU** (scx configs about 47% idle vs EEVDF 40%) is not a work-conservation gap:
- In alas-b20 nearly all wakeups (9.19M of 9.19M in the short pass) were dispatched directly to an idle CPU chosen by `scx_bpf_select_cpu_dfl`, and only about 500 enqueues reached the global DSQ.
- **Hypothesis, not measured:** wakeups land on a different idle CPU, paying idle-exit and cache-migration costs, where EEVDF's wake-affine logic keeps the backend near its client. scx_simple uses the same idle selection and shows the same idle percentage.
- A same-method comparison would need kernel `run_delay` (schedstat) or migration counts for both schedulers.

### 4.4 H4, per-LLC phase reduces dispatch overhead at high core counts
**Not implemented.** The machine has a single LLC, so per-LLC queues would equal the one global queue; sharding would need per-core or per-CPU queues.

Dispatch cost per call against CPU count (hackbench):

| config | 8 CPUs | 32 CPUs | 96 CPUs |
|---|---|---|---|
| alas-nopreempt | 1.8 µs | 12.6 µs | 61.5–67 µs |
| simple | 1.7 µs | 13.0 µs | 60.5–63 µs |
| alas-b20 | 3.1 µs | 23.9 µs | 89 µs |

hackbench time against CPU count (10 / 16 / 48 groups):

| config | 8 CPUs | 32 CPUs | 96 CPUs |
|---|---|---|---|
| EEVDF | 1.76 s | 0.93 s | 1.14 s |
| alas-nopreempt | 1.73 s | 1.54 s | 6.7–7.0 s |
| simple | 1.70 s | 1.58 s | 7.7–8.0 s |
| alas-b20 | 4.1 s | 16.7 s | 74 s |

- The single-queue design is at parity with EEVDF at 8 CPUs, 1.6× slower at 32 and about 6× at 96, even without preemption. scx_simple, also a single global DSQ, matches alas-nopreempt.
- At 96 CPUs the dispatch callback takes about 39% of all CPU time (nopreempt) and about 50% (b20).
- kbuild dispatch: alas 23 µs vs nopreempt 5.0 µs.

This answers the proposal's "a single global DSQ may bottleneck at 64+ CPUs": it does, and it starts by 32.

### 4.5 Other metrics
**Wakeup latency against baselines** (own p99, µs):

| Workload | EEVDF | alas (B ≥ 1 ms) | simple | flash |
|---|---|---|---|---|
| probe | 5.4 | 26 | 866 | 950 |
| probe2ms | 6.0 | 28.7–29.7 | 631 | 985 |
| schbench alone | 257 | 19 | 15 | 20 |

- On probe and probe2ms, alas at B = 0 / 0.1 ms is 326–631 µs and nopreempt is 945 / 660 µs. EEVDF beats alas on timer-driven probes against CPU hogs. alas beats the two sched_ext baselines by 30×, mainly because of wakeup preemption.
- On schbench alone, every sched_ext scheduler beats EEVDF by about 13×.

**p50 / p99 / p99.9:**
- Probe p99.9 at B ≥ 1 ms is 28–31 µs.
- EEVDF's p99.9 is bimodal: about 7 µs in most reps and about 2 ms in some (probe reps 2 and 5, probe2ms rep 3).
- Full table: "probe settings side by side" in `headline.txt`.

**Max observed wait (starvation bound):**

| Workload | Max wait |
|---|---|
| probe / probe2ms | 21–26 ms |
| mixed | 27–42 ms |
| phasechange | 106–145 ms |
| hackbench (96 CPUs) | 240–380 ms, up to 379.6 ms |

All are within the ~395 ms bound.
- T_max rescues are frequent only in hackbench with preemption off (about 8500 per run); with preemption at B ≥ 1 ms there are 0–7.
- **Rescues reflect the slowdown, they don't cause it.** The scan runs at most every 125 ms. A short-pass recheck with T_max 50 vs 250 ms on the VM did not change hackbench time.

**CPU share against weight (nice 0 vs nice 5; expected 3.057):**

| | Ratio |
|---|---|
| alas | 2.98 (−2.5%) |
| EEVDF | 3.06 |
| flash | 3.03 |
| simple | 1.24 |

Matching the expected ratio needs the keep-`prev` path in dispatch; without it the VM measured 1.46.

**Scheduler overhead per dispatch:** see 4.4; per workload in the `bpf ns/dispatch` column of `headline.txt`.

**B settling time after a load change:** 0.13–0.39 s (section 4.2).

## 5. hackbench at 96 CPUs: the one real latency/throughput tradeoff
hackbench at 96 CPUs is the one workload where B has a real cost, so it is the main test of the controller. Values are medians of 5.

| B | hackbench s | sched p99 (whole run) | per-1 s-window p99, p10 / median / p90 | wakeups |
|---|---|---|---|---|
| 0 | 12.4 | 9.8 ms | 3.4 / 8.7 / 11.1 ms | 5.1M |
| 0.1 ms | 21.1 | 5.5 ms | 0.42 / 1.2 / 10.2 ms | 9.4M |
| 0.25 ms | 28.1 | 2.7 ms | 0.42 / 0.48 / 9.8 ms | 13.2M |
| 0.5 ms | 40.3 | 544 µs | 0.42 / 0.45 / 7.3 ms | 19.2M |
| 1 ms | 65.0 | 445 µs | 418 / 446 / 477 µs | 29.0M |
| 20 ms | 73.9 | 448 µs | 430 / 438 / 465 µs | 33.9M |
| ctl2500 | 49.9 [47.9–55.4] | 476 µs | 0.42 / 0.45 / 2.7 ms | 21.3M |
| ctl1000 | 56.2 [52.1–62.4] | 458 µs | 0.42 / 0.45 / 1.1 ms | 24.2M |
| ctl100 | 71.4 | 448 µs | – | – |

For reference: alas-nopreempt 6.97 s (sched p99 7.3 ms, p99.9 163 ms, ~8500 T_max rescues); EEVDF 1.21 s.

**Mechanism: B multiplies preemption-driven wakeups and dispatches.**

| B | preempt kicks | dispatch calls |
|---|---|---|
| 0 | 1.36M | 5.9M |
| 1 ms | 8.3M | 34M |
| 20 ms | 9.7M | 39.8M |
| nopreempt | – | 4.0M |

Each dispatch costs about 85–92 µs at 96 CPUs because they all contend for the single queue. A larger B lets a woken task sort below the running one more often, which causes more preemptions.

**Shape of the curve:**
- Latency has nearly saturated by B ≈ 0.5–1 ms; run time keeps rising up to 20 ms.
- Between 0.1 and 0.5 ms the per-window p99 is bimodal: each window is either about 0.45 ms or about 7–10 ms. Larger B makes the bad windows rarer.
- This is a different curve from the probe, which has a single step between B = 0.1 and 1 ms with no throughput cost.

**Controllers** (system-wide targets, starting at B = 20 ms):

| | median B (range over reps) | B p10–p90 | % ticks > target |
|---|---|---|---|
| ctl1000 | 3.3 ms (2.1–4.7) | ~0.3–19 ms | 9.7% (7.5–11.3) |
| ctl2500 | 2.7 ms (2.2–2.9) | ~0.3–12 ms | 7.8% (6.9–8.1) |

- **Where they land:** both fall between b0.5 and b1 in time and match b1/b20 in latency.
  - They get b1's p99 in 14–23% less time, and the default B = 20 ms's p99 in 24–33% less time.
  - They lie on, or slightly inside, a straight line between the b0.5 and b1 points (within noise).
- **They don't spend their target.** p99 ends 2–5× below target.
  - A fixed B that just meets each target would take roughly 28–40 s: about 0.25 ms for 2500 µs and 0.4–0.5 ms for 1000 µs.
  - The target value barely matters: 1000 vs 2500 µs gives 56 vs 50 s.
- **Why:**
  - The +5 ms additive step is about 10× the knee (~0.5 ms), so every step up overshoots to B ≈ 10–20 ms, and decaying back at ×0.9 per tick takes many ticks.
  - At small B, the bimodal bad windows trigger new steps up.
  - The AIMD parameters were tuned on the VM, where latency changed in one sharp step and large B was free.
- **ctl100** (target unreachable: system-wide per-tick p99 never drops below ~430 µs) is above target 100% of the time with B pinned at 1 s, i.e. pure decayed LAS. At B = 1 s, `front − B` < 0, so placement never clamps.

## 6. Conclusion about the adaptive controller (for the paper)
1. **It works as a regulator.**
   - On every workload with a feasible target it settles within 0.1–0.4 s and keeps 90–97% of ticks under target: probe 2.8%, probe2ms 3–5%, mixed ctl953 2.85%, hackbench 8–10% of ticks above.
   - It tracks the knee of the latency curve without being told where the knee is: B ≈ 1 ms in mixed, 0.5–2 ms on the probes, a few ms on hackbench.
2. **It only adds value when B has a cost.**
   - On probe, probe2ms, phasechange and mixed, a large B has no throughput or latency cost, so a large fixed B is as good as the controller. H2 ("beats any single fixed B") is not supported.
   - Of the workloads measured, only hackbench at 96 CPUs has a real tradeoff. There B buys about 20× lower wakeup p99 for up to 6× the run time.
3. **Where B has a cost, it beats the default but not the best fixed B.**
   - Untuned, it reached the latency of B = 1–20 ms in 14–33% less time, which supports the research question in a qualified way.
   - It did not trade latency up toward its target to win back throughput: B = 0.5 ms is faster (40 s vs 50–56 s) at slightly higher p99 (544 vs 458–476 µs), and a fixed B tuned to each target would have been faster still.
4. **The limit comes from the AIMD design, not the idea.**
   - The fixed additive step is too coarse for a knee around 0.5 ms, and per-window p99 is bimodal near the knee.
   - Future work:
     - an increase step proportional to B (or a much smaller one);
     - acting on the fraction of bad windows rather than a smoothed p99;
     - picking targets from the per-window distribution (the ctl511 lesson).
5. **Units matter.**
   - The target is in scheduler units (runnable-to-running). The application sees about 1.6–2× more on probe and schbench, and much more when idle-exit cost dominates.
   - A target that is unreachable in scheduler units drives B to its maximum (ctl100 on hackbench, ctl511 on mixed).
   - An operator needs the per-window feasibility floor to choose a target.
6. **Scalability dominates throughput at 96 CPUs.** The single global queue costs about 6× EEVDF even without preemption, and preemption scaled by B makes it worse. Per-core sharding, not per-LLC, is the next step on this machine.

## 7. Limitations and future work
- cgroup `cpu.weight` (needs the sched_ext cgroup callbacks and per-cgroup accounting).
- Sharded queues: per-core or per-CPU, with stealing. Per-LLC queues would not help on a single-LLC machine.
- Controller: an increase step scaled to B, smaller steps, control on the fraction of bad windows, and an operator tool that reports the per-window feasibility floor.
- Wake placement for pgbench (wake-affine style), and confirming the pgbench hypothesis with `run_delay` / migration counts for both schedulers.
- A preemption margin, or a G that scales with load: G = 50 µs was the best of 0–1000 µs on the VM, but no value met both hackbench and probe goals there. G ≥ 250 µs breaks the probe, because frequent wakers keep resetting the hog's protected window.
- One machine type; 5 reps; short workload durations (60–120 s).

## 8. Numbers not to use in the paper
- **sched-vm numbers** (4 vCPU arm64 VM): `results/vmfull` and any other "VM" or "short" figures. Use them only to describe design-time choices: the G sweep, the sync-waker fix, and the hackbench diagnosis at 4 CPUs.
- **The EC2 short pass** (`results/ec2/ec2short`, 5 s runs, tinyconfig): mixed and kbuild were uncontended there.
- **The mixed pilot** (`results/ec2/ec2pilot`): used only to pick the mixed targets.
- **Probe numbers from before the timer-slack setting** (VM only). The EC2 runs postdate it.
- **"final B"** in loader logs: it is taken after the workload ends.
- **The early sweep_boost result** "beats EEVDF 10–40×" on the probe: it depended on the configuration (2 ms / 100 µs on the VM).
- **`summarize.py`'s proposed mixed targets** (1157 / 614 µs): they were computed after the full run. The runs used 953 / 511.

## 9. Plots (`results/ec2/full/summary/`)
These PNGs are not tracked in git; `python3 eval/summarize.py results/ec2/full` regenerates them from the raw runs. The paper figures (PDF) are tracked in `results/ec2/full/figures/` and come from `eval/figures.py` and `eval/fig_arch.py`.

| File | Shows |
|---|---|
| `tradeoff_mixed_schbench.png`, `tradeoff_mixed_probe.png` | mixed: latency p99 vs build time per config (the fixed-B curve with the controller points) |
| `sch_p99_us_mixed.png`, `sch_p99_us_schbench.png` | schbench p99 per config |
| `probe_p99_us_probe.png`, `probe_p99_us_probe2ms.png` | probe p99 per config |
| `pc_build_p99_us_phasechange.png` | phasechange build-phase probe p99 |
| `phasechange_alas-ctl100.png`, `phasechange_alas-ctl500.png` | B and p99 over time across the four phases |
| `build_secs_kbuild.png` | kbuild time |
| `pg_tps_pgbench.png` | pgbench TPS |
| `hackbench_secs_hackbench.png` | hackbench time per config |
| `dispatch_vs_cpus.png` | dispatch ns vs CPU count |
| `share_ratio_weight.png` | nice share ratio |

There is no plot yet of the hackbench B sweep (time and p99 against B, with ctl1000 / ctl2500 marked). It would be the key figure for section 5; the data is in `summary.csv` (workload `hackbench`).
