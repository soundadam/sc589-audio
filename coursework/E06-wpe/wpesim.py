"""WPE in double precision: the batch algorithm of Nakatani et al. (2010) and the
recursive one the firmware runs.

Spectrograms are frames x bins x channels, complex, unscaled like dsp/rfft.c.
In every bin the clean signal d[t] is estimated as

    d[t] = x[t] - G^H u[t],   u[t] = (x[t-D], x[t-D-1], .., x[t-D-K+1])

with all channels stacked in u, channels first, so G is L x M with L = K M.
"""

from dataclasses import dataclass

import numpy as np


@dataclass(frozen=True)
class Tuning:
    """The recursive algorithm's settings; dsp/wpe.h describes each one."""

    delay: int = 2          # D, frames
    taps: int = 6           # K, frames per channel
    forget: float = 0.995   # alpha
    floor: float = 2.6e-6   # least variance, as |X|^2
    load: float = 1.0       # delta, diagonal loading of the weighted correlation


def window(n_fft):
    """Square root of the periodic Hann window: analysis times synthesis adds up to 1 at 50 % overlap."""
    return np.sqrt(0.5 - 0.5 * np.cos(2.0 * np.pi * np.arange(n_fft) / n_fft))


def stft(x, n_fft):
    """Frames of n_fft samples hop by half; frame t ends with hop t (hops before x are zero)."""
    hop = n_fft // 2
    x = np.asarray(x, dtype=float)
    hops = len(x) // hop
    padded = np.concatenate([np.zeros((hop, x.shape[1])), x[:hops * hop]])
    frames = np.stack([padded[t * hop:t * hop + n_fft] for t in range(hops)])
    return np.fft.rfft(frames * window(n_fft)[None, :, None], axis=1)


def istft(spec, n_fft):
    """Overlap-add of stft()'s frames. The last hop, which lacks its second frame, is dropped."""
    hop = n_fft // 2
    frames = np.fft.irfft(spec, n_fft, axis=1) * window(n_fft)[None, :, None]
    out = np.zeros(((len(spec) + 1) * hop, spec.shape[2]))
    for t, frame in enumerate(frames):
        out[t * hop:t * hop + n_fft] += frame
    return out[hop:-hop]


def stacked(spec, delay, taps):
    """u[t] for every frame and bin: frames x bins x (taps * channels), newest frame first."""
    frames, bins, channels = spec.shape
    u = np.zeros((frames, bins, taps * channels), dtype=complex)
    for k in range(taps):
        lag = delay + k
        if lag < frames:
            u[lag:, :, k * channels:(k + 1) * channels] = spec[:frames - lag]
    return u


def batch(spec, delay, taps, iterations=3, floor=2.6e-6):
    """Iterative WPE over the whole recording; returns the dereverberated spectrogram.

    Alternates between the variance lambda[t] = mean over channels of |d[t]|^2
    and the least-squares filter G = (sum u u^H / lambda)^-1 sum u x^H / lambda.
    """
    u = stacked(spec, delay, taps).transpose(1, 0, 2)
    x = spec.transpose(1, 0, 2)
    d = x
    eye = np.eye(u.shape[2])
    for _ in range(iterations):
        w = 1.0 / np.maximum(np.mean(np.abs(d) ** 2, axis=2), floor)
        uw = u.transpose(0, 2, 1) * w[:, None, :]           # u weighted, bins x L x frames
        r = uw @ u.conj()                                   # sum u u^H / lambda
        p = uw @ x.conj()                                   # sum u x^H / lambda
        r = r + eye * (1e-10 * np.trace(r, axis1=1, axis2=2).real[:, None, None] + 1e-12)
        g = np.linalg.solve(r, p)
        d = x - u @ g.conj()
    return d.transpose(1, 0, 2)


def recursive(spec, tuning, shadow=()):
    """The firmware's recursive WPE (dsp/wpe.c), in double precision.

    shadow: spectrograms the same time-varying filters are applied to, e.g.
    the early and the late part of `spec` on their own. Returns the output
    spectrogram, or (output, [shadow outputs]) when there are any.
    """
    frames, bins, channels = spec.shape
    size = tuning.taps * channels
    u_all = stacked(spec, tuning.delay, tuning.taps)
    u_shadow = [stacked(s, tuning.delay, tuning.taps) for s in shadow]
    p = np.tile(np.eye(size, dtype=complex) / tuning.load, (bins, 1, 1))
    w = np.zeros((bins, size, channels), dtype=complex)     # conj(G)
    bump = size * (1.0 - tuning.forget) * tuning.load
    out = np.empty_like(spec)
    out_shadow = [np.empty_like(spec) for _ in shadow]
    for t in range(frames):
        u, x = u_all[t], spec[t]
        y = x - np.einsum("bl,blm->bm", u, w)
        out[t] = y
        for s, us, o in zip(shadow, u_shadow, out_shadow):
            o[t] = s[t] - np.einsum("bl,blm->bm", us[t], w)

        var = np.maximum(np.mean(np.abs(y) ** 2, axis=1), tuning.floor)

        g = np.einsum("bij,bj->bi", p, u)
        q = np.einsum("bi,bi->b", u.conj(), g).real
        inv = 1.0 / (tuning.forget * var + q)
        p = (p - np.einsum("bi,bj,b->bij", g, g.conj(), inv)) / tuning.forget
        w = w + np.einsum("bi,bm,b->bim", g.conj(), y, inv)

        # add bump * e_i e_i^H to the correlation, i taking turns
        i = t % size
        c = p[:, :, i]
        s = bump / (1.0 + bump * c[:, i].real)
        w = w - np.einsum("bi,bm,b->bim", c.conj(), w[:, i, :], s)
        p = p - np.einsum("bi,bj,b->bij", c, c.conj(), s)
    return (out, out_shadow) if len(shadow) else out
