"""E05 figures and numbers for the report, from fdaf.c run on the Mac and the
board's logs when there are any.

    uv run coursework/E05-fdaf/design.py                  # the unknown systems
    make board EXPERIMENT=E05                             # optional, build/E05/board.log
    uv run --with pyserial coursework/E05-fdaf/live.py    # optional, build/E05/live.log
    uv run coursework/E05-fdaf/figures.py                 # writes build/E05/

results.tex holds the numbers the report quotes as LaTeX macros; the board's
are there only when its log is (\\BoardRun), and those of the identification
through the converters only when the live log is (\\LiveRun).
"""

import argparse
import math
from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np
from scipy import signal

import design
import fdaf
from dsplab import boardlog, cdsp, plot

REPO = design.REPO
OUT = REPO / "build" / "E05"

LEVEL = 0.25                # noise peak, as on the board
SECONDS = 2.0
SNR_DB = 60.0               # measurement noise added to d in the noisy runs
STEPS = (0.25, 0.5, 1.0)
WINDOW = design.LONG_TAPS   # samples per ERLE point, REPORT_WINDOW on the board

BLUE, ORANGE, RED, GREEN = "C0", "C1", "C3", "C2"


def _macro(name, value):
    return "\\newcommand{\\%s}{%s}\n" % (name, value)


def _db(value):
    return "\\num{%.1f}" % (round(float(value), 1) + 0.0)


def _sci(value):
    return "\\num{%.1e}" % value


def _int(value):
    return "\\num{%d}" % value


# Real multiplications of this firmware's code, counted as in E04: an N-point
# real FFT is an N/2-point complex radix-2 one plus the split pass.
def fft_muls(n_fft):
    m = n_fft // 2
    return 2 * m * int(math.log2(m)) + 4 * m


def ifft_muls(n_fft):
    m = n_fft // 2
    return 2 * m * int(math.log2(m)) + 2 * m


def fdaf_muls_per_sample(hop, parts, constrained=True):
    """Three transforms for the error, two per constrained partition; per bin and
    partition one product to filter and one for the gradient; S and the step."""
    n_fft, bins = 2 * hop, hop + 1
    total = 2 * fft_muls(n_fft) + ifft_muls(n_fft)
    total += 2 * 4 * parts * bins + (2 + 2 + 2) * bins
    if constrained:
        total += parts * (fft_muls(n_fft) + ifft_muls(n_fft) + hop)
    else:
        total += parts * 2 * bins
    return total / hop


def lms_muls_per_sample(taps):
    """Sample by sample in the time domain: filter and update, one each per tap."""
    return 2 * taps


def _finish(fig, name):
    fig.tight_layout()
    fig.savefig(OUT / name)
    plt.close(fig)


def _convergence(runs, name, ylabel="失配 / dB", ncol=2):
    fig, ax = plt.subplots(figsize=(plot.COLUMN_IN, 2.0))
    for label, every, db, style in runs:
        ax.plot((np.arange(len(db)) + 1) * every / design.SAMPLE_RATE, db, label=label, **style)
    ax.set_xlabel("时间 / s")
    ax.set_ylabel(ylabel)
    ax.set_xlim(left=0)
    plot.legend_above(ax, ncol)
    _finish(fig, name)


def _taps(panels, name):
    """Per panel: the true taps, the identified ones, and the size of their difference."""
    fig, axes = plt.subplots(len(panels), 1, figsize=(plot.COLUMN_IN, 1.3 * len(panels)), squeeze=False)
    for ax, (title, h, w) in zip(axes[:, 0], panels):
        n = np.arange(len(h))
        ax.plot(n, h, lw=1.2, color=BLUE, label="未知系统 h[n]")
        ax.plot(n, w, lw=0.7, ls="--", color=RED, label="辨识结果 w[n]")
        ax.set_title(title)
        ax.set_xlim(0, len(h) - 1)
        ax.legend(loc="upper right")
    axes[-1, 0].set_xlabel("抽头序号 n（%d Hz）" % design.SAMPLE_RATE)
    _finish(fig, name)


