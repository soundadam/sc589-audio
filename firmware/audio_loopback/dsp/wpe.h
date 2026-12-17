/*!
 * @file      wpe.h
 * @brief     Online dereverberation by the weighted prediction error method.
 *
 *            Frames of N = 2B samples hop by B and go through a square-root
 *            Hann window and an N-point FFT. In every bin, late reverberation
 *            is predicted from M channels' past frames and subtracted:
 *
 *              u[t] = (x[t-D], x[t-D-1], .., x[t-D-K+1])    all channels, L = K M
 *              y[t] = x[t] - G^H u[t]
 *
 *            The D frames left out keep the speech itself and the early
 *            reflections from being predicted. G minimises
 *            sum_t |y[t]|^2 / var[t], the maximum-likelihood estimate for
 *            speech that is Gaussian with a variance changing every frame
 *            (Nakatani et al., 2010), and is tracked by recursive least
 *            squares with var[t] taken from y[t] itself. The channels share
 *            the inverse P of the weighted correlation of u:
 *
 *              g = P u,  q = u^H g,  P <- (P - g g^H / (a var + q)) / a
 *              G <- G + g y^H / (a var + q)
 *
 *            Every frame also adds L (1 - a) d to one diagonal element of the
 *            correlation, the elements taking turns. That keeps about d on
 *            the whole diagonal, so P stays below about 1 / d where the input
 *            does not excite every direction: in silence, or with the same
 *            signal on both channels.
 *
 *            Samples come out 3B after they went in: 2B until both frames
 *            over a sample are complete, and B over which the work on a frame
 *            is spread. How many samples a call brings changes when work is
 *            done, never the result.
 *
 *            Pure C99, no CCES or board dependency.
 */

#ifndef __WPE_H__
#define __WPE_H__

#include <stdint.h>
#include "cplx.h"
#include "rfft.h"

/* Largest L = nTaps * nChannels */
#define WPE_MAX_SIZE                    (24u)

/* Floats of P per bin: real diagonal, and the elements right of it as re, im */
#define WPE_COV_FLOATS(nSize)           ((nSize) * (nSize))
/* Cplx of conj(G) per bin */
#define WPE_FILTER_CPLX(nSize, nCh)     ((nSize) * (nCh))
/* Past frames kept, and Cplx of them per bin */
#define WPE_SLOTS(nDelay, nTaps)        ((nDelay) + (nTaps) - 1u)
#define WPE_PAST_CPLX(nDelay, nTaps, nCh)   (WPE_SLOTS(nDelay, nTaps) * (nCh))
/* Floats of sample buffer per channel, for hops of nHop */
#define WPE_IN_FLOATS(nHop)             (4u * (nHop))
#define WPE_OUT_FLOATS(nHop)            (3u * (nHop))

typedef struct
{
	uint32_t nChannels;     /* M */
	uint32_t nDelay;        /* D, at least 1 */
	uint32_t nTaps;         /* K; K M is at most WPE_MAX_SIZE */
	float fForget;          /* a, the weight a frame loses per hop */
	float fFloor;           /* least var[t], in units of |X|^2 */
	float fLoad;            /* d, diagonal loading of the weighted correlation */
} WpeTuning;

/*
 * A run of bins and their state. Splitting the bins into bands lets the state
 * sit in more than one block of memory.
 */
typedef struct
{
	uint32_t nBins;
	float *pCov;            /* nBins * WPE_COV_FLOATS */
	Cplx *pFilter;          /* nBins * WPE_FILTER_CPLX */
	Cplx *pPast;            /* nBins * WPE_PAST_CPLX, ring of frames */
} WpeBand;

