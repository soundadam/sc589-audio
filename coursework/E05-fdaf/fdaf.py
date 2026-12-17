"""The FDAF in double precision, and the same filter in C through ctypes.

reference() follows the equations in the report line by line, all updates of a
frame done at once; run() is firmware/audio_loopback/dsp/fdaf.c, the code the
board runs. test_chain.py compares the two.
"""

import ctypes

import numpy as np

from dsplab import cdsp

MODES = ("frequency", "time", "unconstrained")     # in the order of FdafMode

# As in fdaf.h; test_chain.py fails when they differ
STEP = 0.5
POWER_KEEP = 0.9
POWER_SHARE = 0.1
POWER_FLOOR = 1e-6

NOISE_SEED = 2463534242     # NOISE_SEED in noise.h


def noise(n, seed=NOISE_SEED):
    """The first n samples of NoiseNext(): white, uniform in [-1, 1)."""
    out = np.empty(n)
    s = seed
    for i in range(n):
        s ^= (s << 13) & 0xFFFFFFFF
        s ^= s >> 17
        s ^= (s << 5) & 0xFFFFFFFF
        out[i] = (s - (1 << 32) if s & 0x80000000 else s) / 2.0 ** 31
    return out


def reference(x, d, hop, parts, mode="frequency", step=STEP):
    """Returns y, e (both without the hop of delay) and the taps after every frame."""
    n_fft = 2 * hop
    frames = len(x) // hop
    W = np.zeros((parts, hop + 1), complex)
    fdl = np.zeros((parts, hop + 1), complex)
    power = np.zeros(hop + 1)
    padded = np.concatenate([np.zeros(hop), x])
    y, e = np.zeros(frames * hop), np.zeros(frames * hop)
    taps = np.zeros((frames, parts * hop))
    for m in range(frames):
        new = slice(m * hop, (m + 1) * hop)
        fdl = np.roll(fdl, 1, axis=0)
        fdl[0] = np.fft.rfft(padded[m * hop:(m + 2) * hop])
        y[new] = np.fft.irfft((W * fdl).sum(axis=0))[hop:]
        e[new] = d[new] - y[new]
        E = np.fft.rfft(np.concatenate([np.zeros(hop), e[new]]))
        now = np.abs(fdl[0]) ** 2
        power = np.maximum(now, POWER_KEEP * power + (1 - POWER_KEEP) * now)
        G = step * fdl.conj() * E / (parts * (power + POWER_SHARE * power.mean() + POWER_FLOOR * n_fft))
        if mode != "unconstrained":
            g = np.fft.irfft(G, axis=1)
            g[:, hop:] = 0
            G = np.fft.rfft(g, axis=1)
        W = W + G
        taps[m] = np.fft.irfft(W, axis=1)[:, :hop].ravel()
    return y, e, taps


def run(x, d, hop, parts, mode="frequency", step=STEP, block=64, taps_every=None):
    """fdaf.c on x and d. Returns y, e (both one hop late, as on the board) and the taps.

    taps_every  also read the taps after every so many samples; the taps
                returned are then one row per reading
    """
    lib = cdsp.library()
    floats = np.ctypeslib.ndpointer(np.float32, flags="C_CONTIGUOUS")
    void = ctypes.c_void_p
    lib.RealFftInit.argtypes = [void, floats, ctypes.c_uint32]
    lib.FdafInit.argtypes = [void, void, floats, ctypes.c_uint32, ctypes.c_int, ctypes.c_float]
    lib.FdafInit.restype = None
    lib.FdafProcess.argtypes = [void, floats, floats, floats, floats, ctypes.c_uint32]
    lib.FdafProcess.restype = None
    lib.FdafTaps.argtypes = [void, floats]
    lib.FdafTaps.restype = None

    # the structs only pass through, so room for them is enough
    fft, filt = ctypes.create_string_buffer(64), ctypes.create_string_buffer(512)
    n_fft = 2 * hop
    twiddle = np.zeros(n_fft, np.float32)
    # FDAF_STATE_FLOATS
    state = np.zeros((2 * parts + 2) * (n_fft + 2) + parts * hop + hop + 1 + n_fft + 3 * hop, np.float32)
    if lib.RealFftInit(fft, twiddle, n_fft) != 0:
        raise ValueError("no %d-point FFT" % n_fft)
    lib.FdafInit(filt, fft, state, parts, MODES.index(mode), step)

    x, d = (np.ascontiguousarray(v, np.float32) for v in (x, d))
    y, e = np.zeros_like(x), np.zeros_like(x)
    h = np.zeros(parts * hop, np.float32)
    rows = []
    for start in range(0, len(x), block):
        s = slice(start, min(start + block, len(x)))
        out_y, out_e = np.empty(s.stop - start, np.float32), np.empty(s.stop - start, np.float32)
        lib.FdafProcess(filt, x[s].copy(), d[s].copy(), out_y, out_e, s.stop - start)
        y[s], e[s] = out_y, out_e
        if taps_every and s.stop % taps_every == 0:
            lib.FdafTaps(filt, h)
            rows.append(h.astype(float))
    lib.FdafTaps(filt, h)
    return y.astype(float), e.astype(float), np.array(rows) if taps_every else h.astype(float)


def misalignment_db(taps, h):
    """||w - h||^2 / ||h||^2 in dB, over the last axis."""
    return 10 * np.log10(np.sum((taps - h) ** 2, axis=-1) / np.sum(h ** 2))


def erle_db(d, e, hop):
    """Power of d over power of e, per hop, in dB; both aligned."""
    n = len(d) // hop * hop
    pd = np.sum(d[:n].reshape(-1, hop) ** 2, axis=1)
    pe = np.sum(e[:n].reshape(-1, hop) ** 2, axis=1)
    return 10 * np.log10((pd + 1e-20) / (pe + 1e-20))
