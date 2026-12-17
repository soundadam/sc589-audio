/*!
 * @file      chain_e06.c
 * @brief     E06's chain: 48 kHz -> 16 kHz -> 48 kHz around online WPE dereverberation.
 *
 *            Channels 0 and 1 are decimated 3:1 to 16 kHz with E04's rate
 *            filter (ols_coeffs.h), dereverberated together (wpe.h) and
 *            interpolated back. Channels 2 and 3 send inputs 0 and 1
 *            through the same rate changes and the same delay without the
 *            dereverberation, so switching between the pairs compares
 *            nothing else; their own inputs are not used.
 *
 *            AudioProcess() brings one channel after the other, and WPE
 *            needs both before it can go on, so a chunk's samples are only
 *            put and got when their channel comes, and channel 0 of the next
 *            chunk moves the filter on. With a single channel, the second one
 *            counts as silent.
 *
 *            The bins' state, 220 KB, fits none of the SHARC's 112 to 192 KB
 *            memory blocks on its own, and the linker does not divide a
 *            file's data between blocks. So the correlation matrices come in
 *            two bands, and the big arrays are placed in blocks 1 and 2 by hand.
 */

#include "audio_process.h"
#include <stddef.h>
#include "chain.h"
#include "rfft.h"
#include "multirate.h"
#include "ols_coeffs.h"
#include "wpe.h"
#include "wpe_tables.h"
#include "experiment.h"

#if EXPERIMENT_BUILT(6u)

#if (WPE_SAMPLE_RATE != OLS_SAMPLE_RATE) || (WPE_LOW_RATE * OLS_FACTOR != OLS_SAMPLE_RATE)
#error "wpe_tables.h does not match ols_coeffs.h; rerun coursework/E06-wpe/design.py"
#endif
#if (WPE_BINS != (WPE_FFT_LEN / 2u) + 1u) || (WPE_HOP != WPE_FFT_LEN / 2u)
#error "wpe_tables.h needs 50 % overlap; rerun coursework/E06-wpe/design.py"
#endif
#if AUDIO_PROCESS_MAX_CHANNELS < (2u * WPE_CHANNELS)
#error "E06 sends its channels processed and unprocessed, and needs outputs for both"
#endif

#define E06_SIZE        (WPE_TAPS * WPE_CHANNELS)
/* Low-rate samples in one chunk, at most */
#define E06_LOW_FRAMES  MULTIRATE_LOW_FRAMES(AUDIO_PROCESS_MAX_FRAMES, OLS_FACTOR)
/* The bins in two bands, whose correlation matrices go to different memory blocks */
#define E06_BINS0       ((WPE_BINS + 1u) / 2u)
#define E06_BINS1       (WPE_BINS / 2u)

static float E06DecDelay[WPE_CHANNELS][OLS_RATE_TAPS];
static Decimator E06Dec[WPE_CHANNELS];
static float E06IntDelay[2u * WPE_CHANNELS][OLS_RATE_TAPS / OLS_FACTOR];
static Interpolator E06Int[2u * WPE_CHANNELS];

static float E06Twiddle[FFT_TWIDDLE_FLOATS(WPE_FFT_LEN)];
static RealFft E06Fft;
static float E06In[WPE_CHANNELS * WPE_IN_FLOATS(WPE_HOP)];
static float E06Out[WPE_CHANNELS * WPE_OUT_FLOATS(WPE_HOP)];
static float E06Spectra[WPE_CHANNELS * FFT_SPECTRUM_FLOATS(WPE_FFT_LEN)];
static Wpe E06Wpe;

