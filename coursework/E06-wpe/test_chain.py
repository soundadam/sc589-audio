"""E06's chain on the Mac against the double-precision recursion of wpesim.

    uv run python -m unittest discover -s coursework/E06-wpe

AudioProcess() runs the C in firmware/audio_loopback/dsp/ (dsplab.cdsp). The
reference decimates with E04's prototype, runs wpesim.recursive() on the
spectrogram, delays by design.LATENCY and interpolates. The signals are
synthetic, so the tests need neither `say` nor a file.
"""

import importlib.util
import sys
import unittest
from pathlib import Path

import numpy as np
from scipy import signal

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import design  # noqa: E402
import metrics  # noqa: E402
import room  # noqa: E402
import wpesim  # noqa: E402
from dsplab import cdsp  # noqa: E402

SECONDS = 8.0
RT60 = 0.5
# Largest allowed difference in full scale. The unprocessed path only rounds
# (one 24-bit step is 1.2e-7); in the filter's recursion rounding adds up.
DELAY_TOL = 2e-6
WPE_TOL = 5e-5


def prototype():
    """The rate-change filter, from E04's design.py (Rate16kTaps in dsp/ols_coeffs.c)."""
    path = HERE.parent / "E04-overlap-save" / "design.py"
    spec = importlib.util.spec_from_file_location("e04_design", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.prototype()


def decimate(x):
    return signal.lfilter(prototype(), 1.0, x, axis=0)[::design.FACTOR]


def interpolate(low, frames):
    """low, design.LATENCY samples late, back at the codec rate; `frames` long."""
    low = np.concatenate([np.zeros((design.LATENCY, low.shape[1])), low])
    up = np.zeros((frames, low.shape[1]))
    n = min(len(low), len(up[::design.FACTOR]))
    up[::design.FACTOR][:n] = low[:n]
    return signal.lfilter(design.FACTOR * prototype(), 1.0, up, axis=0)


def reference(x):
    """Dereverberated and delayed outputs for x (frames x 2), and how many frames of the first are complete."""
    low = decimate(x)
    clean = wpesim.istft(wpesim.recursive(wpesim.stft(low, design.FFT_LEN), design.tuning()), design.FFT_LEN)
    complete = min(len(x), design.FACTOR * (design.LATENCY + len(clean)))
    return interpolate(clean, len(x)), interpolate(low, len(x)), complete


def reverberant(seconds=SECONDS, rt60=RT60):
    """(reverberant, early part) of synthetic speech at two microphones, at the codec rate."""
    fs = design.LOW_RATE
    x = 0.15 * room.speech_like(seconds, fs)
    h = room.image_rir(room.Room(), rt60, fs)
    early, _ = room.split(h, fs, design.DELAY * design.HOP / fs)
    frames = int(seconds * design.SAMPLE_RATE) // cdsp.BLOCK_FRAMES * cdsp.BLOCK_FRAMES
    return tuple(signal.resample_poly(room.reverberate(x, part), design.FACTOR, 1, axis=0)[:frames]
                 for part in (h, early))


class Chain(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        rng = np.random.default_rng(6)
        cls.x, cls.early = reverberant()
        # the inputs of channels 2 and 3 must not matter
        cls.four = np.hstack([cls.x, rng.uniform(-0.2, 0.2, cls.x.shape)])
        cls.y = cdsp.process(cls.four, experiment=6)

    def test_dereverberated_channels(self):
        clean, _, complete = reference(cdsp.from_s24(cdsp.to_s24(self.x)))
        err = np.abs(self.y[:complete, :2] - clean[:complete]).max()
        self.assertLess(err, WPE_TOL, "off by %.3g" % err)

    def test_unprocessed_channels(self):
        delayed = interpolate(decimate(self.x), len(self.x))
        err = np.abs(self.y[:, 2:] - delayed).max()
        self.assertLess(err, DELAY_TOL, "off by %.3g" % err)

    def test_late_reverberation_drops(self):
        """Against the early part through the same chain, the output is nearer than the input."""
        target = cdsp.process(np.hstack([self.early, self.early]), experiment=6)[:, 2]
        before = metrics.early_to_rest_db(target, self.y[:, 2])
        after = metrics.early_to_rest_db(target, self.y[:, 0])
        self.assertGreater(after, before + 1.5, "%.1f dB before, %.1f dB after" % (before, after))

    def test_block_size_does_not_matter(self):
        n = len(self.four) // 4
        for block in (7, 48):
            y = cdsp.process(self.four[:n], experiment=6, block=block)
            self.assertEqual(np.abs(y - self.y[:n]).max(), 0.0, "blocks of %d" % block)

    def test_fewer_channels(self):
        n = len(self.x) // 4
        pair = cdsp.process(self.x[:n], experiment=6)
        self.assertEqual(np.abs(pair - self.y[:n, :2]).max(), 0.0)
        one = cdsp.process(self.x[:n, :1], experiment=6)
        silent = cdsp.process(np.hstack([self.x[:n, :1], np.zeros((n, 1))]), experiment=6)
        self.assertEqual(np.abs(one[:, 0] - silent[:, 0]).max(), 0.0)

    def test_silence(self):
        y = cdsp.process(np.zeros((design.SAMPLE_RATE, 4)), experiment=6)
        self.assertEqual(np.abs(y).max(), 0.0)


if __name__ == "__main__":
    unittest.main()