def simulate():
    """Figures and macros from fdaf.c on the Mac."""
    n = int(SECONDS * design.SAMPLE_RATE)
    hop, parts, long = design.HOP, design.PARTS, design.LONG_TAPS
    h_s, h_l = design.system(design.SHORT_TAPS), design.system(long)
    x = LEVEL * fdaf.noise(n)
    d_s, d_l = (signal.lfilter(h, 1.0, x) for h in (h_s, h_l))
    rng = np.random.default_rng(5)
    added = rng.standard_normal(n) * 10 ** (-SNR_DB / 20)

    def mis(d, h, b, p, mode="frequency", step=fdaf.STEP, every=None):
        _, _, taps = fdaf.run(x, d, b, p, mode, step, taps_every=every or b)
        return fdaf.misalignment_db(taps, h), taps[-1]

    s = ""
    # the plain filter: step sizes, with and without noise in d
    runs = []
    noisy = d_s + added * np.std(d_s)
    for step, colour in zip(STEPS, (GREEN, BLUE, ORANGE)):
        clean_db, w = mis(d_s, h_s, hop, 1, step=step)
        noisy_db, _ = mis(noisy, h_s, hop, 1, step=step)
        runs.append(("μ = %g" % step, hop, clean_db, dict(color=colour, lw=1.2)))
        runs.append(("μ = %g，d 含噪" % step, hop, noisy_db, dict(color=colour, lw=0.9, ls="--")))
        name = {0.25: "Quarter", 0.5: "Half", 1.0: "One"}[step]
        s += _macro("ShortNoisy%s" % name, _db(noisy_db[-40:].mean()))
        if step == fdaf.STEP:
            short_w = w
            s += _macro("ShortMis", _db(clean_db[-1]))
            s += _macro("ShortSixtyMs", "%.0f" % (1000 * (np.argmax(clean_db < -60) + 1) * hop / design.SAMPLE_RATE))
    _convergence(runs, "short.pdf", ncol=3)
    _taps([("%d 抽头，标准 FDAF" % design.SHORT_TAPS, h_s, short_w)], "short_taps.pdf")

    # the two ways of keeping the weights
    for mode, name in (("time", "ShortMisTime"), ("unconstrained", "ShortMisFree")):
        s += _macro(name, _db(mis(d_s, h_s, hop, 1, mode)[0][-1]))
    ya, _, wa = fdaf.run(x, d_s, hop, 1, "frequency")
    yb, _, wb = fdaf.run(x, d_s, hop, 1, "time")
    s += _macro("ModesDiffY", _sci(np.abs(ya - yb).max()))
    s += _macro("ModesDiffW", _sci(np.abs(wa - wb).max()))

    # the long system: partitioned against one long frame, and the constraint
    part_db, part_w = mis(d_l, h_l, hop, parts)
    long_db, long_w = mis(d_l, h_l, long, 1)
    free_db, _ = mis(d_l, h_l, hop, parts, "unconstrained")
    _convergence([
        ("分区 4×256，有约束", hop, part_db, dict(color=BLUE, lw=1.2)),
        ("标准 1024（FFT 2048）", long, long_db, dict(color=ORANGE, lw=1.2)),
        ("分区 4×256，无约束", hop, free_db, dict(color=RED, lw=1.2, ls="--")),
    ], "long.pdf")
    s += _macro("PartMis", _db(part_db[-1])) + _macro("LongMis", _db(long_db[-1])) + _macro("FreeMis", _db(free_db[-1]))

    # a filter too short for its system: the tail's lags wrap into the unconstrained weights
    for mode, name in (("frequency", "TooShortMis"), ("unconstrained", "TooShortFreeMis")):
        s += _macro(name, _db(mis(d_l, h_l[:hop], hop, 1, mode)[0][-40:].mean()))
    s += _macro("TooShortTailDb", _db(10 * np.log10(np.sum(h_l[hop:] ** 2) / np.sum(h_l ** 2))))

    # what the constraint removes: the gradient of partition 0 on a fresh filter
    m = 8
    frame = x[(m - 1) * hop:(m + 1) * hop]
    X = np.fft.rfft(frame)
    E = np.fft.rfft(np.concatenate([np.zeros(hop), d_s[m * hop:(m + 1) * hop]]))
    g = np.fft.irfft(X.conj() * E)
    g /= np.abs(g).max()
    fig, ax = plt.subplots(figsize=(plot.COLUMN_IN, 1.5))
    lag = np.arange(2 * hop)
    ax.plot(lag[:hop], g[:hop], lw=0.8, color=BLUE, label="保留：抽头 0–255 的梯度")
    ax.plot(lag[hop:], g[hop:], lw=0.8, color=RED, label="置零：循环相关的混叠")
    ax.axvline(hop, color="0.5", lw=0.8, ls=":")
    ax.set_xlabel("IFFT 输出序号")
    ax.set_ylabel("归一化梯度")
    ax.set_xlim(0, 2 * hop - 1)
    ax.legend(loc="upper right")
    _finish(fig, "gradient.pdf")

    # against double precision
    cut = 60 * hop
    worst = 0.0
    for b, p in ((hop, parts), (long, 1)):
        y, e, _ = fdaf.reference(x[:cut], d_l[:cut], b, p)
        cy, ce, _ = fdaf.run(x[:cut], d_l[:cut], b, p)
        worst = max(worst, np.abs(ce[b:len(e)] - e[:len(e) - b]).max(), np.abs(cy[b:len(y)] - y[:len(y) - b]).max())
    s += _macro("CErr", _sci(worst))
    return s, h_s, h_l