#if defined(__ADSPSHARC__)
#pragma section("seg_l1_block1_bsz_data", ZERO_INIT)
#endif
static float E06Cov0[E06_BINS0 * WPE_COV_FLOATS(E06_SIZE)];
#if defined(__ADSPSHARC__)
#pragma section("seg_l1_block2_bsz_data", ZERO_INIT)
#endif
static float E06Cov1[E06_BINS1 * WPE_COV_FLOATS(E06_SIZE)];
#if defined(__ADSPSHARC__)
#pragma section("seg_l1_block1_bsz_data", ZERO_INIT)
#endif
static Cplx E06Filter[WPE_BINS * WPE_FILTER_CPLX(E06_SIZE, WPE_CHANNELS)];
#if defined(__ADSPSHARC__)
#pragma section("seg_l1_block1_bsz_data", ZERO_INIT)
#endif
static Cplx E06Past[WPE_BINS * WPE_PAST_CPLX(WPE_DELAY, WPE_TAPS, WPE_CHANNELS)];

static const WpeBand E06Bands[] =
{
	{ E06_BINS0, E06Cov0, E06Filter, E06Past },
	{ E06_BINS1, E06Cov1, &E06Filter[E06_BINS0 * WPE_FILTER_CPLX(E06_SIZE, WPE_CHANNELS)],
	  &E06Past[E06_BINS0 * WPE_PAST_CPLX(WPE_DELAY, WPE_TAPS, WPE_CHANNELS)] },
};

/* Low-rate samples in the current chunk: not yet passed to WpeAdvance() */
static uint32_t nE06Low;
static float E06Low[E06_LOW_FRAMES];

void ChainE06Init(void)
{
	WpeTuning Tuning;
	uint32_t nIndex;

	Tuning.nChannels = WPE_CHANNELS;
	Tuning.nDelay = WPE_DELAY;
	Tuning.nTaps = WPE_TAPS;
	Tuning.fForget = WpeSettings[WPE_SET_FORGET];
	Tuning.fFloor = WpeSettings[WPE_SET_FLOOR];
	Tuning.fLoad = WpeSettings[WPE_SET_LOAD];

	(void)RealFftInit(&E06Fft, E06Twiddle, WPE_FFT_LEN);
	(void)WpeInit(&E06Wpe, &Tuning, &E06Fft, WpeWindow, E06Bands, sizeof(E06Bands) / sizeof(E06Bands[0]),
	              E06In, E06Out, E06Spectra, E06_LOW_FRAMES);
	nE06Low = 0u;

	for (nIndex = 0u; nIndex < WPE_CHANNELS; nIndex++)
	{
		DecimatorInit(&E06Dec[nIndex], Rate16kTaps, E06DecDelay[nIndex], OLS_RATE_TAPS, OLS_FACTOR);
	}
	for (nIndex = 0u; nIndex < 2u * WPE_CHANNELS; nIndex++)
	{
		InterpolatorInit(&E06Int[nIndex], Rate16kTaps, E06IntDelay[nIndex], OLS_RATE_TAPS, OLS_FACTOR);
	}
}

void ChainE06Channel(uint32_t nChannel, const float *pIn, float *pOut, uint32_t nFrames)
{
	uint32_t nOther;

	if (nChannel >= 2u * WPE_CHANNELS)
	{
		for (nOther = 0u; nOther < nFrames; nOther++)
		{
			pOut[nOther] = 0.0f;
		}
		return;
	}

	if (nChannel == 0u)
	{
		/* every channel of the previous chunk is in */
		WpeAdvance(&E06Wpe, nE06Low);
	}
	if (nChannel < WPE_CHANNELS)
	{
		nE06Low = DecimatorProcess(&E06Dec[nChannel], pIn, nFrames, E06Low);
		WpePut(&E06Wpe, nChannel, E06Low, nE06Low);
		for (nOther = nChannel + 1u; nOther < WPE_CHANNELS; nOther++)
		{
			/* silence, unless that channel comes and replaces it */
			WpePut(&E06Wpe, nOther, NULL, nE06Low);
		}
		WpeGet(&E06Wpe, nChannel, E06Low, nE06Low);
	}
	else
	{
		WpeGetInput(&E06Wpe, nChannel - WPE_CHANNELS, E06Low, nE06Low);
	}
	/* the phases line up, so the interpolator takes exactly the nE06Low samples */
	(void)InterpolatorProcess(&E06Int[nChannel], E06Low, pOut, nFrames);
}

#endif /* EXPERIMENT_BUILT(6u) */
