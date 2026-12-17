"""E06 settings of the dereverberation filter and its analysis window, written to
firmware/audio_loopback/dsp/wpe_tables.{c,h}.

    uv run coursework/E06-wpe/design.py

The assignment fixes the method (WPE) and that it runs in real time; every
number here is this script's choice, and the report shows what the main ones
are worth. The 3:1 rate change reuses E04's prototype (dsp/ols_coeffs.h).
"""

from pathlib import Path

import numpy as np

import wpesim
from dsplab import ccode

REPO = Path(__file__).resolve().parents[2]
FIRMWARE = REPO / "firmware" / "audio_loopback"

# The codecs' rate and the processing rate, as in E04
SAMPLE_RATE = 48000
LOW_RATE = 16000
FACTOR = SAMPLE_RATE // LOW_RATE

# 32 ms frames hopping by half: speech is roughly stationary within one, and
# 50 % overlap is the least a square-root Hann pair needs to reconstruct
FFT_LEN = 512
HOP = FFT_LEN // 2
BINS = FFT_LEN // 2 + 1

CHANNELS = 2
# Frame t - 2 is the newest one that shares no sample with frame t, so two
# hops is the least delay that leaves the speech's own correlation within a
# frame alone; the first 32 ms of reflections stay with it.
DELAY = 2
# Frames per channel. The correlation matrix grows with the square of
# CHANNELS * TAPS and has to fit the SHARC's internal memory.
TAPS = 6
# 1 / (1 - FORGET) = 200 frames, 3.2 s
FORGET = 0.995
# White noise at this level sets the least variance a bin is given
FLOOR_DBFS = -80.0
# Diagonal loading, in units of the variance-weighted correlation
LOAD = 1.0

# The filter starts its output this many hops after the input: two until both
# frames over a sample are complete, one to spread a frame's work over
LATENCY = 3 * HOP


def floor():
    """|X[k]|^2 of white noise at FLOOR_DBFS (rms, re full scale 1.0) through the window."""
    return 10.0 ** (FLOOR_DBFS / 10.0) * float(np.sum(wpesim.window(FFT_LEN) ** 2))


def tuning(**changes):
    values = dict(delay=DELAY, taps=TAPS, forget=FORGET, floor=floor(), load=LOAD)
    return wpesim.Tuning(**{**values, **changes})


def main():
    tables = [
        ccode.Table(
            name="WpeWindow",
            dim="WPE_FFT_LEN",
            values=wpesim.window(FFT_LEN),
            comment="Square root of the periodic Hann window, for analysis and\n"
                    "synthesis. Frames are WPE_FFT_LEN samples at WPE_LOW_RATE and\n"
                    "hop by WPE_HOP.",
            defines=[("WPE_SAMPLE_RATE", SAMPLE_RATE), ("WPE_LOW_RATE", LOW_RATE),
                     ("WPE_FFT_LEN", FFT_LEN), ("WPE_HOP", HOP), ("WPE_BINS", BINS)],
        ),
        ccode.Table(
            name="WpeSettings",
            dim="WPE_SETTINGS",
            values=np.array([FORGET, floor(), LOAD]),
            comment="The settings of WpeTuning (wpe.h): WPE_TAPS frames of each of\n"
                    "WPE_CHANNELS channels, the newest WPE_DELAY frames back; forgetting\n"
                    "factor, variance floor and diagonal loading at the WPE_SET_ indices.",
            defines=[("WPE_CHANNELS", CHANNELS), ("WPE_DELAY", DELAY), ("WPE_TAPS", TAPS),
                     ("WPE_SET_FORGET", 0), ("WPE_SET_FLOOR", 1), ("WPE_SET_LOAD", 2), ("WPE_SETTINGS", 3)],
        ),
    ]
    ccode.write(
        FIRMWARE / "dsp" / "wpe_tables",
        tables,
        brief="Window and settings of the WPE dereverberation filter for E06.",
        details="Low rate %d Hz (codecs at %d Hz), %d-point frames, hop %d. %d channels,\n"
                "delay %d frames, %d taps per channel, forgetting factor %g (%.1f s),\n"
                "variance floor at %.0f dBFS of white noise, diagonal loading %g."
                % (LOW_RATE, SAMPLE_RATE, FFT_LEN, HOP, CHANNELS, DELAY, TAPS, FORGET,
                   HOP / LOW_RATE / (1.0 - FORGET), FLOOR_DBFS, LOAD),
        generator="uv run coursework/E06-wpe/design.py",
    )
    print("wrote %s.{c,h}" % (FIRMWARE / "dsp" / "wpe_tables").relative_to(REPO))


if __name__ == "__main__":
    main()
