"""E06 simulation, figures and numbers for the report, from wpesim, the dsp/
code run on the Mac, and the board log when there is one.

    uv run coursework/E06-wpe/design.py      # settings for the firmware
    make board EXPERIMENT=E06                # optional, writes build/E06/board.log
    uv run coursework/E06-wpe/figures.py     # writes build/E06/

The report shows that the algorithm works and what it is worth with the Python
simulation (wpesim, double precision, at 16 kHz), and then that the firmware's C
does the same (dsplab.cdsp, test_chain.reference). results.tex holds the
numbers the report quotes as LaTeX macros; the board's are there only when the
log is, and the report shows a placeholder otherwise.

Also writes reverb_2ch_48k.wav, reverberant speech at two microphones to play
into the board, and what the C makes of it, dereverb_2ch_48k.wav.
"""

import argparse
from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np
from scipy import signal
from scipy.io import wavfile

import design
import metrics
import room
import wpesim
from dsplab import boardlog, cdsp, plot
from test_chain import decimate, interpolate, prototype, reference

REPO = design.REPO
OUT = REPO / "build" / "E06"
BOARD_LOG = OUT / "board.log"

FS = design.LOW_RATE
N_FFT = design.FFT_LEN
EARLY_S = design.DELAY * design.HOP / FS

# Nominal reverberation times; the report quotes what rt60_of() measures
RT60S = (0.3, 0.6, 0.9)
MAIN_RT60 = 0.6
# Peak of the dry speech
SPEECH_PEAK = 0.2
SNRS_DB = (30, 20, 10)
TAPS_SWEEP = (2, 4, 6, 8, 10)
DELAY_SWEEP = (1, 2, 3, 4)
BATCH_ITERATIONS = 3
# and once with more, to see whether they have converged
MORE_ITERATIONS = 6

# One 512-point FFT on the board, from E04's run (coursework/E04-overlap-save/README.md)
E04_FFT_CYCLES = 36144
CCLK_HZ = 450e6

INPUT_STYLE = {"color": "0.55"}
BATCH_STYLE = {"color": "C1"}
ONLINE_STYLE = {"color": "C0"}
MEASURED_STYLE = {"color": "C3"}

# The signal of platform/report_e06.c
REPORT_HOPS, REPORT_BURST, REPORT_PERIOD, REPORT_TAIL = 180, 12, 36, 128
REPORT_ECHOES, REPORT_ECHO_GAIN, REPORT_LEVEL = (2400, 2832), 0.7, 0.125
NOISE_SEED = 2463534242


def _macro(name, value):
    return "\\newcommand{\\%s}{%s}\n" % (name, value)


def _num(value, digits=1):
    return "\\num{%.*f}" % (digits, round(value, digits) + 0.0)


def _sci(value):
    return "\\num{%.1e}" % value


def _count(value):
    return "\\num{%d}" % round(value)


# Real multiplications of this firmware's code. fft_muls: see E04's figures.py;
# the window adds N to each transform and the inverse's scaling another N.
def fft_muls(n_fft):
    m = n_fft // 2
    return 2 * m * int(np.log2(m)) + 4 * m


def bin_muls(taps, channels):
    """WpeBinUpdate(): prediction, variance, gain, and the two rank-one steps on P and G."""
    size = taps * channels
    product = 4 * size ** 2 - 2 * size              # g = P u on the packed half
    downdate = 5 * size + 3 * size * (size - 1)     # P - s v v^H, scaled
    filters = channels * (4 * size + 2)             # G + g y^H
    return 4 * size * channels + 2 * channels + product + 2 * size + 2 * (downdate + filters)


def frame_muls(taps, channels):
    transforms = channels * (2 * fft_muls(N_FFT) + 3 * N_FFT)
    return design.BINS * bin_muls(taps, channels) + transforms


def online(x, **changes):
    return wpesim.istft(wpesim.recursive(wpesim.stft(x, N_FFT), design.tuning(**changes)), N_FFT)


