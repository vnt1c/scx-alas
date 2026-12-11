import argparse
from pathlib import Path

import matplotlib
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import FancyArrowPatch, FancyBboxPatch, Polygon, Rectangle

LIGHT = dict(INK="#2E3440", ARROW="#4C5563", MUTED="#6B7280",
             GRAY_FC="#EEF0F3", GRAY_EC="#7A8494", GROUP_FC="#F8F9FB",
             BLUE_FC="#E4EDF8", BLUE_EC="#4A78B5",
             ORANGE_FC="#FCEEDD", ORANGE_EC="#E2A55C", ORANGE_TX="#B9772C",
             GREEN_FC="#EDF5E9", GREEN_EC="#8DB580", GREEN_TASK="#CFE3C6", LOOP="#2F5FC4")
DARK = dict(INK="#E6EDF3", ARROW="#9AA4B2", MUTED="#8B949E",
            GRAY_FC="#161B22", GRAY_EC="#6E7681", GROUP_FC="#0D1117",
            BLUE_FC="#132339", BLUE_EC="#6CA0E8",
            ORANGE_FC="#2B1F10", ORANGE_EC="#C8873A", ORANGE_TX="#E3A25A",
            GREEN_FC="#13231A", GREEN_EC="#5E8F55", GREEN_TASK="#26412C", LOOP="#58A6FF")
C = dict(LIGHT)
TITLE_PT, BODY_PT = 8.5, 7.5


def setup():
    matplotlib.rcParams.update({
        "font.family": "sans-serif",
        "font.sans-serif": ["Liberation Sans", "Arial", "Helvetica", "DejaVu Sans"],
        "pdf.fonttype": 42,
        "ps.fonttype": 42,
    })


def box(ax, cx, cy, w, h, title, body=None, fc=None, ec=None, tc=None, body_pt=BODY_PT):
    fc, ec, tc = fc or C["GRAY_FC"], ec or C["GRAY_EC"], tc or C["INK"]
    ax.add_patch(FancyBboxPatch((cx - w / 2, cy - h / 2), w, h,
                                boxstyle="round,pad=0,rounding_size=1.0",
                                fc=fc, ec=ec, lw=0.9))
    if body:
        ax.text(cx, cy + h * 0.17, title, ha="center", va="center", fontsize=TITLE_PT, color=tc)
        ax.text(cx, cy - h * 0.20, body, ha="center", va="center", fontsize=body_pt,
                color=C["INK"], linespacing=1.3)
    else:
        ax.text(cx, cy, title, ha="center", va="center", fontsize=TITLE_PT, color=tc,
                linespacing=1.15)


def line(ax, pts, color=None, dashed=False, arrow=True, lw=1.0):
    color = color or C["ARROW"]
    ls = (0, (3, 2.2)) if dashed else "-"
    for a, b in zip(pts[:-2], pts[1:-1]):
        ax.add_line(Line2D([a[0], b[0]], [a[1], b[1]], color=color, lw=lw, linestyle=ls,
                           solid_capstyle="projecting", dash_capstyle="butt"))
    ax.add_patch(FancyArrowPatch(pts[-2], pts[-1], arrowstyle="-|>" if arrow else "-",
                                 mutation_scale=8, color=color, lw=lw, linestyle=ls,
                                 shrinkA=0, shrinkB=0))


def lane(ax, x0, x1, cy, label, n):
    h = 3.4
    tip = 1.6
    ax.add_patch(Polygon([(x0, cy - h / 2), (x1 - tip, cy - h / 2), (x1, cy),
                          (x1 - tip, cy + h / 2), (x0, cy + h / 2)],
                         closed=True, fc=C["GREEN_FC"], ec=C["GREEN_EC"], lw=0.9))
    for i in range(n):
        ax.add_patch(FancyBboxPatch((x0 + 0.9 + i * 3.0, cy - 1.1), 2.2, 2.2,
                                    boxstyle="round,pad=0,rounding_size=0.4",
                                    fc=C["GREEN_TASK"], ec=C["GREEN_EC"], lw=0.6))
    ax.text((x0 + x1) / 2, cy + h / 2 + 0.6, label, ha="center", va="bottom",
            fontsize=BODY_PT, color=C["INK"])


def histogram(ax, cx, y):
    hs = [1.0, 2.2, 3.2, 2.0, 1.2, 0.6]
    w = 0.8
    x0 = cx - len(hs) * w / 2
    for i, h in enumerate(hs):
        ax.add_patch(Rectangle((x0 + i * w, y), w * 0.8, h, fc=C["ARROW"], ec="none"))
    ax.add_line(Line2D([x0 - 0.3, x0 + len(hs) * w + 0.1], [y, y], color=C["ARROW"], lw=0.8))


