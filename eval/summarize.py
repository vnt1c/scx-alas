import argparse
import csv
import re
import statistics
import sys
from pathlib import Path

NUM = re.compile(r"(\w+)=([0-9]+(?:\.[0-9]+)?)(?=\s|$)")

HEADLINE = [
    ("bt_p50_us", "wake p50 us"),
    ("bt_p99_us", "wake p99 us"),
    ("bt_p999_us", "wake p99.9 us"),
    ("bt_max_us", "max wake us"),
    ("idle_pct", "idle %"),
    ("sched_max_wait_us", "max queue wait us"),
    ("sch_p99_us", "schbench p99 us"),
    ("probe_p99_us", "probe p99 us"),
    ("pc_idle_p99_us", "idle p99 us"),
    ("pc_hogs_p99_us", "hogs p99 us"),
    ("pc_build_p99_us", "build p99 us"),
    ("pc_idle2_p99_us", "idle2 p99 us"),
    ("pg_lat_ms", "pgbench lat ms"),
    ("build_secs", "build s"),
    ("pg_tps", "pgbench tps"),
    ("hackbench_secs", "hackbench s"),
    ("share_ratio", "nice share ratio"),
    ("bpf_ns_dispatch", "bpf ns/dispatch"),
    ("ctl_median_boost_us", "median B us"),
    ("ctl_above_pct", "% ticks > target"),
    ("sched_nr_urgent", "T_max rescues"),
]

PRIMARY = {
    "probe": ("probe_p99_us", "probe p99 wakeup latency, 1 ms / 50 us (us)", True),
    "probe2ms": ("probe_p99_us", "probe p99 wakeup latency, 2 ms / 100 us (us)", True),
    "schbench": ("sch_p99_us", "schbench p99 wakeup latency (us)", True),
    "mixed": ("sch_p99_us", "schbench p99 wakeup latency (us)", True),
    "phasechange": ("pc_build_p99_us", "probe p99 during build phase (us)", True),
    "pgbench": ("pg_tps", "pgbench TPS", False),
    "kbuild": ("build_secs", "kernel build time (s)", False),
    "hackbench": ("hackbench_secs", "hackbench time (s)", True),
    "weight": ("share_ratio", "nice 0 / nice 5 CPU share (expected 3.06)", False),
}

LOADER_PREFIX = {
    "scx_alas: total ": "sched_",
    "scx_alas: target ": "sched_",
    "scx_alas: gen_switches": "sched_",
    "scx_alas: ctl ": "ctl_",
}


def read_kv(path):
    out = {}
    if not path.exists():
        return out
    for line in path.read_text().splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def loader_metrics(path):
    out = {}
    if not path.exists():
        return out
    for line in path.read_text().splitlines():
        for prefix, tag in LOADER_PREFIX.items():
            if line.startswith(prefix):
                for k, v in NUM.findall(line):
                    out[tag + k] = float(v)
        m = re.match(r"scx_alas: start_epoch=([0-9.]+)", line)
        if m:
            out["start_epoch"] = float(m.group(1))
    return out


def read_ctl(path):
    rows = []
    if not path.exists():
        return rows
    with path.open() as f:
        for r in csv.DictReader(f):
            rows.append({"t": float(r["time_s"]), "smoothed": float(r["smoothed_p99_us"]),
                         "boost": float(r["boost_us"]), "action": r["action"]})
    return rows


def read_phases(path):
    phases = []
    if not path.exists():
        return phases
    for line in path.read_text().splitlines():
        name, t = line.split()
        phases.append((name, float(t)))
    return phases


def settling(ctl, phases, start_epoch, target, hold=1.0):
    out = {}
    for i, (name, t0) in enumerate(phases[:-1]):
        t_end = phases[i + 1][1]
        rel0, rel1 = t0 - start_epoch, t_end - start_epoch
        rows = [r for r in ctl if rel0 <= r["t"] < rel1 and r["action"] not in ("wait", "sparse")]
        settle = None
        for j, r in enumerate(rows):
            window = [x for x in rows[j:] if x["t"] < r["t"] + hold]
            if window and window[-1]["t"] - r["t"] >= hold * 0.8 and all(
                    x["smoothed"] <= target for x in window):
                settle = r["t"] - rel0
                break
        out[name] = {"settle_s": settle, "final_boost_us": rows[-1]["boost"] if rows else None}
    return out


