import argparse
import re
import statistics
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).parent))

import paperstyle as ps
import matplotlib.pyplot as plt
from matplotlib.patches import Patch
from matplotlib.ticker import FixedLocator, NullLocator

import summarize

NOTES = []


def note(text):
    NOTES.append(text)


def boost_ms(cfg):
    f = Path(__file__).parent / "configs" / (cfg.split("@")[0] + ".conf")
    m = re.search(r"--boost\s+([0-9.]+)", f.read_text()) if f.exists() else None
    return float(m.group(1)) / 1000.0 if m else None


def fixed_cfgs(groups, wl):
    return sorted((boost_ms(c), c) for (w, c) in groups
                  if w == wl and re.fullmatch(r"alas-b[0-9.]+", c))


def vals(groups, wl, cfg, key, scale=1.0):
    return [r["metrics"][key] * scale for r in groups.get((wl, cfg), []) if key in r["metrics"]]


def med(groups, wl, cfg, key, scale=1.0):
    return statistics.median(vals(groups, wl, cfg, key, scale))


def b_axis(ax):
    ax.set_xscale("symlog", linthresh=0.1, linscale=0.5)
    ax.set_xlim(-0.005, 30)
    ax.xaxis.set_major_locator(FixedLocator([0, 0.1, 1, 10]))
    ax.xaxis.set_minor_locator(FixedLocator([0.25, 0.5, 2, 5, 20]))
    ax.xaxis.set_major_formatter(ps.FuncFormatter(lambda v, _: f"{v:g}"))


WL_STYLE = {
    "probe": ("probe, 1 ms / 50 µs", "-", "o", True),
    "probe2ms": ("probe, 2 ms / 100 µs", (0, (4, 1.5)), "x", False),
    "mixed": ("mixed", (0, (1, 1.2)), "+", False),
    "hackbench": ("hackbench, 96 CPUs", (0, (5, 1.5, 1, 1.5)), "h", True),
}


def wl_line(ax, xs, ys, wl):
    name, ls, marker, hollow = WL_STYLE[wl]
    ax.plot(xs, ys, color=ps.ALAS_BLUE, linestyle=ls, marker=marker,
            markersize=ps.MARKER_SIZE + 0.6, markerfacecolor="white" if hollow else ps.ALAS_BLUE,
            markeredgewidth=ps.mew(marker, hollow))


def fig_boost_effect(groups, out):
    fig, (a, b) = plt.subplots(1, 2, figsize=(ps.DOUBLE, 2.45), sharex=True)
    for wl, key in (("probe", "sched_tp99_us"), ("probe2ms", "sched_tp99_us"),
                    ("mixed", "sched_tp99_us"), ("hackbench", "sched_p99_us")):
        xs, ys = [], []
        for bm, cfg in fixed_cfgs(groups, wl):
            v = vals(groups, wl, cfg, key)
            ps.errorbar(a, bm, v, ps.ALAS_BLUE)
            xs.append(bm)
            ys.append(statistics.median(v))
        wl_line(a, xs, ys, wl)
    a.set_yscale("log")
    a.set_ylim(5, 2e4)
    ps.latency_axis(a, [10, 100, 1000, 10000])
    a.text(4, 70, "flat for B ≥ 1 ms", ha="center", va="center", color=ps.NOTE)

    for wl, key, is_time in (("hackbench", "hackbench_secs", True), ("mixed", "build_secs", True),
                             ("probe", "bogo_ops", False)):
        fixed = fixed_cfgs(groups, wl)
        base = med(groups, wl, fixed[0][1], key)
        xs, ys = [], []
        for bm, cfg in fixed:
            v = [(base / x) if is_time else (x / base) for x in vals(groups, wl, cfg, key)]
            ps.errorbar(b, bm, v, ps.ALAS_BLUE)
            xs.append(bm)
            ys.append(statistics.median(v))
        wl_line(b, xs, ys, wl)
    b.set_ylim(0, 1.12)
    b.set_ylabel("throughput relative to B = 0")
    t0 = med(groups, "hackbench", "alas-b0", "hackbench_secs")
    t20 = med(groups, "hackbench", "alas-b20", "hackbench_secs")
    b.annotate(f"hackbench: {t20 / t0:.1f}× longer run\nat B = 20 ms than at B = 0", (20, t0 / t20),
               xytext=(2.0, 0.55), ha="center", va="center",
               arrowprops=dict(arrowstyle="-", linewidth=0.5, shrinkA=2, shrinkB=3))
    for ax, letter in ((a, "a"), (b, "b")):
        b_axis(ax)
        ax.set_xlabel("head start B (ms)")
        ps.ygrid(ax)
        ps.panel_label(ax, letter)
    hs = []
    for wl in ("probe", "probe2ms", "mixed", "hackbench"):
        name, ls, marker, hollow = WL_STYLE[wl]
        hs.append(ps.handle(label=name, color=ps.ALAS_BLUE, marker=marker, linestyle=ls,
                            hollow=hollow))
    ps.legend_above(fig, hs, 4)
    fig.align_ylabels([a, b])
    note("fig_boost_effect: (a) is the scheduler-measured runnable-to-running p99 (target cgroup "
         "for probe/probe2ms/mixed, all tasks for hackbench). (b) throughput is 1/run time for "
         "hackbench and the mixed build, bogo-ops/s of the CPU hogs for probe; mixed and probe "
         "overlap at 1.0.")
    ps.save(fig, out, "fig_boost_effect", ps.DOUBLE)


