import os
import re
import statistics
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager
from matplotlib.colors import to_hex, to_rgb
from matplotlib.lines import Line2D
from matplotlib.ticker import FixedLocator, FuncFormatter, NullFormatter, NullLocator

SINGLE = 3.33
DOUBLE = 7.0
TEXT_PT = 8
TICK_PT = 7
LEGEND_PT = 7

FONT_PREF = ["Linux Libertine O", "Libertinus Serif", "Linux Libertine", "Times New Roman",
             "Times", "TeX Gyre Termes", "Nimbus Roman", "STIXGeneral", "Liberation Serif"]

SERIES = {
    "eevdf": ("EEVDF", "#000000", "s"),
    "simple": ("scx_simple", "#E69F00", "^"),
    "flash": ("scx_flash", "#56B4E9", "v"),
    "alas-nopreempt": ("ALAS, no preempt", "#CC79A7", "D"),
    "alas-b20": ("ALAS, B = 20 ms", "#0072B2", "o"),
    "ctl": ("ALAS, controller", "#D55E00", "*"),
}
ALAS_BLUE = SERIES["alas-b20"][1]
CTL_RED = SERIES["ctl"][1]
GRAY = "#A0A0A0"
GRID = "#E4E4E4"
NOTE = "#444444"

MARKER_SIZE = 4.0
ERR = dict(elinewidth=0.5, capsize=1.5, capthick=0.5)
REF = dict(color="black", linewidth=0.6, linestyle=(0, (4, 2)))
ERRBAR_NOTE = ("Markers and bars show the median of 5 runs; error bars span the fastest and "
               "slowest run (min-max), so they are asymmetric when the runs are skewed.")


def pick_font():
    if os.environ.get("PAPER_FONT"):
        return os.environ["PAPER_FONT"]
    avail = {f.name for f in font_manager.fontManager.ttflist}
    for name in FONT_PREF:
        if name in avail:
            return name
    return "serif"


def setup():
    font = pick_font()
    matplotlib.rcParams.update({
        "font.family": "serif",
        "font.serif": [font, "STIXGeneral", "DejaVu Serif"],
        "mathtext.fontset": "stix",
        "font.size": TEXT_PT,
        "axes.labelsize": TEXT_PT,
        "axes.titlesize": TEXT_PT,
        "xtick.labelsize": TICK_PT,
        "ytick.labelsize": TICK_PT,
        "legend.fontsize": LEGEND_PT,
        "legend.frameon": False,
        "legend.handletextpad": 0.3,
        "legend.columnspacing": 1.1,
        "legend.borderaxespad": 0.2,
        "legend.handlelength": 1.6,
        "axes.linewidth": 0.6,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.grid": False,
        "axes.axisbelow": True,
        "xtick.direction": "in",
        "ytick.direction": "in",
        "xtick.major.width": 0.6,
        "ytick.major.width": 0.6,
        "xtick.minor.width": 0.4,
        "ytick.minor.width": 0.4,
        "xtick.major.size": 2.5,
        "ytick.major.size": 2.5,
        "xtick.minor.size": 1.5,
        "ytick.minor.size": 1.5,
        "xtick.major.pad": 2.5,
        "ytick.major.pad": 2.0,
        "lines.linewidth": 0.9,
        "lines.markersize": MARKER_SIZE,
        "pdf.fonttype": 42,
        "ps.fonttype": 42,
        "savefig.bbox": "tight",
        "savefig.pad_inches": 0.02,
        "figure.constrained_layout.use": True,
        "figure.constrained_layout.h_pad": 0.02,
        "figure.constrained_layout.w_pad": 0.02,
        "figure.constrained_layout.hspace": 0.04,
        "figure.constrained_layout.wspace": 0.04,
    })
    return font


def series(cfg):
    base = cfg.split("@")[0]
    if base in SERIES:
        return SERIES[base]
    if base.startswith("alas-ctl"):
        return SERIES["ctl"]
    m = re.fullmatch(r"alas-b([0-9.]+)", base)
    if m:
        return (f"ALAS, B = {m.group(1)} ms", ALAS_BLUE, "o")
    return (base, "black", "o")


