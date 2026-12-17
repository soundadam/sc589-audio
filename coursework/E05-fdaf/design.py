"""The two "unknown" systems E05 identifies, written to
firmware/audio_loopback/dsp/fdaf_coeffs.{c,h}.

    uv run coursework/E05-fdaf/design.py

The assignment fixes the frame hop (256), the FFT length (512) and the long
filter (1024 taps as four partitions of 256); the systems are this script's
choice, and the report explains it.
"""

from pathlib import Path

import numpy as np

from dsplab import ccode

REPO = Path(__file__).resolve().parents[2]
FIRMWARE = REPO / "firmware" / "audio_loopback"

# The codecs' rate; written into the header as FDAF_SAMPLE_RATE, which
# report_e05.c checks against the firmware's SAMPLE_RATE at compile time
SAMPLE_RATE = 48000

FFT_LEN = 512
HOP = FFT_LEN // 2
PARTS = 4
SHORT_TAPS = HOP
LONG_TAPS = PARTS * HOP

# Each system is noise under an exponential decay, the usual model of an echo
# path: a bulk delay, then DECAY_DB down by the last tap. A response with no
# symmetry or zeros in it shows any misplaced or wrapped tap.
BULK_DELAY = 8
DECAY_DB = 50.0


def system(taps):
    """Unit-energy impulse response of the given length, the same on every run."""
    rng = np.random.default_rng(taps)
    n = np.arange(taps - BULK_DELAY)
    h = np.zeros(taps)
    h[BULK_DELAY:] = rng.standard_normal(len(n)) * 10 ** (-DECAY_DB / 20 * n / len(n))
    return h / np.linalg.norm(h)


def main():
    stem = FIRMWARE / "dsp" / "fdaf_coeffs"
    ccode.write(
        stem,
        [
            ccode.Table(
                name="FdafSystemShort",
                dim="FDAF_SHORT_TAPS",
                values=system(SHORT_TAPS),
                comment="The system the plain FDAF identifies, one hop of taps. Frames\n"
                        "are FDAF_FFT_LEN samples and hop by FDAF_HOP.",
                defines=[("FDAF_SAMPLE_RATE", SAMPLE_RATE), ("FDAF_FFT_LEN", FFT_LEN),
                         ("FDAF_HOP", HOP), ("FDAF_SHORT_TAPS", SHORT_TAPS)],
            ),
            ccode.Table(
                name="FdafSystemLong",
                dim="FDAF_LONG_TAPS",
                values=system(LONG_TAPS),
                comment="The system the partitioned FDAF identifies, FDAF_PARTS\n"
                        "partitions of FDAF_HOP taps.",
                defines=[("FDAF_PARTS", PARTS), ("FDAF_LONG_TAPS", LONG_TAPS)],
            ),
        ],
        brief="The unknown systems for E05.",
        details="Gaussian noise under an exponential decay of %.0f dB over the length,\n"
                "after %d zero taps, scaled to unit energy." % (DECAY_DB, BULK_DELAY),
        generator="uv run coursework/E05-fdaf/design.py",
    )
    print("wrote %s.{c,h}" % stem.relative_to(REPO))


if __name__ == "__main__":
    main()