def fig_hackbench_tradeoff(groups, out):
    fig, ax = plt.subplots(figsize=(ps.SINGLE, 2.75))
    wl = "hackbench"
    fixed = fixed_cfgs(groups, wl)
    xs, ys = [], []
    for bm, cfg in fixed:
        t = vals(groups, wl, cfg, "hackbench_secs")
        p = vals(groups, wl, cfg, "sched_p99_us")
        x, y = statistics.median(t), statistics.median(p)
        ps.errorbar(ax, x, p, ps.ALAS_BLUE)
        ps.errorbar(ax, None, t, ps.ALAS_BLUE, horizontal=True, y=y)
        xs.append(x)
        ys.append(y)
    ax.plot(xs, ys, color=ps.ALAS_BLUE, marker="o", markerfacecolor="white",
            markeredgewidth=0.8, zorder=3)
    place = {0: (0, 7, "center", "bottom"), 0.1: (7, 0, "left", "center"),
             0.25: (7, 0, "left", "center"), 0.5: (0, -9, "center", "top"),
             1: (0, -9, "center", "top"), 20: (0, -9, "center", "top")}
    for (bm, _), x, y in zip(fixed, xs, ys):
        dx, dy, ha, va = place.get(bm, (7, 0, "left", "center"))
        text = f"B = {bm:g}" if bm == 0 else (f"{bm:g} ms" if bm == 20 else f"{bm:g}")
        ax.annotate(text, (x, y), xytext=(dx, dy), textcoords="offset points", ha=ha, va=va,
                    color=ps.ALAS_BLUE)
    for cfg in ("alas-ctl2500", "alas-ctl1000"):
        t = vals(groups, wl, cfg, "hackbench_secs")
        p = vals(groups, wl, cfg, "sched_p99_us")
        x, y = statistics.median(t), statistics.median(p)
        ps.errorbar(ax, x, p, ps.CTL_RED)
        ps.errorbar(ax, None, t, ps.CTL_RED, horizontal=True, y=y)
        ax.plot([x], [y], color=ps.CTL_RED, marker="*", markersize=ps.msize("*"),
                markeredgewidth=0, linestyle="none", zorder=4)
        target = summarize.cfg_target(cfg)
        ax.annotate("", (x, y * 1.18), xytext=(x, target),
                    arrowprops=dict(arrowstyle="-|>", linewidth=0.6, color=ps.CTL_RED,
                                    mutation_scale=6, shrinkA=0, shrinkB=0))
        ax.annotate(f"target {target / 1000:g} ms", (x, target), xytext=(3, 0),
                    textcoords="offset points", ha="left", va="center", color=ps.CTL_RED)
    t = vals(groups, wl, "alas-nopreempt", "hackbench_secs")
    p = vals(groups, wl, "alas-nopreempt", "sched_p99_us")
    name, color, marker = ps.series("alas-nopreempt")
    ps.errorbar(ax, statistics.median(t), p, color, marker=marker)
    ps.errorbar(ax, None, t, color, horizontal=True, y=statistics.median(p))
    ax.set_yscale("log")
    ax.set_ylim(250, 2.5e4)
    ps.latency_axis(ax, [300, 1000, 3000, 10000])
    ax.set_xlim(0, 82)
    ax.set_xlabel("hackbench run time (s), 96 CPUs")
    ps.legend_above(fig, [
        ps.handle(label="ALAS, fixed B (ms)", color=ps.ALAS_BLUE, marker="o", linestyle="-",
                  hollow=True),
        ps.handle("ctl", label="ALAS, controller"),
        ps.handle("alas-nopreempt")], 3)
    note("fig_hackbench_tradeoff: y is the scheduler-measured p99 over all tasks; EEVDF is not "
         "shown (1.21 s, no scheduler-side measurement). Arrows run from each controller's "
         "target down to the p99 it achieved. Error bars in both directions.")
    ps.save(fig, out, "fig_hackbench_tradeoff", ps.SINGLE)