def plot_efficiency():
    fig, ax = plt.subplots(figsize=(plot.COLUMN_IN, 1.9))
    lengths = 2 ** np.arange(5, 13)
    ax.loglog(lengths, [lms_muls_per_sample(L) for L in lengths], "o-", ms=3, color=RED, label="时域 LMS")
    ax.loglog(lengths, [fdaf_muls_per_sample(int(L), 1) for L in lengths], "s-", ms=3, color=ORANGE,
              label="标准 FDAF，帧移 L")
    parted = [int(L) for L in lengths if L >= design.HOP]
    ax.loglog(parted, [fdaf_muls_per_sample(design.HOP, L // design.HOP) for L in parted], "^-", ms=3,
              color=BLUE, label="分区 FDAF，帧移 %d" % design.HOP)
    ax.set_xlabel("自适应滤波器长度 L / 抽头")
    ax.set_ylabel("每个样本的实数乘法")
    ax.legend()
    _finish(fig, "efficiency.pdf")


def board(run, h_s, h_l):
    """Figures and macros from the start-up report."""
    s = _macro("BoardRun", "")
    s += _macro("CclkMHz", "%.0f" % (run.cclk_hz / 1e6))
    budget = run.cclk_hz / design.SAMPLE_RATE
    s += _macro("CyclesBudget", _int(budget))
    s += _macro("BlockBudget", _int(budget * cdsp.BLOCK_FRAMES))
    c = run.cycles
    s += _macro("CycFftShort", _int(c["fft512"].cycles)) + _macro("CycFftLong", _int(c["fft2048"].cycles))
    names = {"fdaf256": "Short", "fdaf256_time": "ShortTime", "fdaf256_free": "ShortFree",
             "pfdaf1024": "Part", "pfdaf1024_free": "PartFree", "fdaf1024": "Long"}
    for key, macro in names.items():
        peak = c[key + "_peak"]
        s += _macro("Cyc" + macro, _int(c[key].cycles))
        s += _macro("Per" + macro, _int(c[key].per_sample))
        s += _macro("Peak" + macro, _int(peak.cycles))
        s += _macro("PeakLoad" + macro, "%.0f" % (100 * peak.per_sample / budget))
        s += _macro("BoardMis" + macro, _db(run.diffs[key]))
    s += _macro("CycRatio", "%.1f" % (c["pfdaf1024"].cycles / c["fdaf1024"].cycles))
    s += _macro("PeakRatio", "%.1f" % (c["fdaf1024_peak"].cycles / c["pfdaf1024_peak"].cycles))
    s += _macro("BoardMisChain", _db(run.diffs["chain"]))
    whole, peak = c["audio_process"], c["audio_process_peak"]
    s += _macro("AudioCycles", _int(whole.cycles)) + _macro("AudioFrames", "%d" % whole.frames)
    s += _macro("AudioLoad", "%.0f" % (100 * whole.per_sample / budget))
    s += _macro("AudioPeak", _int(peak.cycles))
    s += _macro("AudioPeakLoad", "%.0f" % (100 * peak.per_sample / budget))

    # the same run on the Mac: the same noise, systems and code
    t = run.traces
    worst = 0.0
    fig, ax = plt.subplots(figsize=(plot.COLUMN_IN, 1.6))
    for key, label, h, hop, parts, mode, colour in (
            ("pfdaf1024", "分区 4×256，有约束", h_l, design.HOP, design.PARTS, "frequency", BLUE),
            ("fdaf1024", "标准 1024（FFT 2048）", h_l, design.LONG_TAPS, 1, "frequency", ORANGE),
            ("pfdaf1024_free", "分区 4×256，无约束", h_l, design.HOP, design.PARTS, "unconstrained", RED)):
        trace = t["erle_" + key]
        x = LEVEL * fdaf.noise(len(trace) * WINDOW)
        y, e, _ = fdaf.run(x, signal.lfilter(h, 1.0, x), hop, parts, mode)
        mac = fdaf.erle_db(y + e, e, WINDOW)
        at = (np.arange(len(trace)) + 1) * WINDOW / design.SAMPLE_RATE
        skip = 1 if hop == WINDOW else 0    # the long frame's first window has no output
        ax.plot(at[skip:], mac[skip:], color=colour, lw=2.4, alpha=0.35)
        ax.plot(at[skip:], trace[skip:], color=colour, lw=0.9, label=label)
        above = (mac < 60) & (np.arange(len(mac)) >= skip)
        worst = max(worst, np.abs(mac - trace)[above].max())
    ax.set_xlabel("时间 / s")
    ax.set_ylabel("ERLE / dB")
    ax.set_xlim(left=0)
    ax.legend()
    _finish(fig, "board_erle.pdf")
    s += _macro("BoardTraceDiff", "%.2f" % worst)
    _taps([("标准 FDAF，%d 抽头，失配 %.1f dB" % (design.SHORT_TAPS, run.diffs["fdaf256"]), h_s, run.impulse["fdaf256"]),
           ("分区 FDAF，%d 抽头，失配 %.1f dB" % (design.LONG_TAPS, run.diffs["pfdaf1024"]), h_l,
            run.impulse["pfdaf1024"])], "board_taps.pdf")
    return s


def best_lag(w, h, span=design.BULK_DELAY):
    """Samples by which w comes after h, up to span either way, and w with that taken out."""
    def moved(lag):
        out = np.zeros(len(w))
        out[max(-lag, 0):len(w) - max(lag, 0)] = w[max(lag, 0):len(w) - max(-lag, 0)]
        return out

    lag = max(range(-span, span + 1), key=lambda n: moved(n) @ h)
    return lag, moved(lag)


def live_run(run, h_l):
    """What the board identified through its converters; None unless it is the system.

    The two channels need not be framed on the same sample, so a whole-sample
    offset between them is found first and reported.
    """
    lag, w = best_lag(run.impulse["live"], h_l)
    gain = w @ h_l / (h_l @ h_l)
    corr = np.corrcoef(w, h_l)[0, 1]
    if corr < 0.9:
        print("live.log: the taps do not match the system (correlation %.2f); left out of the report" % corr)
        return None
    s = _macro("LiveRun", "")
    s += _macro("LiveCorr", "%.4f" % corr) + _macro("LiveGain", "%.3f" % gain)
    s += _macro("LiveLag", "%d" % lag) + _macro("LiveLead", "%d" % -lag)
    s += _macro("LiveMis", _db(fdaf.misalignment_db(w / gain, h_l)))
    _, x, d, e = run.levels[-1] if run.levels else (0, np.nan, np.nan, np.nan)
    s += _macro("LiveErle", _db(10 * np.log10(d / e))) + _macro("LiveXDb", _db(10 * np.log10(x)))
    fig, axes = plt.subplots(2, 1, figsize=(plot.COLUMN_IN, 2.3))
    n = np.arange(len(h_l))
    axes[0].plot(n, h_l, lw=1.2, color=BLUE, label="未知系统 h[n]")
    axes[0].plot(n, w / gain, lw=0.7, ls="--", color=RED, label="经 DAC/ADC 辨识，已对齐")
    axes[0].set_xlabel("抽头序号 n")
    axes[0].legend(loc="upper right")
    f = np.fft.rfftfreq(len(h_l), 1 / design.SAMPLE_RATE) / 1000
    H, W = np.fft.rfft(h_l), np.fft.rfft(w / gain)
    s += _macro("LiveRipple", "%.1f" % np.max(np.abs(20 * np.log10(np.abs(W / H)))))
    axes[1].plot(f, 20 * np.log10(np.abs(W / H)), lw=0.8, color=RED)
    axes[1].set_xlabel("频率 / kHz")
    axes[1].set_ylabel("$|W/H|$ / dB")
    axes[1].set_xlim(0, design.SAMPLE_RATE / 2000)
    _finish(fig, "live.pdf")
    return s


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--log", type=Path, default=OUT / "board.log", help="console log from make board")
    parser.add_argument("--live", type=Path, default=OUT / "live.log", help="what live.py saved")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    plot.two_column()

    hop, parts, long = design.HOP, design.PARTS, design.LONG_TAPS
    s = "% Generated by coursework/E05-fdaf/figures.py; do not edit.\n"
    for name, value in (("SampleRate", design.SAMPLE_RATE), ("BlockFrames", cdsp.BLOCK_FRAMES),
                        ("FftLen", design.FFT_LEN), ("Hop", hop), ("Parts", parts), ("ShortTaps", design.SHORT_TAPS),
                        ("LongTaps", long), ("LongFftLen", 2 * long), ("BulkDelay", design.BULK_DELAY)):
        s += _macro(name, "%d" % value)
    s += _macro("DecayDb", "%.0f" % design.DECAY_DB) + _macro("SnrDb", "%.0f" % SNR_DB)
    s += _macro("Step", "%g" % fdaf.STEP) + _macro("NoiseLevel", "%g" % LEVEL) + _macro("SimSeconds", "%g" % SECONDS)
    s += _macro("HopMs", "%.2f" % (1000 * hop / design.SAMPLE_RATE))
    s += _macro("LongHopMs", "%.2f" % (1000 * long / design.SAMPLE_RATE))
    s += _macro("ShortMuls", "%.0f" % fdaf_muls_per_sample(hop, 1))
    s += _macro("PartMuls", "%.0f" % fdaf_muls_per_sample(hop, parts))
    s += _macro("PartFreeMuls", "%.0f" % fdaf_muls_per_sample(hop, parts, False))
    s += _macro("LongMuls", "%.0f" % fdaf_muls_per_sample(long, 1))
    s += _macro("ShortLmsMuls", "%d" % lms_muls_per_sample(hop)) + _macro("LongLmsMuls", "%d" % lms_muls_per_sample(long))
    simulated, h_s, h_l = simulate()
    s += simulated
    plot_efficiency()

    notes = []
    if args.log.exists():
        run = boardlog.read(args.log)
        if "pfdaf1024" in run.diffs:
            s += board(run, h_s, h_l)
        else:
            notes.append("board.log is not E05's")
    else:
        notes.append("no board log")
    live = live_run(boardlog.read(args.live), h_l) if args.live.exists() else None
    if live:
        s += live
    else:
        notes.append("no live identification")
    (OUT / "results.tex").write_text(s)
    print("wrote %s%s" % (OUT.relative_to(REPO), " (%s)" % ", ".join(notes) if notes else ""))


if __name__ == "__main__":
    main()