def offline(x, iterations=BATCH_ITERATIONS):
    return wpesim.istft(wpesim.batch(wpesim.stft(x, N_FFT), design.DELAY, design.TAPS, iterations), N_FFT)


def scores(target, x):
    """(early to rest, cepstral distance, fwSegSNR) of channel 0, all dB."""
    n = min(len(target), len(x))
    t, y = target[:n, 0], x[:n, 0]
    return (metrics.early_to_rest_db(t, y), metrics.cepstral_distance_db(t, y, FS), metrics.fwseg_snr_db(t, y, FS))


def segment_err(target, x, seconds=1.0):
    """Early-to-rest ratio of channel 0 in successive segments; NaN where the target pauses."""
    n = int(seconds * FS)
    out = []
    for at in range(0, min(len(target), len(x)) - n + 1, n):
        t, y = target[at:at + n, 0], x[at:at + n, 0]
        out.append(metrics.early_to_rest_db(t, y) if np.mean(t ** 2) > 1e-3 * np.mean(target[:, 0] ** 2) else np.nan)
    return np.array(out)


def plot_room(h, path):
    direct = int(np.argmax(np.abs(h[:, 0])))
    ms = (np.arange(len(h)) - direct) / FS * 1000.0
    decay = np.cumsum(h[::-1, 0] ** 2)[::-1]
    early = ms < EARLY_S * 1000.0
    fig, axes = plt.subplots(2, 1, figsize=(plot.COLUMN_IN, 2.5), sharex=True)
    axes[0].plot(ms[early], h[early, 0], lw=0.7, label="直达声与早期反射", **ONLINE_STYLE)
    axes[0].plot(ms[~early], h[~early, 0], lw=0.7, label="晚期混响", **MEASURED_STYLE)
    axes[0].set_ylabel("$h[n]$")
    axes[0].legend(loc="upper right")
    axes[1].plot(ms, 10.0 * np.log10(decay / decay[0]), **ONLINE_STYLE)
    axes[1].set_ylim(-60, 3)
    axes[1].set_ylabel("剩余能量 / dB")
    axes[1].set_xlabel("直达声之后的时间 / ms")
    fig.tight_layout()
    fig.savefig(path)
    plt.close(fig)


def plot_spectrograms(panels, path, start_s, stop_s):
    fig, axes = plt.subplots(len(panels), 1, figsize=(plot.COLUMN_IN, 1.15 * len(panels)), sharex=True)
    top = None
    for ax, (label, x) in zip(axes, panels):
        f, t, s = signal.spectrogram(x[int(start_s * FS):int(stop_s * FS)], FS, "hann", 512, 384, mode="magnitude")
        db = 20.0 * np.log10(np.maximum(s, 1e-9))
        top = db.max() if top is None else top
        im = ax.pcolormesh(t + start_s, f / 1000.0, db - top, vmin=-60, vmax=0, cmap="magma", rasterized=True,
                           shading="auto")
        ax.set_ylim(0, 6)
        ax.grid(False)
        ax.set_title(label)
        ax.set_ylabel("频率 / kHz")
    axes[-1].set_xlabel("时间 / s")
    fig.tight_layout()
    fig.colorbar(im, ax=list(axes), label="dB", fraction=0.03, pad=0.02)
    fig.savefig(path, dpi=200)
    plt.close(fig)


def plot_convergence(series, path):
    fig, ax = plt.subplots(figsize=(plot.COLUMN_IN, 1.8))
    for label, values, style in series:
        ax.plot(np.arange(len(values)) + 0.5, values, "o-", ms=3, label=label, **style)
    ax.set_xlabel("时间 / s")
    ax.set_ylabel("早期与其余能量比 / dB")
    plot.legend_above(ax, 3)
    fig.savefig(path)
    plt.close(fig)


