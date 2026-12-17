"""Save what the running board identified from its converters.

    make board EXPERIMENT=E05
    uv run --with pyserial coursework/E05-fdaf/live.py      # writes build/E05/live.log

With output 0 wired to input 0 and output 1 to input 1, the firmware sends the
levels of x, d and e once a second and its taps after every ten seconds
(firmware/audio_loopback/platform/report_e05.c). This listens until it has one
whole copy of the taps, without resetting the board; lines of a copy that had
already begun are dropped.
"""

import argparse
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "board"))

import uart_log  # noqa: E402

LOG = REPO / "build" / "E05" / "live.log"


def collect(lines):
    """The level lines and the first whole copy of the taps, or None if lines end before it."""
    levels, taps = [], None
    for line in lines:
        fields = line.split(",")
        if line.startswith("ir,live,"):
            if fields[2] == "0":
                taps = []
            if taps is not None:
                taps.append(line)
        elif line == "live,done":
            if taps is not None:
                return levels + taps + [line]
        elif fields[0] == "live" and len(fields) == 5:
            levels.append(line)
    return None


def listen(ser, deadline):
    """Console lines until the deadline; the first one may be cut, so it goes."""
    ser.readline()
    while time.monotonic() < deadline:
        line = ser.readline().decode("ascii", errors="replace").strip()
        if line:
            if line.startswith("live,"):
                print(line)
            yield line


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("port", nargs="?", help="serial device (default: first USB serial port)")
    parser.add_argument("--timeout", type=float, default=90.0, help="seconds to wait for a whole copy")
    parser.add_argument("--log", type=Path, default=LOG)
    args = parser.parse_args()

    import serial  # pyserial; imported here so collect() works without it

    port = args.port or uart_log.find_port()
    if port is None:
        sys.exit("no USB serial port found (looked for %s)" % ", ".join(uart_log.PORT_GLOBS))
    with serial.Serial(port, uart_log.BAUD, rtscts=True, timeout=2.0) as ser:
        lines = collect(listen(ser, time.monotonic() + args.timeout))
    if lines is None:
        sys.exit("no taps within %.0f s; is the signal above the level report_e05.c asks for?" % args.timeout)
    args.log.parent.mkdir(parents=True, exist_ok=True)
    args.log.write_text("\n".join(lines) + "\n")
    print("wrote %s" % args.log)


if __name__ == "__main__":
    main()