def msize(marker):
    return MARKER_SIZE * 1.7 if marker == "*" else MARKER_SIZE


LINE_MARKERS = set("x+1234|_")


def mew(marker, hollow=False):
    if marker in LINE_MARKERS:
        return 0.9
    return 0.8 if hollow else 0


def handle(cfg=None, label=None, color=None, marker=None, linestyle="none", hollow=False,
           linewidth=None):
    if cfg:
        name, c, m = series(cfg)
        label = label or name
        color = color or c
        marker = m if marker is None else marker
    return Line2D([], [], color=color, marker=marker, linestyle=linestyle,
                  linewidth=linewidth or matplotlib.rcParams["lines.linewidth"],
                  markersize=msize(marker), markerfacecolor="white" if hollow else color,
                  markeredgewidth=mew(marker, hollow), label=label)


def shades(n, dark=ALAS_BLUE, light="#C9DDF0"):
    a, b = to_rgb(light), to_rgb(dark)
    if n == 1:
        return [dark]
    return [to_hex(tuple(a[k] + (b[k] - a[k]) * i / (n - 1) for k in range(3))) for i in range(n)]


def fmt_latency(v, _=None):
    if v == 0:
        return "0"
    if v >= 1000:
        return f"{v / 1000:g} ms"
    return f"{v:g} µs"


def fmt_ms(v, _=None):
    if v == 0:
        return "0"
    if v >= 1000:
        return f"{v / 1000:g} s"
    return f"{v:g} ms"


def set_ticks(ax, axis, ticks, fmt=None):
    a = ax.yaxis if axis == "y" else ax.xaxis
    a.set_major_locator(FixedLocator(ticks))
    a.set_minor_formatter(NullFormatter())
    a.set_major_formatter(FuncFormatter(fmt) if fmt else FuncFormatter(lambda v, _: f"{v:g}"))


def latency_axis(ax, ticks, axis="y", log=True):
    if log:
        (ax.set_yscale if axis == "y" else ax.set_xscale)("log")
    set_ticks(ax, axis, ticks, fmt_latency)
    (ax.set_ylabel if axis == "y" else ax.set_xlabel)("p99 wakeup latency")


def ygrid(ax):
    ax.yaxis.grid(True, color=GRID, linewidth=0.5)
    ax.xaxis.grid(False)


def panel_label(ax, letter):
    ax.set_title(f"({letter})", loc="left", fontweight="bold", pad=3)


def legend_above(fig, handles, ncol):
    return fig.legend(handles=handles, loc="outside upper center", ncol=ncol)


def mmm(v):
    return statistics.median(v), min(v), max(v)


def errorbar(ax, x, v, color, marker="none", horizontal=False, y=None, **kw):
    med, lo, hi = mmm(v)
    err = [[med - lo], [hi - med]]
    if horizontal:
        return ax.errorbar([med], [y], xerr=err, color=color, fmt=marker, **ERR, **kw)
    kw.setdefault("markeredgewidth", mew(marker))
    return ax.errorbar([x], [med], yerr=err, color=color, fmt=marker,
                       markersize=msize(marker), **ERR, **kw)


def save(fig, out, name, width):
    out = Path(out)
    fig.savefig(out / f"{name}.pdf")
    fig.savefig(out / f"{name}.png", dpi=300)
    plt.close(fig)
    w, h = pdf_size(out / f"{name}.pdf")
    flag = "" if w <= width + 0.01 else "  WIDER THAN TARGET"
    print(f"{name}: {w:.2f} x {h:.2f} in (target width {width} in){flag}")


def pdf_size(path):
    s = Path(path).read_bytes()
    m = re.search(rb"/MediaBox \[\s*([\d.]+) ([\d.]+) ([\d.]+) ([\d.]+)", s)
    return float(m.group(3)) / 72, float(m.group(4)) / 72