OWN = {
    "probe": [("probe_p99_us", "probe p99")],
    "probe2ms": [("probe_p99_us", "probe p99")],
    "schbench": [("sch_p99_us", "schbench p99")],
    "mixed": [("sch_p99_us", "schbench p99"), ("probe_p99_us", "probe p99")],
    "pgbench": [("pg_lat_ms", "pgbench avg ms (no p99)")],
}

PHASES = ["idle", "hogs", "build", "idle2"]


def cfg_target(cfg):
    f = Path(__file__).parent / "configs" / (cfg.split("@")[0] + ".conf")
    m = re.search(r"^TARGET_US=([0-9.]+)", f.read_text(), re.M) if f.exists() else None
    return float(m.group(1)) if m else None


def sched_phase_p99(path, phases, start_epoch):
    out = {}
    if not path.exists():
        return out
    with path.open() as f:
        rows = [(float(r["time_s"]), int(r["target_samples"]), float(r["target_p99_us"]))
                for r in csv.DictReader(f) if "target_samples" in r]
    for i, (name, t0) in enumerate(phases[:-1]):
        rel0, rel1 = t0 - start_epoch, phases[i + 1][1] - start_epoch
        vals = [p for t, n, p in rows if rel0 < t <= rel1 and n > 0]
        if vals:
            out[name] = statistics.median(vals)
    return out


WIN_MIN_SAMPLES = 200


def window_p99s(path):
    if not path.exists():
        return []
    with path.open() as f:
        return [float(r["target_p99_us"]) for r in csv.DictReader(f)
                if r.get("target_samples") and int(r["target_samples"]) >= WIN_MIN_SAMPLES]


def ctl_activity(ctl, target):
    acting = [r for r in ctl if r["action"] not in ("wait", "sparse")]
    if not acting:
        return {}
    return {"ctl_median_boost_us": statistics.median(r["boost"] for r in acting),
            "ctl_above_pct": 100.0 * sum(r["smoothed"] > target for r in acting) / len(acting),
            "ctl_acting_ticks": len(acting)}


def collect(root):
    runs = []
    for mpath in sorted(root.glob("*/*/rep*/metrics.txt")):
        d = mpath.parent
        if not (d / "DONE").exists():
            continue
        meta = read_kv(d / "meta.txt")
        m = {k: float(v) for k, v in read_kv(mpath).items() if NUM.fullmatch(f"{k}={v}")}
        m.update(loader_metrics(d / "loader.log"))
        run = {"workload": meta.get("workload", d.parent.parent.name),
               "config": d.parent.name, "rep": int(meta.get("rep", 0)),
               "ncpu": int(meta.get("ncpu", 0)), "metrics": m, "dir": d}
        target = cfg_target(d.parent.name)
        if target and (d / "ctl.csv").exists():
            m.update(ctl_activity(read_ctl(d / "ctl.csv"), target))
        run["win_tp99"] = window_p99s(d / "sched.csv")
        if run["win_tp99"]:
            m["sched_win_tp99_us"] = statistics.median(run["win_tp99"])
        if run["workload"] == "phasechange" and "start_epoch" in m:
            for phase, v in sched_phase_p99(d / "sched.csv", read_phases(d / "phases.txt"),
                                            m["start_epoch"]).items():
                m[f"sched_pc_{phase}_tp99_us"] = v
        if run["workload"] == "phasechange" and target and "start_epoch" in m:
            ctl = read_ctl(d / "ctl.csv")
            res = settling(ctl, read_phases(d / "phases.txt"), m["start_epoch"], target)
            for phase, r in res.items():
                if r["settle_s"] is not None:
                    m[f"settle_{phase}_s"] = r["settle_s"]
                if r["final_boost_us"] is not None:
                    m[f"boost_end_{phase}_us"] = r["final_boost_us"]
            run["ctl"] = ctl
            run["phases"] = read_phases(d / "phases.txt")
        runs.append(run)
    return runs


def stats(vals):
    vals = sorted(vals)
    q1, q3 = (statistics.quantiles(vals, n=4)[0], statistics.quantiles(vals, n=4)[2]) if len(vals) > 1 else (vals[0], vals[0])
    return {"n": len(vals), "median": statistics.median(vals), "q1": q1, "q3": q3,
            "min": vals[0], "max": vals[-1]}


