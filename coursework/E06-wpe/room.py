"""Reverberant test signals: dry speech, and room impulse responses by the image method.

The courseware suggests making the reverberant recording in an audio editor.
Here it is computed instead, so that the direct sound and the early
reflections are also known on their own and the result can be measured.

The speech is spoken by macOS `say` into build/E06/ and never committed.
Without `say`, speech_like() stands in: voiced and unvoiced bursts with
pauses, enough to exercise the algorithm but not to judge speech by.
"""

import shutil
import subprocess
import warnings
from dataclasses import dataclass

import numpy as np
from scipy import signal
from scipy.io import wavfile

SPEED_OF_SOUND = 343.0

# What the voices read: (voice, text) pairs, one utterance after the other
SCRIPT = (
    ("Tingting", "今天的实验是混响消除。房间里的声音会在墙面之间来回反射，听起来含混不清。"),
    ("Samantha", "The reflections that arrive late smear one syllable into the next. "
                 "Linear prediction from delayed frames can remove most of them."),
    ("Tingting", "数字信号处理器每十六毫秒处理一帧，先预测晚期混响，再把它从观测信号里减掉。"),
)
PAUSE_S = 0.4


def speech_like(seconds, fs, seed=6):
    """Speech-shaped test signal: harmonic and noise bursts through two resonances, with pauses."""
    rng = np.random.default_rng(seed)
    n = int(seconds * fs)
    out = np.zeros(n)
    at = 0
    while at < n:
        length = int(rng.uniform(0.08, 0.3) * fs)
        t = np.arange(length) / fs
        f0 = rng.uniform(100.0, 220.0) * (1.0 + 0.1 * t / t[-1])
        if rng.random() < 0.7:
            burst = signal.sawtooth(2.0 * np.pi * np.cumsum(f0) / fs) + 0.05 * rng.standard_normal(length)
        else:
            burst = 0.5 * rng.standard_normal(length)
        for centre in (rng.uniform(300.0, 900.0), rng.uniform(1000.0, 3000.0)):
            b, a = signal.iirpeak(centre, 3.0, fs=fs)
            burst = burst + 3.0 * signal.lfilter(b, a, burst)
        burst *= np.hanning(length)
        stop = min(n, at + length)
        out[at:stop] += burst[:stop - at]
        at += length + int(rng.choice([0.02, 0.05, 0.25], p=[0.5, 0.3, 0.2]) * fs)
    return out / np.abs(out).max()


def speech(fs, cache):
    """SCRIPT read aloud at fs, peak 1.0; the spoken file is kept in directory `cache`.

    Returns (samples, True), or (speech_like(), False) where `say` is missing.
    """
    if shutil.which("say") is None:
        return speech_like(20.0, fs), False
    pieces = []
    cache.mkdir(parents=True, exist_ok=True)
    for i, (voice, text) in enumerate(SCRIPT):
        path = cache / ("say-%d.wav" % i)
        if not path.exists():
            subprocess.run(["say", "-v", voice, "-o", str(path), "--data-format=LEI16@%d" % fs, text], check=True)
        with warnings.catch_warnings():
            # say adds chunks of its own that scipy does not know
            warnings.simplefilter("ignore", wavfile.WavFileWarning)
            rate, x = wavfile.read(path)
        if rate != fs:
            raise ValueError("%s is at %d Hz, expected %d; delete it" % (path, rate, fs))
        pieces += [x / 32768.0, np.zeros(int(PAUSE_S * fs))]
    x = np.concatenate(pieces)
    return x / np.abs(x).max(), True


@dataclass(frozen=True)
class Room:
    """Shoebox room; metres, with one absorption for all six walls."""

    size: tuple = (6.0, 5.0, 3.0)
    source: tuple = (4.6, 3.4, 1.6)
    mics: tuple = ((2.0, 1.9, 1.2), (2.1, 1.9, 1.2))


def reflection_for(room, rt60):
    """Wall reflection coefficient that gives rt60 seconds by Eyring's formula."""
    lx, ly, lz = room.size
    volume = lx * ly * lz
    surface = 2.0 * (lx * ly + ly * lz + lx * lz)
    absorption = 1.0 - np.exp(-0.161 * volume / (surface * rt60))
    return np.sqrt(1.0 - absorption)


def image_rir(room, rt60, fs, seconds=None):
    """Impulse responses source -> microphones by Allen and Berkley's image method.

    Each image source at distance r adds beta^reflections / (4 pi r) at the
    delay r / c, spread over a windowed sinc so the delay need not be a whole
    number of samples. Returns samples x microphones, scaled so that the
    direct sound at the first microphone has height 1.
    """
    seconds = rt60 if seconds is None else seconds
    n = int(seconds * fs)
    beta = reflection_for(room, rt60)
    size = np.array(room.size)
    reach = np.ceil(SPEED_OF_SOUND * seconds / (2.0 * size)).astype(int)
    grids = np.meshgrid(*[np.arange(-r, r + 1) for r in reach], indexing="ij")
    shift = np.stack([g.ravel() for g in grids], axis=1)
    half = 16
    taps = np.arange(-half, half + 1)
    out = np.zeros((n + 2 * half + 2, len(room.mics)))
    for m, mic in enumerate(room.mics):
        for parity in np.ndindex(2, 2, 2):
            p = np.array(parity)
            image = (1 - 2 * p) * np.array(room.source) + 2.0 * shift * size
            r = np.linalg.norm(image - np.array(mic), axis=1)
            bounces = np.abs(shift - p).sum(axis=1) + np.abs(shift).sum(axis=1)
            delay = r / SPEED_OF_SOUND * fs
            keep = delay < n
            delay, gain = delay[keep], (beta ** bounces[keep]) / (4.0 * np.pi * r[keep])
            whole = np.floor(delay).astype(int)
            x = taps[None, :] - (delay - whole)[:, None]
            pulse = np.sinc(x) * (0.5 + 0.5 * np.cos(np.pi * np.clip(x / (half + 1), -1, 1)))
            np.add.at(out[:, m], (whole[:, None] + taps[None, :] + half).ravel(), (gain[:, None] * pulse).ravel())
    out = out[half:half + n]
    # the image sum has a slowly varying offset no real room has
    out = signal.sosfilt(signal.butter(2, 50.0, "highpass", fs=fs, output="sos"), out, axis=0)
    direct = int(round(np.linalg.norm(np.array(room.source) - np.array(room.mics[0])) / SPEED_OF_SOUND * fs))
    return out / np.abs(out[direct - 2:direct + 3, 0]).max()


def rt60_of(h, fs):
    """RT60 from Schroeder's backward integration, fitted between -5 and -25 dB."""
    decay = np.cumsum(h[::-1] ** 2)[::-1]
    db = 10.0 * np.log10(decay / decay[0])
    i, j = np.argmax(db < -5.0), np.argmax(db < -25.0)
    slope = np.polyfit(np.arange(i, j) / fs, db[i:j], 1)[0]
    return -60.0 / slope


def split(h, fs, early_s):
    """h cut into its part up to early_s after the direct sound, and the rest."""
    direct = int(np.argmax(np.abs(h[:, 0])))
    early = h.copy()
    early[direct + int(early_s * fs):] = 0.0
    return early, h - early


def reverberate(x, h):
    return np.stack([signal.fftconvolve(x, h[:, m])[:len(x)] for m in range(h.shape[1])], axis=1)