def plot_sweeps(taps, delays, path):
    fig, axes = plt.subplots(1, 2, figsize=(plot.COLUMN_IN, 1.5))
    for i, rt in enumerate(RT60S):
        axes[0].plot(TAPS_SWEEP, taps[rt], "o-", ms=3, color="C%d" % i, label="标称 %.1f s" % rt)
        axes[1].plot(DELAY_SWEEP, delays[rt], "o-", ms=3, color="C%d" % i, label="标称 %.1f s" % rt)
    axes[0].axvline(design.TAPS, color="0.5", lw=0.8, ls=":")
    axes[1].axvline(design.DELAY, color="0.5", lw=0.8, ls=":")
    axes[0].set_xlabel("每声道抽头数 K（D = %d）" % design.DELAY)
    axes[1].set_xlabel("延迟 D（K = %d）" % design.TAPS)
    axes[1].set_xticks(DELAY_SWEEP)
    axes[0].set_ylabel("早期与其余能量比 / dB")
    fig.tight_layout()
    plot.legend_above(axes[0], 3)    # spans both axes, so the layout must not fit it into one
    fig.savefig(path)
    plt.close(fig)


def noise(n):
    """The first n samples of dsp/noise.h."""
    out = np.empty(n, dtype=np.float32)
    state = NOISE_SEED
    for i in range(n):
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        out[i] = np.float32(state - (1 << 32) if state >> 31 else state) * np.float32(2.0 ** -31)
    return out


def board_signal():
    """The codec input of report_e06.c, frames x 4, in its float32 arithmetic."""
    frames = design.HOP * design.FACTOR
    hop = np.arange(REPORT_HOPS * frames) // frames
    level = np.where(hop % REPORT_PERIOD < REPORT_BURST, np.float32(REPORT_LEVEL), np.float32(0.0))
    dry = level * noise(len(hop))
    x = np.zeros((len(hop), 4))
    gain = np.float32(REPORT_ECHO_GAIN)
    for c, echo in enumerate(REPORT_ECHOES):
        ring = np.zeros(echo, dtype=np.float32)
        for at in range(0, len(dry), echo):
            part = dry[at:at + echo]
            ring[:len(part)] = part + gain * ring[:len(part)]
            x[at:at + echo, c] = np.trunc(ring[:len(part)] * np.float32(8388608.0))
    return cdsp.from_s24(x)


def board_expected():
    """What report_e06.c should print as its traces, from the same C on the Mac."""
    y = cdsp.process(board_signal(), experiment=6)
    hops = y.reshape(REPORT_HOPS, design.HOP * design.FACTOR, 4)
    return {"in": np.mean(hops[:, :, 2] ** 2, axis=1), "out": np.mean(hops[:, :, 0] ** 2, axis=1),
            "tail": hops[-1, :REPORT_TAIL, 0]}


def plot_board(run, expect, path):
    fig, axes = plt.subplots(2, 1, figsize=(plot.COLUMN_IN, 2.3))
    t = np.arange(REPORT_HOPS) * design.HOP / FS
    for name, label, style in (("in", "输出 2（未处理）", INPUT_STYLE), ("out", "输出 0（去混响）", ONLINE_STYLE)):
        axes[0].plot(t, 10.0 * np.log10(np.maximum(run.traces[name], 1e-12)), label="板上，" + label, **style)
        axes[0].plot(t, 10.0 * np.log10(np.maximum(expect[name], 1e-12)), "k:", lw=0.8)
    axes[0].plot([], [], "k:", lw=0.8, label="Mac 上同一份 C")
    axes[0].set_xlabel("时间 / s")
    axes[0].set_ylabel("每帧移的均方 / dB")
    n = np.arange(REPORT_TAIL)
    axes[1].plot(n, expect["tail"], lw=1.2, label="Mac 上同一份 C", **ONLINE_STYLE)
    axes[1].plot(n, run.traces["tail"], lw=0.8, ls="--", label="板上", **MEASURED_STYLE)
    axes[1].set_xlabel("最后一个帧移里的采样序号 n（%d Hz）" % design.SAMPLE_RATE)
    axes[1].set_ylabel("输出 0")
    plot.legend_above(axes[1], 2)
    fig.tight_layout()
    plot.legend_above(axes[0], 2)    # wider than the axes
    fig.savefig(path)
    plt.close(fig)