typedef struct
{
	WpeTuning Tuning;
	const RealFft *pFft;    /* N points */
	const float *pWindow;   /* N, its square overlap-adds to 1 */
	const WpeBand *pBands;
	uint32_t nBands;
	float *pIn;             /* ring of 4B inputs per channel */
	float *pOut;            /* per channel: ring of 2B outputs, then B of overlap */
	float *pSpectra;        /* FFT_SPECTRUM_FLOATS(N) per channel */
	uint32_t nHop;          /* B */
	uint32_t nSlack;        /* most samples per call */
	uint32_t nHopIndex;     /* hop being filled, 0 .. 3 */
	uint32_t nFill;         /* samples of it already in */
	uint32_t nSlot;         /* slot of pPast the current frame goes to */
	uint32_t nTurn;         /* diagonal element loaded this frame */
	uint32_t nUnit;         /* units of work done on the current frame */
	uint32_t nCost;         /* and what they cost, in bins */
	uint32_t nResets;       /* bins restarted because P lost its sign or bound */
} Wpe;

/*
 * Binds the filter to its tables and buffers and clears its state.
 *
 * Parameters
 *  pWpe        filter to set up
 *  pTuning     settings, copied
 *  pFft        N-point transform
 *  pWindow     N samples of window
 *  pBands      bands that cover bins 0 .. N/2 in order, kept by reference
 *  nBands      number of bands
 *  pIn         nChannels * WPE_IN_FLOATS(N / 2) floats
 *  pOut        nChannels * WPE_OUT_FLOATS(N / 2) floats
 *  pSpectra    nChannels * FFT_SPECTRUM_FLOATS(N) floats
 *  nSlack      most samples put or got between two WpeAdvance(), below N / 2
 *
 * Returns
 *  0 on success, -1 if the tuning, the bands or nSlack do not fit
 *
 */
int32_t WpeInit(Wpe *pWpe, const WpeTuning *pTuning, const RealFft *pFft, const float *pWindow,
                const WpeBand *pBands, uint32_t nBands, float *pIn, float *pOut, float *pSpectra,
                uint32_t nSlack);

/*
 * Gives one channel's next inputs. Putting the same channel again before
 * WpeAdvance() replaces them.
 *
 * Parameters
 *  pWpe        filter set up by WpeInit()
 *  nChannel    0 .. nChannels - 1
 *  pIn         nFrames samples, or NULL for silence
 *  nFrames     at most nSlack, and the same for all channels
 *
 * Returns
 *  None
 *
 */
void WpePut(Wpe *pWpe, uint32_t nChannel, const float *pIn, uint32_t nFrames);

/*
 * Takes one channel's next outputs, 3B samples behind the inputs WpePut()
 * takes at the same position. WpeGetInput() gives the inputs with that same
 * delay instead, unprocessed.
 *
 * Parameters
 *  pWpe        filter set up by WpeInit()
 *  nChannel    0 .. nChannels - 1
 *  pOut        nFrames samples out
 *  nFrames     as for WpePut()
 *
 * Returns
 *  None
 *
 */
void WpeGet(const Wpe *pWpe, uint32_t nChannel, float *pOut, uint32_t nFrames);
void WpeGetInput(const Wpe *pWpe, uint32_t nChannel, float *pOut, uint32_t nFrames);

/*
 * Moves on by nFrames samples, after every channel's WpePut() and WpeGet(),
 * and does the work that is due.
 *
 * Parameters
 *  pWpe        filter set up by WpeInit()
 *  nFrames     samples just put and got
 *
 * Returns
 *  None
 *
 */
void WpeAdvance(Wpe *pWpe, uint32_t nFrames);

/*
 * Sets one bin's P to the identity over fLoad and its filter to zero.
 */
void WpeBinReset(const WpeTuning *pTuning, float *pCov, Cplx *pFilter);

/*
 * One frame of one bin: predicts, subtracts and updates the filter.
 *
 * Parameters
 *  pTuning     settings
 *  pCov        the bin's P
 *  pFilter     the bin's conj(G), [tap * nChannels + channel of u][output channel]
 *  pPast       the bin's past frames, [slot][channel]; slot nSlot, the oldest, becomes x
 *  nSlot       the current frame's slot
 *  nTurn       element of the diagonal to load, below nTaps * nChannels
 *  pX          nChannels values x in, y out
 *
 * Returns
 *  0, or 1 if P had to be reset
 *
 */
uint32_t WpeBinUpdate(const WpeTuning *pTuning, float *pCov, Cplx *pFilter, Cplx *pPast,
                      uint32_t nSlot, uint32_t nTurn, Cplx *pX);

#endif /* __WPE_H__ */
