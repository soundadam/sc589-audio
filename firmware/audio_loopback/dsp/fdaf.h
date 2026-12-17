/*!
 * @file      fdaf.h
 * @brief     Frequency-domain adaptive filter (FDAF), plain or partitioned.
 *
 *            Identifies an unknown system from its input x[n] and output
 *            d[n]: overlap-save filtering of x with the current weights
 *            gives y[n], and the error e = d - y corrects the weights once
 *            per hop. Frames are N = 2B samples and hop by B, the layout of
 *            ols.h, and a filter of PB taps is cut into P partitions of B
 *            taps. P = 1 is the plain FDAF.
 *
 *            For the frame m, with X_m its spectrum:
 *              y   = last B of IFFT(sum_p W_p X_{m-p})
 *              E   = FFT(B zeros, e)
 *              G_p = step conj(X_{m-p}) E / (P S)
 *            S is a running estimate of |X|^2 in each bin, so that every bin
 *            adapts at the same rate whatever the level of x.
 *
 *            conj(X) E is a circular correlation of N points. Its first B
 *            lags are the gradient of the B taps; the other B lags are
 *            wrapped around and belong to no tap. The gradient constraint
 *            takes G_p to the time domain, zeroes those B lags and
 *            transforms back. FdafMode says how the weights are kept:
 *            FDAF_FREQUENCY adds the constrained gradient to the spectra,
 *            FDAF_TIME adds it to the taps and transforms the taps, and
 *            FDAF_UNCONSTRAINED adds G_p as it is. The first two are the
 *            same filter up to rounding.
 *
 *            The frame's filtering and error need three FFTs at once; each
 *            partition's constraint needs two more, at any time before the
 *            next frame. They are spread over the next hop's inputs, so a
 *            small block never has to do all 3 + 2P transforms.
 *
 *            y and e come out one hop late: at the input n, y[n - B] and
 *            e[n - B]. Pure C99, no CCES or board dependency.
 */

#ifndef __FDAF_H__
#define __FDAF_H__

#include <stdint.h>
#include "rfft.h"

/*
 * Step size the experiment uses, relative to the normalised gradient.
 */
#define FDAF_STEP           (0.5f)
/* Share of the old estimate kept in S each hop */
#define FDAF_POWER_KEEP     (0.9f)
/*
 * Added to S: this share of its mean over the bins, so that a bin x happens
 * to miss does not divide by almost nothing, and N times this mean square, so
 * that the weights rest when x is silent (about -60 dB of full scale)
 */
#define FDAF_POWER_SHARE    (0.1f)
#define FDAF_POWER_FLOOR    (1e-6f)

/*
 * Floats of state a filter of nParts partitions with nLen-point frames needs:
 * the weight and delay-line spectra, the taps, the error and work spectra,
 * S, the frame, and one hop each of d, y and e.
 */
#define FDAF_STATE_FLOATS(nLen, nParts) \
	((((2u * (nParts)) + 2u) * FFT_SPECTRUM_FLOATS(nLen)) + ((nParts) * ((nLen) / 2u)) \
	 + (((nLen) / 2u) + 1u) + (nLen) + (3u * ((nLen) / 2u)))

typedef enum
{
	FDAF_FREQUENCY,         /* constrained, weights kept as spectra */
	FDAF_TIME,              /* constrained, weights kept as taps */
	FDAF_UNCONSTRAINED      /* weights kept as spectra, gradient used as it is */
} FdafMode;

typedef struct
{
	const RealFft *pFft;    /* N-point transform, N = 2 nHop */
	float *pWeights;        /* nParts weight spectra, scaled by 1 / N */
	float *pTaps;           /* nParts nHop taps, only used by FDAF_TIME */
	float *pFdl;            /* nParts past frame spectra, ring buffer */
	float *pError;          /* E times the step over P S */
	float *pWork;           /* one spectrum */
	float *pPower;          /* S, N / 2 + 1 bins */
	float *pFrame;          /* the last N inputs x, oldest first */
	float *pDesired;        /* the d of this hop */
	float *pOutY;           /* y and e of the last frame */
	float *pOutE;
	float fStep;
	uint32_t nHop;          /* B */
	uint32_t nParts;        /* P */
	uint32_t nNewest;       /* slot in pFdl of the newest frame spectrum */
	uint32_t nFill;         /* inputs taken since the last frame */
	uint32_t nUpdated;      /* partitions updated since the last frame */
	FdafMode eMode;
} Fdaf;

/*
 * Binds a filter to its buffers and clears its state and weights.
 *
 * Parameters
 *  pFdaf       filter to set up
 *  pFft        N-point transform, shared between filters
 *  pState      FDAF_STATE_FLOATS(N, nParts) floats
 *  nParts      P; the filter has P N / 2 taps
 *  eMode       how the weights are kept and constrained
 *  fStep       step size, between 0 and 1; larger is faster and leaves more error
 *
 * Returns
 *  None
 *
 */
void FdafInit(Fdaf *pFdaf, const RealFft *pFft, float *pState, uint32_t nParts, FdafMode eMode, float fStep);

/*
 * Takes nFrames samples of x and d, and gives y and e one hop late. Blocks of
 * any size may be given.
 *
 * Parameters
 *  pFdaf       filter set up by FdafInit()
 *  pX          nFrames samples of the unknown system's input
 *  pD          nFrames samples of its output
 *  pY          nFrames samples out: the filter's estimate of d
 *  pE          nFrames samples out: d - y
 *  nFrames     samples in the block
 *
 * Returns
 *  None
 *
 */
void FdafProcess(Fdaf *pFdaf, const float *pX, const float *pD, float *pY, float *pE, uint32_t nFrames);

/*
 * The identified impulse response.
 *
 * Parameters
 *  pFdaf       filter set up by FdafInit()
 *  pTaps       P N / 2 floats out
 *
 * Returns
 *  None
 *
 */
void FdafTaps(Fdaf *pFdaf, float *pTaps);

#endif /* __FDAF_H__ */