def draw(out, dark=False):
    C.clear()
    C.update(DARK if dark else LIGHT)
    setup()
    fig = plt.figure(figsize=(7.0, 3.29))
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_xlim(0, 100)
    ax.set_ylim(2.5, 49.5)
    ax.axis("off")

    ax.add_line(Line2D([1, 99], [36, 36], color=C["MUTED"], lw=1.0, linestyle=(0, (1, 2))))
    ax.text(1.5, 37.0, "User space", ha="left", va="bottom", fontsize=TITLE_PT, color=C["INK"])
    ax.text(1.5, 35.0, "Kernel (sched_ext BPF)", ha="left", va="top", fontsize=TITLE_PT,
            color=C["INK"])

    box(ax, 52, 43.5, 26, 9.5, "Controller (every 100 ms)",
        "p99 > target: raise B\np99 < 0.8 × target: lower B",
        fc=C["ORANGE_FC"], ec=C["ORANGE_EC"], tc=C["ORANGE_TX"])

    row = 20
    box(ax, 5.75, row, 8.5, 7, "Waking\ntask")
    box(ax, 18.5, row, 10, 7, "select_cpu")
    box(ax, 33.5, row, 13, 8, "enqueue", "place at\nmax(s, front − B)",
        fc=C["BLUE_FC"], ec=C["BLUE_EC"], tc=C["BLUE_EC"])
    box(ax, 33.5, 29.0, 4.2, 3.6, "B", fc=C["BLUE_FC"], ec=C["BLUE_EC"], tc=C["BLUE_EC"])

    lane(ax, 45, 61, 28, "Old generation", 3)
    lane(ax, 45, 61, row, "Current generation", 2)
    lane(ax, 45, 61, 12, "Urgent", 1)

    box(ax, 69.5, row, 10, 7, "dispatch", "each CPU pulls", body_pt=6.3)

    cpu_y = [29, 23, 17, 11]
    ax.add_patch(FancyBboxPatch((77.6, 8.0), 9.8, 24.0,
                                boxstyle="round,pad=0,rounding_size=1.0",
                                fc=C["GROUP_FC"], ec=C["GRAY_EC"], lw=0.8, linestyle=(0, (2, 1.5))))
    names = ["CPU 0", "CPU 1", "…", "CPU 95"]
    for y, n in zip(cpu_y, names):
        ax.add_patch(FancyBboxPatch((78.5, y - 1.8), 8, 3.6,
                                    boxstyle="round,pad=0,rounding_size=0.6",
                                    fc=C["GRAY_FC"], ec=C["GRAY_EC"], lw=0.9))
        dots = n == "…"
        ax.text(82.5, y + (0.4 if dots else 0), n, ha="center", va="center",
                fontsize=TITLE_PT + 3 if dots else BODY_PT, weight="bold" if dots else "normal",
                color=C["INK"])

    box(ax, 94.4, row, 8, 5, "running")
    histogram(ax, 94.4, 30.2)
    ax.text(94.4, 29.3, "Latency\nhistogram", ha="center", va="top", fontsize=BODY_PT,
            color=C["INK"], linespacing=1.15)

    line(ax, [(10, row), (13.5, row)])
    line(ax, [(23.5, row), (27, row)])
    line(ax, [(40, row), (45, row)])
    line(ax, [(33.5, 27.2), (33.5, 24)])

    for y in (28, row, 12):
        line(ax, [(61, y), (63, y)], arrow=False)
    line(ax, [(63, 12), (63, 28)], arrow=False)
    line(ax, [(63, row), (64.5, row)])

    line(ax, [(74.5, row), (75.9, row)], arrow=False)
    line(ax, [(75.9, 11), (75.9, 29)], arrow=False)
    for y in cpu_y:
        line(ax, [(75.9, y), (78.5, y)])

    line(ax, [(89.1, 11), (89.1, 29)], arrow=False)
    for y in cpu_y:
        line(ax, [(86.5, y), (89.1, y)], arrow=False)
    line(ax, [(89.1, row), (90.4, row)])
    line(ax, [(94.4, 22.5), (94.4, 25.6)])

    line(ax, [(18.5, 16.5), (18.5, 5), (82.5, 5), (82.5, 8.0)])
    line(ax, [(38.5, 24), (38.5, 33.3), (82.5, 33.3), (82.5, 32.0)], color=C["MUTED"],
         dashed=True)
    ax.text(60, 33.8, "preempt a running task if the waking task's score is lower", ha="center",
            va="bottom", fontsize=BODY_PT, color=C["MUTED"])
    ax.text(40, 5.8, "idle CPU found: run on it directly", ha="center", va="bottom",
            fontsize=BODY_PT, color=C["MUTED"])

    line(ax, [(94.4, 34.0), (94.4, 43.5), (65, 43.5)], color=C["LOOP"], dashed=True, lw=1.1)
    ax.text(93.6, 39.5, "read p99", ha="right", va="center", fontsize=BODY_PT, color=C["LOOP"])
    line(ax, [(39, 43.5), (33.5, 43.5), (33.5, 30.8)], color=C["LOOP"], dashed=True, lw=1.1)
    ax.text(32.6, 39.5, "set B", ha="right", va="center", fontsize=BODY_PT, color=C["LOOP"])

    out.mkdir(parents=True, exist_ok=True)
    if dark:
        fig.savefig(out / "fig_arch_dark.png", dpi=300, transparent=True)
        print(out / "fig_arch_dark.png")
    else:
        for ext in ("pdf", "png"):
            fig.savefig(out / f"fig_arch.{ext}", dpi=300)
        print(out / "fig_arch.png")
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="results/ec2/full/figures")
    ap.add_argument("--dark", action="store_true")
    args = ap.parse_args()
    draw(Path(args.out), args.dark)


if __name__ == "__main__":
    main()
