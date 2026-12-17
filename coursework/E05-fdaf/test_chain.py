"""E05's adaptive filter and chain on the Mac against a double-precision FDAF.

    uv run python -m unittest discover -s coursework/E05-fdaf

fdaf.run() is firmware/audio_loopback/dsp/fdaf.c, fdaf.reference() the same
equations in numpy. The chain runs through AudioProcess() with its outputs fed
back to its inputs a block later, the wiring of the experiment.
"""

import sys
import unittest
from pathlib import Path

import numpy as np
from scipy import signal

sys.path.insert(0, str(Path(__file__).resolve().parent))

import design  # noqa: E402
import fdaf  # noqa: E402
import live  # noqa: E402
from dsplab import boardlog, cdsp  # noqa: E402

# Largest allowed difference between float and double, in full scale
TOL = 1e-6
BLOCK = cdsp.BLOCK_FRAMES


def loop_back(seconds, gain=1.0, offset=(0.0, 0.0), wired=True):
    """Runs the chain with its first two outputs as its inputs, one block late; returns its output."""
    blocks = int(seconds * design.SAMPLE_RATE) // BLOCK
    out = np.zeros((blocks * BLOCK, 4))
    x = np.zeros((BLOCK, 4))
    for m in range(blocks):
        y = cdsp.process(x, experiment=5, init=(m == 0))
        out[m * BLOCK:(m + 1) * BLOCK] = y
        x = np.zeros((BLOCK, 4))
        if wired:
            x[:, :2] = gain * y[:, :2]
        x[:, :2] += offset
    return out


def power_db(x):
    return 10 * np.log10(np.mean(x ** 2) + 1e-20)


def chain_taps():
    import ctypes

    lib = cdsp.library()
    h = np.zeros(design.LONG_TAPS, np.float32)
    lib.ChainE05Taps.argtypes = [ctypes.c_void_p]
    lib.ChainE05Taps.restype = None
    lib.ChainE05Taps(h.ctypes.data)
    return h.astype(float)


class Filter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.x = 0.25 * fdaf.noise(100 * design.HOP)
        cls.h = design.system(design.LONG_TAPS)
        cls.d = signal.lfilter(cls.h, 1.0, cls.x)

    def test_against_double(self):
        for hop, parts in ((design.HOP, design.PARTS), (design.LONG_TAPS, 1)):
            for mode in fdaf.MODES:
                with self.subTest(hop=hop, parts=parts, mode=mode):
                    y, e, taps = fdaf.reference(self.x, self.d, hop, parts, mode)
                    cy, ce, ctaps = fdaf.run(self.x, self.d, hop, parts, mode, taps_every=hop)
                    n = len(y)
                    self.assertLess(np.abs(cy[hop:n] - y[:n - hop]).max(), TOL)
                    self.assertLess(np.abs(ce[hop:n] - e[:n - hop]).max(), TOL)
                    self.assertLess(np.abs(ctaps[:len(taps)] - taps).max(), TOL)


class Chain(unittest.TestCase):
    def test_outputs(self):
        """Output 0 is the noise and output 1 the noise through the system."""
        out = cdsp.process(np.zeros((4096, 4)), experiment=5)
        x = 0.25 * fdaf.noise(4096)
        self.assertLess(np.abs(out[:, 0] - x).max(), TOL)
        self.assertLess(np.abs(out[:, 1] - signal.lfilter(design.system(design.LONG_TAPS), 1.0, x)).max(), TOL)

    def test_identifies_through_gain_and_offset(self):
        """The converters' gain cancels, and their constants must not be fitted."""
        out = loop_back(1.5, gain=0.3, offset=(0.004, -0.0037))
        h = design.system(design.LONG_TAPS)
        self.assertLess(fdaf.misalignment_db(chain_taps(), h), -30.0)
        last = out[-design.SAMPLE_RATE // 10:]
        self.assertLess(power_db(last[:, 2]) - power_db(last[:, 3]), -30.0)

    def test_unconnected_inputs(self):
        """With only the converters' constants at the inputs, nothing is identified."""
        loop_back(1.0, offset=(0.004, -0.0037), wired=False)
        self.assertLess(np.abs(chain_taps()).max(), 0.05)


class LiveLog(unittest.TestCase):
    def test_takes_the_first_whole_copy(self):
        lines = ["ir,live,2,9", "live,done", "live,11,1e-2,1e-2,1e-6",
                 "ir,live,0,1", "ir,live,1,2", "ir,live,2,3", "live,done", "ir,live,0,7"]
        kept = live.collect(iter(lines))
        run = boardlog.parse(kept)
        self.assertEqual(run.impulse["live"].tolist(), [1.0, 2.0, 3.0])
        self.assertEqual(run.levels, [(11.0, 1e-2, 1e-2, 1e-6)])

    def test_nothing_whole(self):
        self.assertIsNone(live.collect(iter(["ir,live,1,2", "live,done", "ir,live,0,1"])))


if __name__ == "__main__":
    unittest.main()