def decay_gap(traces):
    """Mean drop of the output below the input in the second half of each pause, last two bursts, dB."""
    hop = np.arange(REPORT_HOPS)
    late = (hop >= REPORT_HOPS - 2 * REPORT_PERIOD) & (hop % REPORT_PERIOD >= (REPORT_BURST + REPORT_PERIOD) // 2)
    return float(np.mean(10.0 * np.log10(traces["in"][late] / traces["out"][late])))


def board_macros(run, expect):
    s = _macro("BoardRun", "")
    s += _macro("CclkMHz", "%.0f" % (run.cclk_hz / 1e6))
    s += _macro("BoardTailErr", _sci(np.abs(run.traces["tail"] - expect["tail"]).max()))
    s += _macro("BoardTailPeak", _sci(np.abs(expect["tail"]).max()))
    level = [np.abs(10.0 * np.log10(np.maximum(run.traces[k], 1e-12) / np.maximum(expect[k], 1e-12))).max()
             for k in ("in", "out")]
    s += _macro("BoardLevelErr", _num(max(level), 3))
    s += _macro("BoardGap", _num(decay_gap(run.traces)))
    c = run.cycles
    for key, macro in {"fft512": "Fft", "ifft512": "Ifft", "wpe_bin": "Bin", "resample": "Resample",
                       "audio_process": "Audio", "audio_process_peak": "Peak"}.items():
        s += _macro(macro + "Cycles", _count(c[key].cycles))
    frame = c["audio_process"].cycles - c["resample"].cycles
    s += _macro("FrameCycles", _count(frame))
    s += _macro("BinPerMul", "%.1f" % (c["wpe_bin"].cycles / bin_muls(design.TAPS, design.CHANNELS)))
    for key, macro in (("audio_process", "AudioLoad"), ("audio_process_peak", "PeakLoad")):
        budget = run.cclk_hz / design.SAMPLE_RATE * c[key].frames
        s += _macro(macro, "%.0f" % (100.0 * c[key].cycles / budget))
        s += _macro(macro.replace("Load", "Budget"), _count(budget))
    return s


def write_wav(path, x):
    wavfile.write(path, design.SAMPLE_RATE, np.round(np.clip(x, -1.0, 1.0) * 32767.0).astype(np.int16))


def simulate(dry):
    """Everything the report says about the algorithm: macros, and the signals of the main room."""
    s = ""
    words = dict(zip(RT60S, ("Short", "Mid", "Long")))
    by_taps, by_delay = {}, {}
    main_room = None
    for rt in RT60S:
        h = room.image_rir(room.Room(), rt, FS)
        early, _ = room.split(h, FS, EARLY_S)
        x, target = room.reverberate(dry, h), room.reverberate(dry, early)
        y, z = online(x), offline(x)
        s += _macro("Rt" + words[rt], "%.2f" % room.rt60_of(h[:, :1], FS))
        for label, out in (("In", x[:len(y)]), ("Batch", z), ("Online", y)):
            for metric, value in zip(("Err", "Cd", "Fw"), scores(target, out)):
                s += _macro(label + metric + words[rt], _num(value))
        by_taps[rt] = [scores(target, online(x, taps=k))[0] for k in TAPS_SWEEP]
        by_delay[rt] = [scores(target, online(x, delay=d))[0] for d in DELAY_SWEEP]
        if rt == MAIN_RT60:
            main_room = (h, x, target, y, z)
    plot_sweeps(by_taps, by_delay, OUT / "sweeps.pdf")

    h, x, target, y, z = main_room
    plot_room(h, OUT / "room.pdf")
    plot_convergence([("未处理", segment_err(target, x[:len(y)]), INPUT_STYLE),
                      ("批处理 WPE", segment_err(target, z), BATCH_STYLE),
                      ("在线 WPE", segment_err(target, y), ONLINE_STYLE)], OUT / "convergence.pdf")

    s += _macro("MoreIterations", "%d" % MORE_ITERATIONS)
    s += _macro("MoreErr", _num(scores(target, offline(x, MORE_ITERATIONS))[0]))

    # where it helps less, or costs something
    rng = np.random.default_rng(0)
    white = rng.standard_normal(x.shape) * x.std()
    for snr, word in zip(SNRS_DB, ("High", "Mid", "Low")):
        v = x + white * 10.0 ** (-snr / 20.0)
        s += _macro("Noise" + word + "Snr", "%d" % snr)
        for label, out in (("In", v[:len(y)]), ("Online", online(v))):
            err, cd, fw = scores(target, out)
            s += _macro("Noise%s%sErr" % (word, label), _num(err)) + _macro("Noise%s%sCd" % (word, label), _num(cd))
            s += _macro("Noise%s%sFw" % (word, label), _num(fw))
    same = np.stack([x[:, 0], x[:, 0]], axis=1)
    s += _macro("SameErr", _num(scores(target, online(same))[0]))
    dry2 = np.stack([dry, dry], axis=1)
    s += _macro("DryErr", _num(scores(dry2, online(dry2))[0]))
    smaller = online(x * 0.1) / 0.1
    s += _macro("QuietErr", _num(scores(target, smaller)[0]))
    s += _macro("ForgetS", "%.1f" % (design.HOP / FS / (1.0 - design.FORGET)))
    return s, main_room


def check_c(x, target):
    """The C chain on the main room's signal against the reference, and what it scores."""
    frames = len(x) * design.FACTOR // cdsp.BLOCK_FRAMES * cdsp.BLOCK_FRAMES
    high, high_target = (signal.resample_poly(v, design.FACTOR, 1, axis=0)[:frames] for v in (x, target))
    y = cdsp.process(np.hstack([high, np.zeros_like(high)]), experiment=6)
    clean, delayed, complete = reference(cdsp.from_s24(cdsp.to_s24(high)))
    s = _macro("ChainErr", _sci(np.abs(y[:complete, :2] - clean[:complete]).max()))
    s += _macro("DelayErr", _sci(np.abs(y[:, 2:] - delayed).max()))
    s += _macro("ChainRms", _sci(np.sqrt(np.mean(clean[:complete] ** 2))))
    s += _macro("SignalS", "%.0f" % (len(high) / design.SAMPLE_RATE))
    # the outputs are band-limited below 8 kHz: every third sample gives the low rate again
    ref = interpolate(decimate(high_target), frames)[:complete:design.FACTOR]
    for label, channel in (("In", 2), ("Online", 0)):
        for metric, value in zip(("Err", "Cd", "Fw"), scores(ref, y[:complete:design.FACTOR, channel:channel + 1])):
            s += _macro("Chain" + label + metric, _num(value))
    blocked = cdsp.process(np.hstack([high, np.zeros_like(high)]), experiment=6, block=7)
    s += _macro("BlockInvariant", "相同" if np.array_equal(y, blocked) else "不同")
    write_wav(OUT / "reverb_2ch_48k.wav", high)
    write_wav(OUT / "dereverb_2ch_48k.wav", y[:, :2])
    low = [ref[:, 0]] + [y[:complete:design.FACTOR, c] for c in (2, 0)]
    plot_spectrograms(list(zip(("早期部分（目标）", "混响信号（输出 2，未处理）", "在线 WPE（输出 0，C 代码）"), low)),
                      OUT / "spectrogram.pdf", 12.0, 16.0)
    return s


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--log", type=Path, default=BOARD_LOG, help="console log from make board")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    plot.two_column()

    dry, spoken = room.speech(FS, OUT)
    dry = SPEECH_PEAK * dry
    s = "% Generated by coursework/E06-wpe/figures.py; do not edit.\n"
    s += _macro("Speech", "macOS 的 \\texttt{say} 合成的中英文语音" if spoken else "合成的类语音信号（本机没有 \\texttt{say}）")
    sim, (h, x, target, _, _) = simulate(dry)
    s += sim + check_c(x, target)

    proto_delay = 2 * ((len(prototype()) - 1) / 2) / design.SAMPLE_RATE
    size = design.TAPS * design.CHANNELS
    budget = CCLK_HZ / design.SAMPLE_RATE * cdsp.BLOCK_FRAMES
    blocks = design.HOP * design.FACTOR // cdsp.BLOCK_FRAMES
    per_mul = E04_FFT_CYCLES / fft_muls(N_FFT)
    muls = frame_muls(design.TAPS, design.CHANNELS)
    for name, value in (
            ("SampleRate", design.SAMPLE_RATE), ("LowRate", FS), ("Factor", design.FACTOR), ("FftLen", N_FFT),
            ("Hop", design.HOP), ("Bins", design.BINS), ("Channels", design.CHANNELS), ("Delay", design.DELAY),
            ("Taps", design.TAPS), ("Size", size), ("BlockFrames", cdsp.BLOCK_FRAMES), ("HopBlocks", blocks),
            ("Iterations", BATCH_ITERATIONS)):
        s += _macro(name, "%d" % value)
    s += _macro("HopMs", "%.0f" % (1000.0 * design.HOP / FS))
    s += _macro("FrameMs", "%.0f" % (1000.0 * N_FFT / FS))
    s += _macro("EarlyMs", "%.0f" % (1000.0 * EARLY_S))
    s += _macro("ReachMs", "%.0f" % (1000.0 * (design.DELAY + design.TAPS + 1) * design.HOP / FS))
    s += _macro("Forget", "%g" % design.FORGET)
    s += _macro("FloorDb", "%.0f" % design.FLOOR_DBFS)
    s += _macro("Load", "%g" % design.LOAD)
    s += _macro("WpeDelayMs", "%.0f" % (1000.0 * design.LATENCY / FS))
    s += _macro("ChainDelayMs", "%.1f" % (1000.0 * (design.LATENCY / FS + proto_delay)))
    s += _macro("CovKb", "%.0f" % (design.BINS * size ** 2 * 4 / 1024))
    s += _macro("CovFullKb", "%.0f" % (design.BINS * 2 * size ** 2 * 4 / 1024))
    s += _macro("CovEightKb", "%.0f" % (design.BINS * (8 * design.CHANNELS) ** 2 * 4 / 1024))
    s += _macro("FilterKb", "%.0f" % (design.BINS * size * design.CHANNELS * 8 / 1024))
    s += _macro("PastKb", "%.0f" % (design.BINS * (design.DELAY + design.TAPS - 1) * design.CHANNELS * 8 / 1024))
    s += _macro("BinMuls", _count(bin_muls(design.TAPS, design.CHANNELS)))
    s += _macro("FrameMuls", _count(muls))
    s += _macro("FftPerMul", "%.1f" % per_mul)
    s += _macro("EFftCycles", _count(E04_FFT_CYCLES))
    s += _macro("EstimateCycles", _count(round(muls * per_mul / blocks, -3)))
    s += _macro("EstimateLoad", "%.0f" % (100.0 * muls * per_mul / blocks / budget))
    s += _macro("BlockBudget", _count(budget))

    expect = board_expected()
    s += _macro("MacGap", _num(decay_gap(expect)))
    try:
        run = boardlog.read(args.log)
    except FileNotFoundError:
        run = None
    if run is not None and "tail" in run.traces:
        plot_board(run, expect, OUT / "board.pdf")
        s += board_macros(run, expect)
    else:
        run = None

    (OUT / "results.tex").write_text(s)
    print("wrote %s%s" % (OUT.relative_to(REPO), "" if run else " (no board log)"))


if __name__ == "__main__":
    main()
