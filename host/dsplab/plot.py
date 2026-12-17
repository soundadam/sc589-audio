"""Figure style and the plots the lab reports share.

Each plot takes a list of Series, so one call compares any number of filters,
or a design against what the board measured.
"""

from dataclasses import dataclass, field

import matplotlib

matplotlib.use("pdf")

import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

# Text width of an A4 report with 2.5 cm margins
WIDTH_IN = 6.0
# One column of the reports in ICASSP's two-column layout, 86 mm
COLUMN_IN = 3.39

plt.rcParams.update({
    # Latin text in Times New Roman, Chinese falls back to Songti, as the reports require
    "font.family": ["Times New Roman", "Songti SC"],
    "mathtext.fontset": "stix",
    "font.size": 9,
    "axes.grid": True,
    "grid.alpha": 0.3,
    "axes.unicode_minus": False,
    "legend.fontsize": 8,
    "savefig.bbox": "tight",
})


def two_column():
    """Smaller type for figures COLUMN_IN wide, which the report does not scale."""
    plt.rcParams.update({"font.size": 7.5, "axes.titlesize": 7.5, "legend.fontsize": 6.5, "axes.linewidth": 0.6,
                         "lines.linewidth": 1.0, "legend.borderpad": 0.3, "legend.labelspacing": 0.3})


def legend_above(ax, ncol):
    """The legend in a row over the axes, for a small figure whose curves leave no room."""
    ax.legend(loc="lower left", bbox_to_anchor=(0, 1.0), ncol=ncol, frameon=False, borderaxespad=0.2,
              columnspacing=1.2, handlelength=1.6)


@dataclass
class Series:
    label: str | None               # None keeps the curve out of the legend
    response: object = None         # dsplab.response.Response
    impulse: np.ndarray = None
    measured: np.ndarray = None     # impulse response from the board, drawn over `impulse`
    style: dict = field(default_factory=dict)

    @property
    def legend(self):
        return "_nolegend_" if self.label is None else self.label


def _finish(fig, path):
    fig.savefig(path)
    plt.close(fig)


def _khz(ax, fmax_hz):
    ax.set_xlim(0, fmax_hz / 1000.0)
    ax.set_xlabel("频率 / kHz")


def impulse(series, path, *, title=None, reference="设计"):
    """One panel per series: the impulse response as stems, labelled `reference`, the measured one as crosses."""
    fig, axes = plt.subplots(len(series), 1, figsize=(WIDTH_IN, 2.1 * len(series)), squeeze=False)
    for ax, s in zip(axes[:, 0], series):
        n = np.arange(len(s.impulse))
        ax.stem(n, s.impulse, basefmt=" ", markerfmt=".", label=reference, **s.style)
        if s.measured is not None:
            ax.plot(np.arange(len(s.measured)), s.measured, "x", color="k", ms=4, mew=0.7, label="板上运算")
            ax.legend()
        ax.set_title(s.label)
        ax.set_ylabel("$h[n]$")
    axes[-1, 0].set_xlabel("采样序号 n")
    if title:
        fig.suptitle(title)
    fig.tight_layout()
    _finish(fig, path)


def magnitude(series, path, *, fmax_hz, ylim=(-100, 5), marks_hz=()):
    fig, ax = plt.subplots(figsize=(WIDTH_IN, 2.8))
    for s in series:
        ax.plot(s.response.f / 1000.0, s.response.mag_db, label=s.legend, **s.style)
    for f in marks_hz:
        ax.axvline(f / 1000.0, color="0.5", lw=0.8, ls=":")
    ax.axhline(-3, color="0.5", lw=0.6, ls="--")
    ax.set_ylim(*ylim)
    ax.set_ylabel("幅度 / dB")
    _khz(ax, fmax_hz)
    ax.legend()
    _finish(fig, path)


def phase(series, path, *, fmax_hz):
    fig, ax = plt.subplots(figsize=(WIDTH_IN, 2.8))
    for s in series:
        keep = s.response.f <= fmax_hz
        ax.plot(s.response.f[keep] / 1000.0, s.response.phase_deg[keep], label=s.legend, **s.style)
    ax.set_ylabel("相位 / (°)")
    _khz(ax, fmax_hz)
    ax.legend()
    _finish(fig, path)


def group_delay(series, path, *, fmax_hz, fs):
    """Group delay in samples on the left axis, milliseconds on the right."""
    fig, ax = plt.subplots(figsize=(WIDTH_IN, 2.8))
    for s in series:
        keep = s.response.f <= fmax_hz
        ax.plot(s.response.f[keep] / 1000.0, s.response.gd[keep], label=s.legend, **s.style)
    ax.set_ylabel("群延迟 / 采样点")
    ax.set_ylim(bottom=0)
    right = ax.secondary_yaxis("right", functions=(lambda n: n / fs * 1000.0, lambda ms: ms * fs / 1000.0))
    right.set_ylabel("ms")
    _khz(ax, fmax_hz)
    ax.legend()
    _finish(fig, path)