def ctl_rows(d):
    return [r for r in summarize.read_ctl(d / "ctl.csv") if r["action"] not in ("wait", "sparse")]


def median_rep(groups, wl, cfg, key):
    rs = sorted((r for r in groups.get((wl, cfg), []) if key in r["metrics"]),
                key=lambda r: r["metrics"][key])
    return rs[len(rs) // 2], rs


def trace(top, bot, reps, med_rep):
    for r in reps:
        rows = ctl_rows(r["dir"])
        t = [x["t"] for x in rows]
        mine = r is med_rep
        kw = dict(color=ps.CTL_RED if mine else ps.GRAY, linewidth=0.7 if mine else 0.35,
                  zorder=3 if mine else 2)
        top.plot(t, [x["smoothed"] for x in rows], **kw)
        bot.plot(t, [x["boost"] / 1000 for x in rows], **kw)


def b_yaxis(ax):
    ax.set_yscale("symlog", linthresh=0.1, linscale=0.35)
    ax.set_ylim(-0.003, 4000)
    ax.yaxis.set_major_locator(FixedLocator([0, 0.1, 1, 10, 100, 1000]))
    ax.yaxis.set_minor_locator(NullLocator())
    ax.yaxis.set_major_formatter(ps.FuncFormatter(ps.fmt_ms))
    ax.set_ylabel("head start B")


def fig_controller_trace(groups, out):
    fig, axs = plt.subplots(2, 2, figsize=(ps.DOUBLE, 3.1), sharex="col",
                            gridspec_kw={"height_ratios": [1, 1]})
    (a1, b1), (a2, b2) = axs

    medr, reps = median_rep(groups, "phasechange", "alas-ctl100", "pc_hogs_p99_us")
    trace(a1, a2, reps, medr)
    start = medr["metrics"]["start_epoch"]
    phases = summarize.read_phases(medr["dir"] / "phases.txt")
    a1.axhline(summarize.cfg_target("alas-ctl100"), zorder=4, **ps.REF)
    edges = [t - start for _, t in phases]
    for e in edges[1:-1]:
        for ax in (a1, a2):
            ax.axvline(e, color=ps.GRID, linewidth=0.8, zorder=1)
    for i, name in enumerate(["idle", "CPU hogs", "kernel build", "idle"]):
        a1.text((edges[i] + edges[i + 1]) / 2, 5000, name, ha="center", va="center")
    a1.set_yscale("log")
    a1.set_ylim(0.5, 12000)
    ps.set_ticks(a1, "y", [1, 10, 100, 1000], ps.fmt_latency)
    a1.yaxis.set_minor_locator(NullLocator())
    a1.set_ylabel("p99 wakeup latency")
    a2.set_xlim(0, edges[-1])
    a2.xaxis.set_major_locator(FixedLocator([0, 30, 60, 90, 120]))
    a2.set_xlabel("time (s), phasechange")
    b_yaxis(a2)

    medr, reps = median_rep(groups, "hackbench", "alas-ctl1000", "hackbench_secs")
    trace(b1, b2, reps, medr)
    b1.axhline(summarize.cfg_target("alas-ctl1000"), zorder=4, **ps.REF)
    b2.axhspan(0.5, 1.0, color="#DCDCDC", linewidth=0, zorder=0)
    b1.set_yscale("log")
    b1.set_ylim(150, 3e4)
    ps.set_ticks(b1, "y", [300, 1000, 3000, 10000], ps.fmt_latency)
    b1.set_ylabel("p99 wakeup latency")
    b2.set_xlim(0, 65)
    b2.xaxis.set_major_locator(FixedLocator([0, 20, 40, 60]))
    b2.set_xlabel("time (s), hackbench at 96 CPUs")
    b_yaxis(b2)
    rows = ctl_rows(medr["dir"])
    jump = next((rows[i] for i in range(1, len(rows)) if rows[i]["action"] == "up"
                 and rows[i - 1]["boost"] < 1000 and rows[i]["t"] > 25), None)
    if jump:
        b2.annotate("one +5 ms step overshoots the knee", (jump["t"], jump["boost"] / 1000),
                    xytext=(0.5, 0.96), textcoords="axes fraction", ha="center", va="top",
                    arrowprops=dict(arrowstyle="-", linewidth=0.5, shrinkB=2))
    ps.panel_label(a1, "a")
    ps.panel_label(b1, "b")
    fig.align_ylabels([a1, a2])
    fig.align_ylabels([b1, b2])
    ps.legend_above(fig, [
        ps.handle(label="median run", color=ps.CTL_RED, marker="none", linestyle="-"),
        ps.handle(label="other 4 runs", color=ps.GRAY, marker="none", linestyle="-",
                  linewidth=0.5),
        ps.handle(label="target", color="black", marker="none", linestyle=(0, (4, 2)),
                  linewidth=0.6),
        Patch(facecolor="#DCDCDC", label="hackbench latency knee, B = 0.5–1 ms")], 4)
    note("fig_controller_trace: (a) alas-ctl100 in phasechange, (b) alas-ctl1000 in hackbench. "
         "p99 is the controller's smoothed (EWMA) scheduler-measured p99 per 100 ms tick; "
         "only acting ticks are drawn. The median run is the one with the median hogs-phase "
         "probe p99 (a) or median run time (b).")
    ps.save(fig, out, "fig_controller_trace", ps.DOUBLE)


def fig_mixed(groups, out):
    wl = "mixed"
    base_cfgs = ["eevdf", "simple", "flash", "alas-nopreempt"]
    fixed = fixed_cfgs(groups, wl)
    ctls = sorted((c for (w, c) in groups if w == wl and c.startswith("alas-ctl")),
                  key=lambda c: -summarize.cfg_target(c))
    blues = ps.shades(len(fixed))
    cats = []
    x = 0.0
    for c in base_cfgs:
        cats.append((x, c, ps.series(c)[0], ps.series(c)[1]))
        x += 1
    x += 0.6
    for (bm, c), col in zip(fixed, blues):
        cats.append((x, c, f"ALAS, B = {bm:g} ms", col))
        x += 1
    x += 0.6
    for c in ctls:
        cats.append((x, c, f"controller, {summarize.cfg_target(c):g} µs", ps.CTL_RED))
        x += 1
    fig, axs = plt.subplots(1, 3, figsize=(ps.DOUBLE, 2.7), sharex=True)
    ebase = med(groups, wl, "eevdf", "build_secs")
    panels = [("sch_p99_us", "schbench p99 wakeup latency", None),
              ("probe_p99_us", "probe p99 wakeup latency", None),
              ("build_secs", "kernel build time vs. EEVDF (%)",
               lambda v: [100 * (y / ebase - 1) for y in v])]
    for ax, (key, ylabel, tf) in zip(axs, panels):
        for xpos, c, _, col in cats:
            v = vals(groups, wl, c, key)
            if tf:
                v = tf(v)
            m, lo, hi = ps.mmm(v)
            ax.bar([xpos], [m], width=0.72, color=col, linewidth=0)
            ax.errorbar([xpos], [m], yerr=[[m - lo], [hi - m]], fmt="none", color="black",
                        **ps.ERR)
        ax.set_ylabel(ylabel)
        ps.ygrid(ax)
        ax.set_xticks([p for p, *_ in cats])
        ax.set_xticklabels([n for _, _, n, _ in cats], rotation=90)
        ax.tick_params(axis="x", length=0)
        ax.set_xlim(-0.7, x - 0.3)
    for ax, key in ((axs[0], "sch_p99_us"), (axs[1], "probe_p99_us")):
        ax.axhline(med(groups, wl, "eevdf", key), zorder=1, **ps.REF)
        ax.yaxis.set_major_formatter(ps.FuncFormatter(ps.fmt_latency))
    axs[0].set_ylim(0, 3500)
    axs[0].yaxis.set_major_locator(FixedLocator([0, 1000, 2000, 3000]))
    axs[1].set_ylim(0, 1600)
    axs[1].yaxis.set_major_locator(FixedLocator([0, 500, 1000, 1500]))
    axs[2].set_ylim(0, 22)
    axs[2].yaxis.set_major_locator(FixedLocator([0, 5, 10, 15, 20]))
    axs[0].text(cats[0][0] + 0.5, med(groups, wl, "eevdf", "sch_p99_us") + 60, "EEVDF",
                ha="left", va="bottom")
    axs[1].text(cats[-1][0] + 0.45, med(groups, wl, "eevdf", "probe_p99_us") + 30, "EEVDF",
                ha="right", va="bottom")
    e = med(groups, wl, "eevdf", "sch_p99_us")
    a20 = med(groups, wl, "alas-b20", "sch_p99_us")
    x20 = next(p for p, c, *_ in cats if c == "alas-b20")
    axs[0].annotate(f"{e / a20:.1f}× below EEVDF", (x20, a20 + 80), xytext=(x20 - 1.2, 1900),
                    ha="center", va="bottom",
                    arrowprops=dict(arrowstyle="-", linewidth=0.5, shrinkA=1, shrinkB=1))
    for ax, letter in zip(axs, "abc"):
        ps.panel_label(ax, letter)
    note("fig_mixed: bar = median of 5 runs. schbench and probe p99 are the workloads' own "
         "end-to-end measurements. ALAS fixed-B bars are shaded light (B = 0) to dark (B = 20 ms). "
         "Controller targets are in scheduler units (runnable-to-running p99).")
    ps.save(fig, out, "fig_mixed", ps.DOUBLE)


def fig_latency(groups, out):
    cfgs = ["eevdf", "simple", "flash", "alas-nopreempt", "alas-b20", "alas-ctl100"]
    cats = [("probe", "probe_p99_us", "probe\n1 ms / 50 µs"),
            ("probe2ms", "probe_p99_us", "probe\n2 ms / 100 µs"),
            ("schbench", "sch_p99_us", "schbench"),
            ("phasechange", "pc_hogs_p99_us", "phasechange\nCPU-hogs phase"),
            ("phasechange", "pc_build_p99_us", "phasechange\nkernel-build phase")]
    fig, ax = plt.subplots(figsize=(ps.DOUBLE, 2.35))
    width = 0.72
    missing = []
    for ci, cfg in enumerate(cfgs):
        name, color, marker = ps.series(cfg)
        off = -width / 2 + width * (ci + 0.5) / len(cfgs)
        for xi, (wl, key, _) in enumerate(cats):
            v = vals(groups, wl, cfg, key)
            if not v:
                missing.append(f"{name} in {wl}")
                continue
            ps.errorbar(ax, xi + off, v, color, marker=marker)
    ax.set_xticks(range(len(cats)))
    ax.set_xticklabels([c[2] for c in cats])
    ax.tick_params(axis="x", length=0)
    ax.set_xlim(-0.5, len(cats) - 0.5)
    ax.set_yscale("log")
    ax.set_ylim(3, 3000)
    ps.latency_axis(ax, [10, 100, 1000])
    ps.ygrid(ax)
    n = med(groups, "probe", "alas-nopreempt", "probe_p99_us")
    w = med(groups, "probe", "alas-b20", "probe_p99_us")
    ax.text(0.5, 160, f"probe: ALAS, B = 20 ms has {n / w:.0f}× lower p99\nthan ALAS, no preempt",
            ha="center", va="center", color=ps.NOTE)
    ps.legend_above(fig, [ps.handle(c) for c in cfgs], 6)
    if missing:
        note("fig_latency: not run (no data, not an error): " + ", ".join(sorted(set(missing))) +
             ". The phasechange matrix line has no alas-nopreempt config.")
    note("fig_latency: each workload's own end-to-end p99; ALAS, controller is alas-ctl100 "
         "(target 100 µs, scheduler units).")
    ps.save(fig, out, "fig_latency", ps.DOUBLE)


def fig_throughput(groups, out):
    cfgs = ["simple", "flash", "alas-nopreempt", "alas-b20"]
    cats = [("kbuild", "build_secs", True, "kernel\nbuild"),
            ("mixed", "build_secs", True, "build in\nmixed"),
            ("pgbench", "pg_tps", False, "pgbench\nTPS"),
            ("hackbench", "hackbench_secs", True, "hackbench\n96 CPUs")]
    fig, (top, bot) = plt.subplots(2, 1, figsize=(ps.SINGLE, 2.75), sharex=True,
                                   gridspec_kw={"height_ratios": [1.6, 1]})
    width = 0.7
    for ci, cfg in enumerate(cfgs):
        name, color, marker = ps.series(cfg)
        off = -width / 2 + width * (ci + 0.5) / len(cfgs)
        for xi, (wl, key, is_time, _) in enumerate(cats):
            base = med(groups, wl, "eevdf", key)
            v = [(base / x) if is_time else (x / base) for x in vals(groups, wl, cfg, key)]
            for ax in (top, bot):
                ps.errorbar(ax, xi + off, v, color, marker=marker)
    top.set_ylim(0.67, 1.06)
    bot.set_ylim(0, 0.3)
    top.yaxis.set_major_locator(FixedLocator([0.7, 0.8, 0.9, 1.0]))
    bot.yaxis.set_major_locator(FixedLocator([0, 0.1, 0.2]))
    top.axhline(1.0, zorder=1, **ps.REF)
    top.text(len(cats) - 0.55, 1.0, "EEVDF = 1", ha="right", va="bottom")
    top.spines["bottom"].set_visible(False)
    top.tick_params(axis="x", length=0)
    for ax in (top, bot):
        ps.ygrid(ax)
    d = 0.012
    kw = dict(color="black", linewidth=0.6, clip_on=False)
    top.plot([-d, d], [-d * 2.2, d * 2.2], transform=top.transAxes, **kw)
    bot.plot([-d, d], [1 - d * 3.5, 1 + d * 3.5], transform=bot.transAxes, **kw)
    bot.set_xticks(range(len(cats)))
    bot.set_xticklabels([c[3] for c in cats])
    bot.tick_params(axis="x", length=0)
    bot.set_xlim(-0.5, len(cats) - 0.5)
    hb = med(groups, "hackbench", "alas-b20", "hackbench_secs")
    he = med(groups, "hackbench", "eevdf", "hackbench_secs")
    xb = 3 - width / 2 + width * 3.5 / len(cfgs)
    bot.annotate(f"{hb / he:.0f}× slower", (xb, he / hb), xytext=(-7, 0),
                 textcoords="offset points", ha="right", va="center")
    fig.supylabel("throughput relative to EEVDF", fontsize=ps.TEXT_PT)
    ps.legend_above(fig, [ps.handle(c) for c in cfgs], 2)
    note("fig_throughput: throughput = 1/run time (kbuild, mixed build, hackbench) or TPS "
         "(pgbench), divided by EEVDF's median. Broken linear y axis: 0.30-0.70 is omitted.")
    ps.save(fig, out, "fig_throughput", ps.SINGLE)


def fig_scaling(groups, out):
    cpus = [8, 32, 96]
    cfgs = ["eevdf", "simple", "alas-nopreempt", "alas-b20"]
    fig, (a, b) = plt.subplots(2, 1, figsize=(ps.SINGLE, 3.0), sharex=True)
    for cfg in cfgs:
        name, color, marker = ps.series(cfg)
        for ax, key, scale in ((a, "bpf_ns_dispatch", 1e-3), (b, "hackbench_secs", 1.0)):
            xs, ys = [], []
            for n in cpus:
                v = vals(groups, "hackbench", f"{cfg}@{n}cpu", key, scale)
                if not v:
                    continue
                ps.errorbar(ax, n, v, color, marker=marker)
                xs.append(n)
                ys.append(statistics.median(v))
            if xs:
                ax.plot(xs, ys, color=color, linewidth=0.8)
    a.set_yscale("log")
    a.set_ylim(1, 200)
    ps.set_ticks(a, "y", [1, 10, 100])
    a.set_ylabel("dispatch time\nper call (µs)")
    b.set_yscale("log")
    b.set_ylim(0.5, 150)
    ps.set_ticks(b, "y", [1, 10, 100])
    b.set_ylabel("hackbench\nrun time (s)")
    b.set_xscale("log")
    b.set_xlim(6.5, 120)
    ps.set_ticks(b, "x", cpus)
    b.xaxis.set_minor_locator(NullLocator())
    b.set_xlabel("CPUs")
    for ax, letter in ((a, "a"), (b, "b")):
        ps.ygrid(ax)
        ps.panel_label(ax, letter)
    fig.align_ylabels([a, b])
    ps.legend_above(fig, [ps.handle(c) for c in cfgs], 2)
    note("fig_scaling: hackbench uses 10/16/48 groups at 8/32/96 CPUs (max(10, nproc/2)). "
         "(a) has no EEVDF series: dispatch time is the sched_ext dispatch callback's run time "
         "per call (BPF stats), including spinning on the global queue lock.")
    ps.save(fig, out, "fig_scaling", ps.SINGLE)


def contact_sheet(out, names):
    from PIL import Image, ImageDraw
    imgs = [(n, Image.open(out / f"{n}.png").convert("RGB")) for n in names]
    dpi = 300
    pad = 40
    page_w = int(ps.DOUBLE * dpi) + 2 * pad
    rows, row, row_w = [], [], 0
    for n, im in imgs:
        if row and row_w + im.width + pad > page_w - pad:
            rows.append(row)
            row, row_w = [], 0
        row.append((n, im))
        row_w += im.width + pad
    if row:
        rows.append(row)
    label_h = 50
    height = pad + sum(max(im.height for _, im in r) + label_h + pad for r in rows)
    sheet = Image.new("RGB", (page_w, height), "white")
    draw = ImageDraw.Draw(sheet)
    y = pad
    for r in rows:
        x = pad
        for n, im in r:
            draw.text((x, y), n, fill=(120, 120, 120))
            sheet.paste(im, (x, y + label_h))
            draw.rectangle([x - 1, y + label_h - 1, x + im.width, y + label_h + im.height],
                           outline=(225, 225, 225))
            x += im.width + pad
        y += max(im.height for _, im in r) + label_h + pad
    sheet.save(out / "contact_sheet.png")
    print(f"contact sheet: {out / 'contact_sheet.png'}")


FIGS = {
    "boost_effect": fig_boost_effect,
    "hackbench_tradeoff": fig_hackbench_tradeoff,
    "controller_trace": fig_controller_trace,
    "mixed": fig_mixed,
    "latency": fig_latency,
    "throughput": fig_throughput,
    "scaling": fig_scaling,
}

ORDER = ["fig_mixed", "fig_latency", "fig_boost_effect", "fig_hackbench_tradeoff",
         "fig_throughput", "fig_scaling", "fig_controller_trace"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root", nargs="?", default="results/ec2/full")
    ap.add_argument("--out")
    ap.add_argument("--only", nargs="*", choices=sorted(FIGS))
    args = ap.parse_args()
    root = Path(args.root)
    out = Path(args.out) if args.out else root / "figures"
    out.mkdir(parents=True, exist_ok=True)
    font = ps.setup()
    print(f"font: {font}")
    groups = summarize.group(summarize.collect(root))
    for name in args.only or FIGS:
        FIGS[name](groups, out)
    if not args.only:
        contact_sheet(out, ORDER)
    print()
    print("error bars: " + ps.ERRBAR_NOTE)
    for n in NOTES:
        print(n)


if __name__ == "__main__":
    main()