def group(runs):
    groups = {}
    for r in runs:
        groups.setdefault((r["workload"], r["config"]), []).append(r)
    return groups


def write_csvs(runs, out):
    keys = sorted({k for r in runs for k in r["metrics"]})
    with (out / "runs.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["workload", "config", "ncpu", "rep"] + keys)
        for r in runs:
            w.writerow([r["workload"], r["config"], r["ncpu"], r["rep"]] +
                       [r["metrics"].get(k, "") for k in keys])
    summary = {}
    with (out / "summary.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["workload", "config", "metric", "n", "median", "q1", "q3", "min", "max"])
        for (wl, cfg), rs in sorted(group(runs).items()):
            for k in keys:
                vals = [r["metrics"][k] for r in rs if k in r["metrics"]]
                if not vals:
                    continue
                s = stats(vals)
                summary[(wl, cfg, k)] = s
                w.writerow([wl, cfg, k, s["n"]] + [f"{s[x]:.3f}" for x in ("median", "q1", "q3", "min", "max")])
    return summary


def num(v):
    return f"{v:.0f}" if abs(v) >= 100 else f"{v:.3g}"


def fmt(s):
    if s is None:
        return "-"
    txt = num(s["median"])
    if s["n"] > 1:
        txt += f" [{num(s['min'])}-{num(s['max'])}]"
    return txt


def write_headline(runs, summary, out):
    cols = [(k, label) for k, label in HEADLINE if any(k == kk for (_, _, kk) in summary)]
    settle_keys = sorted({k for (_, _, k) in summary if k.startswith("settle_")})
    cols += [(k, k.replace("_", " ")) for k in settle_keys]
    lines = []
    with (out / "headline.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["workload", "config", "n"] + [label for _, label in cols])
        for (wl, cfg), rs in sorted(group(runs).items()):
            row = [summary.get((wl, cfg, k)) for k, _ in cols]
            w.writerow([wl, cfg, len(rs)] + ["" if s is None else f"{s['median']:.3f}" for s in row])
    for wl in sorted({r["workload"] for r in runs}):
        present = [(k, label) for k, label in cols
                   if any((wl, c, k) in summary for c in {r["config"] for r in runs if r["workload"] == wl})]
        cfgs = sorted({r["config"] for r in runs if r["workload"] == wl})
        lines.append(f"\n== {wl}  (median [min-max] over repeats)")
        header = ["config"] + [label for _, label in present]
        table = [header] + [[c] + [fmt(summary.get((wl, c, k))) for k, _ in present] for c in cfgs]
        widths = [max(len(row[i]) for row in table) for i in range(len(header))]
        for row in table:
            lines.append("  ".join(cell.ljust(widths[i]) for i, cell in enumerate(row)))
    text = "\n".join(lines)
    (out / "headline.txt").write_text(text + "\n")
    return text


def fixed_boost_ms(cfg):
    m = re.fullmatch(r"alas-b([0-9.]+)", cfg)
    return float(m.group(1)) if m else None


def probe_compare(summary):
    cfgs = sorted({c for (w, c, k) in summary if w in ("probe", "probe2ms") and k == "probe_p99_us"})
    if not cfgs:
        return ""
    keys = [("probe", "probe_p50_us"), ("probe", "probe_p99_us"), ("probe", "probe_p999_us"),
            ("probe2ms", "probe_p50_us"), ("probe2ms", "probe_p99_us"), ("probe2ms", "probe_p999_us")]
    header = ["config", "1ms/50us p50", "1ms/50us p99", "1ms/50us p99.9",
              "2ms/100us p50", "2ms/100us p99", "2ms/100us p99.9"]
    table = [header] + [[c] + [fmt(summary.get((w, c, k))) for w, k in keys] for c in cfgs]
    widths = [max(len(row[i]) for row in table) for i in range(len(header))]
    lines = ["\n== probe settings side by side (us, median [min-max])"]
    lines += ["  ".join(cell.ljust(widths[i]) for i, cell in enumerate(row)) for row in table]
    return "\n".join(lines)


def controller_compare(summary):
    out = []
    for wl in sorted({w for (w, c, k) in summary if cfg_target(c) is not None}):
        cfgs = sorted({c for (w, c, k) in summary if w == wl and c.startswith("alas-") and "@" not in c},
                      key=lambda c: (cfg_target(c) is not None, fixed_boost_ms(c) or 0, c))
        if wl == "phasechange":
            pairs = [(f"sched_pc_{p}_tp99_us", f"pc_{p}_p99_us", p) for p in PHASES]
        else:
            own = OWN.get(wl, [(None, "own p99")])
            pairs = [("sched_tp99_us" if any((wl, c, "sched_tp99_us") in summary for c in cfgs)
                      else "sched_p99_us", own[0][0], "")]
        header = ["config", "target us", "median B us", "% ticks > target"]
        for sk, ok, p in pairs:
            pre = f"{p} " if p else ""
            header += [pre + "sched p99", pre + ("own p99" if wl == "phasechange" else own[0][1]), pre + "own/sched"]
        if wl != "phasechange":
            header += [label for _, label in OWN.get(wl, [])[1:]]
        table = [header]
        for c in cfgs:
            t = cfg_target(c)
            row = [c, num(t) if t else "fixed", fmt(summary.get((wl, c, "ctl_median_boost_us"))),
                   fmt(summary.get((wl, c, "ctl_above_pct")))]
            for sk, ok, _ in pairs:
                a, b = summary.get((wl, c, sk)), summary.get((wl, c, ok)) if ok else None
                ratio = f"{b['median'] / a['median']:.2f}x" if a and b and a["median"] > 0 and ok != "pg_lat_ms" else "-"
                row += [fmt(a), fmt(b), ratio]
            if wl != "phasechange":
                row += [fmt(summary.get((wl, c, k))) for k, _ in OWN.get(wl, [])[1:]]
            table.append(row)
        widths = [max(len(r[i]) for r in table) for i in range(len(header))]
        out.append(f"\n== {wl}: scheduler-measured vs workload-measured latency (us, median [min-max])")
        out += ["  ".join(cell.ljust(widths[i]) for i, cell in enumerate(r)) for r in table]
    if not out:
        return ""
    out.append("sched p99: runnable-to-running wakeup latency of the target cgroup (system-wide if the workload")
    out.append("has no target cgroup), recorded by the scheduler;")
    out.append("this is what --target-us is compared against. own p99: the workload's end-to-end measurement.")
    out.append("phasechange sched p99 is the median of 1 s windows within each phase.")
    out.append("")
    return "\n" + "\n".join(out)


def pct(vals, q):
    vals = sorted(vals)
    return vals[min(len(vals) - 1, int(q * len(vals)))]


def target_proposal(runs, summary):
    pooled = {}
    for r in runs:
        b = fixed_boost_ms(r["config"])
        if r["workload"] == "mixed" and b is not None and r["win_tp99"]:
            pooled.setdefault(b, []).extend(r["win_tp99"])
    if not pooled:
        return ""
    lines = ["\n== controller targets for mixed (from the fixed-B runs, per-window p99)",
             f"per-window p99: scheduler-measured p99 of the target cgroup in each 1 s window with >= {WIN_MIN_SAMPLES} samples,",
             "pooled over repeats; the controller acts on windowed p99, not on the whole-run p99",
             "B ms     windows  median us  p90 us   whole-run p99 us  schbench p99 us"]
    med = {}
    for b in sorted(pooled):
        w = pooled[b]
        med[b] = statistics.median(w)
        c = next(c for c in {r["config"] for r in runs} if fixed_boost_ms(c) == b)
        whole = summary.get(("mixed", c, "sched_tp99_us"))
        sch = summary.get(("mixed", c, "sch_p99_us"))
        lines.append(f"{b:<8g} {len(w):<8} {num(med[b]):<10} {num(pct(w, 0.9)):<8} "
                     f"{num(whole['median']) if whole else '-':<17} {num(sch['median']) if sch else '-'}")
    if len(med) < 2:
        lines.append("not enough fixed-B runs to propose targets")
        return "\n".join(lines)
    best = min(med, key=med.get)
    floor = pct(pooled[best], 0.9)
    hi = max(med.values())
    lo = max(floor, min(med.values()))
    positive = sorted(b for b in med if b > 0)
    low_b, mid_b = positive[0], positive[(len(positive) - 1) // 2]
    a, b = med[low_b], med[mid_b]
    note = f"per-window median at B={low_b:g} ms and B={mid_b:g} ms"
    if low_b == mid_b or abs(a - b) < 0.1 * max(a, b) or min(a, b) < floor:
        a = lo * (hi / lo) ** 0.75
        b = lo * (hi / lo) ** 0.25
        note = "75% and 25% points (log scale) between the feasibility floor and the highest median"
    lines.append(f"feasibility floor: {num(floor)} us (p90 of per-window p99 at the best B, {best:g} ms);")
    lines.append("a target below it is exceeded in > 10% of windows even at the best B, so the controller keeps adding B")
    lines.append(f"proposed targets: {num(a)} us and {num(b)} us, in SCHEDULER units ({note})")
    for t in sorted({a, b}, reverse=True):
        over = 100.0 * sum(v > t for v in pooled[best]) / len(pooled[best])
        lines.append(f"  {num(t)} us: exceeded in {over:.0f}% of windows at B={best:g} ms")
    lines.append("units: runnable-to-running wakeup p99 of the target cgroup as recorded by the scheduler,")
    lines.append("which is what --target-us is compared against; not schbench's end-to-end p99")
    return "\n".join(lines)


def write_settling(runs, out):
    rows = [r for r in runs if "ctl" in r]
    with (out / "settling.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["config", "rep", "phase", "settle_s", "boost_end_us"])
        for r in rows:
            for name, _ in r["phases"][:-1]:
                w.writerow([r["config"], r["rep"], name, r["metrics"].get(f"settle_{name}_s", ""),
                            r["metrics"].get(f"boost_end_{name}_us", "")])


def plots(runs, summary, out):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("matplotlib not installed: skipping plots (apt install python3-matplotlib)", file=sys.stderr)
        return []
    made = []

    def tradeoff(wl, ykey, ylabel, fname):
        cfgs = sorted({c for (w, c, k) in summary if w == wl and k == ykey and (w, c, "build_secs") in summary})
        if not cfgs:
            return
        fig, ax = plt.subplots(figsize=(7, 5))
        fixed = sorted([c for c in cfgs if re.fullmatch(r"alas-b[0-9.]+", c)],
                       key=lambda c: float(c[len("alas-b"):]))
        if fixed:
            xs = [summary[(wl, c, "build_secs")]["median"] for c in fixed]
            ys = [summary[(wl, c, ykey)]["median"] for c in fixed]
            ax.plot(xs, ys, "-o", color="tab:blue", label="alas fixed B")
            for c, x, y in zip(fixed, xs, ys):
                ax.annotate(c[len("alas-"):], (x, y), textcoords="offset points", xytext=(4, 4), fontsize=8)
        for c in cfgs:
            if c in fixed:
                continue
            x, y = summary[(wl, c, "build_secs")], summary[(wl, c, ykey)]
            marker = "*" if c.startswith("alas-ctl") else "s"
            ax.errorbar(x["median"], y["median"], xerr=[[x["median"] - x["min"]], [x["max"] - x["median"]]],
                        yerr=[[y["median"] - y["min"]], [y["max"] - y["median"]]], fmt=marker,
                        markersize=10 if marker == "*" else 6, capsize=3, label=c)
        ax.set_xlabel("kernel build time (s, median)")
        ax.set_ylabel(ylabel)
        ax.set_yscale("log")
        ax.set_title(f"{wl}: latency vs build time")
        ax.legend(fontsize=8)
        fig.tight_layout()
        fig.savefig(out / fname, dpi=120)
        plt.close(fig)
        made.append(fname)

    tradeoff("mixed", "sch_p99_us", "schbench p99 wakeup latency (us)", "tradeoff_mixed_schbench.png")
    tradeoff("mixed", "probe_p99_us", "probe p99 wakeup latency (us)", "tradeoff_mixed_probe.png")

    bars = [(wl, key, label, log) for wl, (key, label, log) in PRIMARY.items()]
    bars += [(wl, "bt_p99_us", "p99 wakeup latency, bpftrace (us)", True) for wl in sorted({r["workload"] for r in runs})]
    for wl, key, label, log in bars:
        cfgs = sorted({r["config"] for r in runs if r["workload"] == wl and (wl, r["config"], key) in summary})
        if not cfgs:
            continue
        fig, ax = plt.subplots(figsize=(max(6, len(cfgs) * 0.8), 4))
        meds = [summary[(wl, c, key)]["median"] for c in cfgs]
        lo = [m - summary[(wl, c, key)]["min"] for m, c in zip(meds, cfgs)]
        hi = [summary[(wl, c, key)]["max"] - m for m, c in zip(meds, cfgs)]
        ax.bar(cfgs, meds, yerr=[lo, hi], capsize=3, color="tab:gray")
        if log:
            ax.set_yscale("log")
        ax.set_ylabel(label)
        ax.set_title(wl)
        ax.tick_params(axis="x", rotation=45)
        fig.tight_layout()
        fname = f"{key}_{wl}.png"
        fig.savefig(out / fname, dpi=120)
        plt.close(fig)
        made.append(fname)

    for r in [r for r in runs if "ctl" in r and r["rep"] == 1]:
        ctl, start = r["ctl"], r["metrics"]["start_epoch"]
        fig, ax1 = plt.subplots(figsize=(8, 4))
        ax1.plot([x["t"] for x in ctl], [x["boost"] / 1000 for x in ctl], color="tab:blue")
        ax1.set_ylabel("B (ms)", color="tab:blue")
        ax1.set_xlabel("time since scheduler start (s)")
        ax2 = ax1.twinx()
        ax2.plot([x["t"] for x in ctl], [x["smoothed"] for x in ctl], color="tab:red", alpha=0.7)
        ax2.set_ylabel("smoothed p99 (us)", color="tab:red")
        ax2.set_yscale("log")
        for name, t in r["phases"]:
            ax1.axvline(t - start, color="k", linestyle=":", linewidth=1)
            ax1.text(t - start, ax1.get_ylim()[1], name, fontsize=8, va="top")
        ax1.set_title(f"phasechange: {r['config']} rep{r['rep']}")
        fig.tight_layout()
        fname = f"phasechange_{r['config']}.png"
        fig.savefig(out / fname, dpi=120)
        plt.close(fig)
        made.append(fname)

    cpu_runs = [r for r in runs if "@" in r["config"] and "bpf_ns_dispatch" in r["metrics"]]
    if cpu_runs:
        by = {}
        for r in cpu_runs:
            by.setdefault((r["config"].split("@")[0], r["ncpu"]), []).append(r["metrics"]["bpf_ns_dispatch"])
        fig, ax = plt.subplots(figsize=(6, 4))
        for cfg in sorted({c for c, _ in by}):
            pts = sorted((n, statistics.median(v)) for (c, n), v in by.items() if c == cfg)
            ax.plot([p[0] for p in pts], [p[1] for p in pts], "-o", label=cfg)
        ax.set_xlabel("online CPUs")
        ax.set_ylabel("BPF ns per dispatch (median)")
        ax.set_title("dispatch cost vs CPU count")
        ax.legend()
        fig.tight_layout()
        fig.savefig(out / "dispatch_vs_cpus.png", dpi=120)
        plt.close(fig)
        made.append("dispatch_vs_cpus.png")
    return made


def main():
    ap = argparse.ArgumentParser(description="Summarize an eval/run.sh results directory")
    ap.add_argument("results", type=Path, help="e.g. results/short")
    args = ap.parse_args()
    runs = collect(args.results)
    if not runs:
        sys.exit(f"no completed runs under {args.results}")
    out = args.results / "summary"
    out.mkdir(exist_ok=True)
    summary = write_csvs(runs, out)
    text = write_headline(runs, summary, out)
    extra = probe_compare(summary) + controller_compare(summary) + target_proposal(runs, summary)
    if extra:
        text += extra
        (out / "headline.txt").write_text(text + "\n")
    write_settling(runs, out)
    made = plots(runs, summary, out)
    print(f"{len(runs)} runs, {len({(r['workload'], r['config']) for r in runs})} workload/config pairs")
    print(text)
    print(f"\nwrote {out}/runs.csv, summary.csv, headline.csv, headline.txt, settling.csv")
    if made:
        print("plots: " + ", ".join(made))


if __name__ == "__main__":
    main()
