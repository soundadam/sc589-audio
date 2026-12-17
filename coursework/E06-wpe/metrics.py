"""Measures of reverberation, all against the known early part of the signal.

`target` is the direct sound plus the early reflections at the same
microphone, which WPE is meant to keep; both arguments are one channel,
aligned, at the same rate.
"""

import numpy as np
from scipy import signal

FRAME_S = 0.032
SHIFT_S = 0.016


def early_to_rest_db(target, x):
    """Energy of the early part over the energy of everything else left in x."""
    return 10.0 * np.log10(np.sum(target ** 2) / np.sum((x - target) ** 2))


def _power_frames(x, fs):
    n, hop = int(FRAME_S * fs), int(SHIFT_S * fs)
    frames = np.lib.stride_tricks.sliding_window_view(x, n)[::hop] * np.hanning(n)
    return np.abs(np.fft.rfft(frames, axis=1)) ** 2


def _active(p, range_db=40.0):
    """Frames whose energy is within range_db of the loudest one."""
    e = p.sum(axis=1)
    return e > e.max() * 10.0 ** (-range_db / 10.0)


def cepstral_distance_db(target, x, fs, order=24):
    """Mean cepstral distance over the target's active frames, from 0 to 10 dB.

    d = 10 / ln 10 * sqrt(2 sum_{n=1..order} (c_x[n] - c_t[n])^2) with c the
    real cepstrum of the frame's power spectrum, floored at -60 dB of its
    peak. c[0], the level, is left out.
    """
    pt, px = _power_frames(target, fs), _power_frames(x, fs)
    keep = _active(pt)

    def cepstrum(p):
        p = np.maximum(p, p.max(axis=1, keepdims=True) * 1e-6)
        return np.fft.irfft(0.5 * np.log(p), axis=1)[:, 1:order + 1]

    d = 2.0 * 10.0 / np.log(10.0) * np.sqrt(2.0 * ((cepstrum(px[keep]) - cepstrum(pt[keep])) ** 2).sum(axis=1))
    return float(np.mean(np.clip(d, 0.0, 10.0)))


def mel_bank(bands, n_fft, fs):
    """Triangular bands, equally spaced on the mel scale, on the rfft bins."""
    top = 2595.0 * np.log10(1.0 + fs / 2.0 / 700.0)
    edges = 700.0 * (10.0 ** (np.linspace(0.0, top, bands + 2) / 2595.0) - 1.0)
    f = np.arange(n_fft // 2 + 1) * fs / n_fft
    return np.stack([np.clip(np.minimum((f - a) / (b - a), (c - f) / (c - b)), 0.0, None)
                     for a, b, c in zip(edges[:-2], edges[1:-1], edges[2:])])


def fwseg_snr_db(target, x, fs, bands=23, gamma=0.2):
    """Frequency-weighted segmental SNR over the target's active frames (Hu and Loizou 2008).

    Per frame, the SNR of the band magnitudes in 23 mel bands, each limited to
    [-10, 35] dB and weighted by the target's band magnitude to the power 0.2.
    """
    pt, px = _power_frames(target, fs), _power_frames(x, fs)
    keep = _active(pt)
    bank = mel_bank(bands, int(FRAME_S * fs), fs)
    st = np.sqrt(pt[keep]) @ bank.T
    sx = np.sqrt(px[keep]) @ bank.T
    snr = 10.0 * np.log10(np.maximum(st ** 2, 1e-20) / np.maximum((st - sx) ** 2, 1e-20))
    weight = st ** gamma
    return float(np.mean((weight * np.clip(snr, -10.0, 35.0)).sum(axis=1) / weight.sum(axis=1)))


def decay_db(x, fs, smooth_s=0.02):
    """Short-time level in dB, for decay curves."""
    n = int(smooth_s * fs)
    e = signal.lfilter(np.ones(n) / n, 1.0, x ** 2)
    return 10.0 * np.log10(np.maximum(e, 1e-12))
