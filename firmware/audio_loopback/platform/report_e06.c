/*!
 * @file      report_e06.c
 * @brief     Runs E06's dereverberation on a known signal on the board and times it.
 *
 *            The signal is noise (dsp/noise.h), 12 hops on and 24 off, with
 *            an echo of REPORT_ECHO_GAIN fed back after REPORT_ECHO0 and
 *            REPORT_ECHO1 frames on channels 0 and 1. It goes through
 *            AudioProcess() in REPORT_HOPS hops of 768 codec frames, before
 *            the audio starts. coursework/E06-wpe/figures.py makes the same
 *            signal, runs the same C on the Mac and compares these lines
 *            (the formats are in filter_report.h's style):
 *
 *              trace,in,<hop>,<value>         mean square of output 2, the delayed input
 *              trace,out,<hop>,<value>        mean square of output 0, dereverberated
 *              trace,tail,<n>,<value>         output 0 itself, the last hop's first
 *                                             REPORT_TAIL frames
 *              cycles,fft512,512,<cycles>     one forward transform
 *              cycles,ifft512,512,<cycles>    one inverse transform
 *              cycles,wpe_bin,1,<cycles>      WpeBinUpdate(), one frame of one bin
 *              cycles,resample,768,<cycles>   the chain's two decimators and four
 *                                             interpolators over one hop
 *              cycles,audio_process,768,<cycles>      AudioProcess() over one hop:
 *                                             resampling and the work on one whole
 *                                             WPE frame
 *              cycles,audio_process_peak,64,<cycles>  its longest block
 *
 *            The work on one WPE frame alone (two FFTs, 257 bins, two
 *            inverses) is audio_process less resample. Full scale is 1.0.
 */

#include <sys/platform.h>
#include <builtins.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "adc_dac_playback.h"
#include "dsp/audio_process.h"
#include "dsp/rfft.h"
#include "dsp/multirate.h"
#include "dsp/ols_coeffs.h"
#include "dsp/wpe.h"
#include "dsp/wpe_tables.h"
#include "dsp/noise.h"
#include "dsp/experiment.h"
#include "platform/report.h"

#if EXPERIMENT_BUILT(6u)

#if WPE_SAMPLE_RATE != SAMPLE_RATE
#error "wpe_tables was designed for another sample rate; rerun coursework/E06-wpe/design.py"
#endif
#if ((WPE_HOP * OLS_FACTOR) % FRAMES_PER_BUFFER) != 0u
#error "the report assumes whole blocks per hop"
#endif
#if NUM_CHANNELS < (2u * WPE_CHANNELS)
#error "the report reads the dereverberated and the delayed outputs"
#endif

/* Codec frames and blocks in one hop */
#define REPORT_HOP_FRAMES   (WPE_HOP * OLS_FACTOR)
#define REPORT_HOP_BLOCKS   (REPORT_HOP_FRAMES / FRAMES_PER_BUFFER)
/* Hops the signal runs for before anything is timed: five bursts */
#define REPORT_HOPS         (180u)
#define REPORT_BURST        (12u)
#define REPORT_PERIOD       (36u)
#define REPORT_TAIL         (128u)
/* Echoes after 50 ms and 59 ms, inside the 32 to 128 ms the filter predicts from */
#define REPORT_ECHO0        (2400u)
#define REPORT_ECHO1        (2832u)
#define REPORT_ECHO_GAIN    (0.7f)
#define REPORT_LEVEL        (0.125f)
/* Full scale of a 24-bit sample */
#define REPORT_S24_SCALE    (8388608.0f)
#define REPORT_SIZE         (WPE_TAPS * WPE_CHANNELS)

static uint32_t nNoise;
static float Echo0[REPORT_ECHO0];
static float Echo1[REPORT_ECHO1];
static uint32_t nEcho0;
static uint32_t nEcho1;
static int32_t Frames[FRAMES_PER_BUFFER * NUM_CHANNELS];

static float Twiddle[FFT_TWIDDLE_FLOATS(WPE_FFT_LEN)];
static float Spectrum[FFT_SPECTRUM_FLOATS(WPE_FFT_LEN)];
static float BinCov[WPE_COV_FLOATS(REPORT_SIZE)];
static Cplx BinFilter[WPE_FILTER_CPLX(REPORT_SIZE, WPE_CHANNELS)];
static Cplx BinPast[WPE_PAST_CPLX(WPE_DELAY, WPE_TAPS, WPE_CHANNELS)];
static float RateDelay[OLS_RATE_TAPS];
static float High[FRAMES_PER_BUFFER];
static float Low[MULTIRATE_LOW_FRAMES(FRAMES_PER_BUFFER, OLS_FACTOR)];

static void StartSignal(void)
{
	nNoise = NOISE_SEED;
	nEcho0 = 0u;
	nEcho1 = 0u;
	memset(Echo0, 0, sizeof(Echo0));
	memset(Echo1, 0, sizeof(Echo1));
}

/* The next block of the test signal, in hop nHop, into Frames; channels past 1 are silent */
static void NextBlock(uint32_t nHop)
{
	float fLevel = ((nHop % REPORT_PERIOD) < REPORT_BURST) ? REPORT_LEVEL : 0.0f;
	uint32_t n;
	uint32_t nChannel;

	for (n = 0u; n < FRAMES_PER_BUFFER; n++)
	{
		float fDry = fLevel * NoiseNext(&nNoise);

		/* each ring holds exactly one echo's delay: the oldest sample is replaced by the newest */
		Echo0[nEcho0] = fDry + (REPORT_ECHO_GAIN * Echo0[nEcho0]);
		Echo1[nEcho1] = fDry + (REPORT_ECHO_GAIN * Echo1[nEcho1]);
		Frames[n * NUM_CHANNELS] = (int32_t)(Echo0[nEcho0] * REPORT_S24_SCALE);
		Frames[(n * NUM_CHANNELS) + 1u] = (int32_t)(Echo1[nEcho1] * REPORT_S24_SCALE);
		for (nChannel = 2u; nChannel < NUM_CHANNELS; nChannel++)
		{
			Frames[(n * NUM_CHANNELS) + nChannel] = 0;
		}
		nEcho0 = (nEcho0 + 1u) % REPORT_ECHO0;
		nEcho1 = (nEcho1 + 1u) % REPORT_ECHO1;
	}
}

/* Sum of squares of one channel of Frames */
static float BlockEnergy(uint32_t nChannel)
{
	float fSum = 0.0f;
	uint32_t n;

	for (n = 0u; n < FRAMES_PER_BUFFER; n++)
	{
		float fX = (float)Frames[(n * NUM_CHANNELS) + nChannel] * (1.0f / REPORT_S24_SCALE);
		fSum += fX * fX;
	}
	return fSum;
}

/*
 * Runs the signal through the chain and prints its level before and after,
 * then keeps it running to time each block of a hop with converged filters.
 */
static void RunSignal(void)
{
	unsigned long long Best[REPORT_HOP_BLOCKS];
	unsigned long long nSum = 0ull;
	unsigned long long nPeak = 0ull;
	unsigned long long nStart;
	uint32_t nHop;
	uint32_t nBlock;
	uint32_t n;

	AudioProcessInit();
	StartSignal();
	for (nHop = 0u; nHop < REPORT_HOPS; nHop++)
	{
		float fIn = 0.0f;
		float fOut = 0.0f;

		for (nBlock = 0u; nBlock < REPORT_HOP_BLOCKS; nBlock++)
		{
			NextBlock(nHop);
			AudioProcess(Frames, Frames, FRAMES_PER_BUFFER, NUM_CHANNELS);
			fIn += BlockEnergy(WPE_CHANNELS);
			fOut += BlockEnergy(0u);
			if (nHop == REPORT_HOPS - 1u)
			{
				for (n = 0u; (n < FRAMES_PER_BUFFER) && ((nBlock * FRAMES_PER_BUFFER) + n < REPORT_TAIL); n++)
				{
					printf("trace,tail,%u,%.9g\n", (unsigned)((nBlock * FRAMES_PER_BUFFER) + n),
					       (double)((float)Frames[n * NUM_CHANNELS] * (1.0f / REPORT_S24_SCALE)));
				}
			}
		}
		printf("trace,in,%u,%.9g\n", (unsigned)nHop, (double)(fIn * (1.0f / (float)REPORT_HOP_FRAMES)));
		printf("trace,out,%u,%.9g\n", (unsigned)nHop, (double)(fOut * (1.0f / (float)REPORT_HOP_FRAMES)));
	}

	for (nBlock = 0u; nBlock < REPORT_HOP_BLOCKS; nBlock++)
	{
		Best[nBlock] = ~0ull;
	}
	for (nHop = 0u; nHop < REPORT_RUNS; nHop++)
	{
		for (nBlock = 0u; nBlock < REPORT_HOP_BLOCKS; nBlock++)
		{
			NextBlock(nHop);
			nStart = emuclk();
			AudioProcess(Frames, Frames, FRAMES_PER_BUFFER, NUM_CHANNELS);
			ReportKeep(emuclk() - nStart, &Best[nBlock]);
		}
	}
	for (nBlock = 0u; nBlock < REPORT_HOP_BLOCKS; nBlock++)
	{
		nSum += Best[nBlock];
		nPeak = (Best[nBlock] > nPeak) ? Best[nBlock] : nPeak;
	}
	ReportCycles("audio_process", REPORT_HOP_FRAMES, nSum);
	ReportCycles("audio_process_peak", FRAMES_PER_BUFFER, nPeak);
}

static void TimeParts(void)
{
	RealFft Fft;
	WpeTuning Tuning;
	Decimator Dec;
	Interpolator Int;
	Cplx X[WPE_CHANNELS];
	unsigned long long nFwd = ~0ull;
	unsigned long long nInv = ~0ull;
	unsigned long long nBin = ~0ull;
	unsigned long long nDec = ~0ull;
	unsigned long long nInt = ~0ull;
	unsigned long long nStart;
	uint32_t nRun;
	uint32_t nBlock;
	uint32_t n;

	(void)RealFftInit(&Fft, Twiddle, WPE_FFT_LEN);
	Tuning.nChannels = WPE_CHANNELS;
	Tuning.nDelay = WPE_DELAY;
	Tuning.nTaps = WPE_TAPS;
	Tuning.fForget = WpeSettings[WPE_SET_FORGET];
	Tuning.fFloor = WpeSettings[WPE_SET_FLOOR];
	Tuning.fLoad = WpeSettings[WPE_SET_LOAD];
	WpeBinReset(&Tuning, BinCov, BinFilter);
	memset(BinPast, 0, sizeof(BinPast));
	DecimatorInit(&Dec, Rate16kTaps, RateDelay, OLS_RATE_TAPS, OLS_FACTOR);

	for (nRun = 0u; nRun < REPORT_RUNS; nRun++)
	{
		for (n = 0u; n < WPE_FFT_LEN; n++)
		{
			Spectrum[n] = REPORT_LEVEL * NoiseNext(&nNoise);
		}
		nStart = emuclk();
		RealFftForward(&Fft, Spectrum);
		ReportKeep(emuclk() - nStart, &nFwd);

		for (n = 0u; n < WPE_CHANNELS; n++)
		{
			X[n] = ((const Cplx *)Spectrum)[nRun + 1u + n];
		}
		nStart = emuclk();
		(void)WpeBinUpdate(&Tuning, BinCov, BinFilter, BinPast, nRun % WPE_SLOTS(WPE_DELAY, WPE_TAPS),
		                   nRun % REPORT_SIZE, X);
		ReportKeep(emuclk() - nStart, &nBin);

		nStart = emuclk();
		RealFftInverse(&Fft, Spectrum);
		ReportKeep(emuclk() - nStart, &nInv);

		for (n = 0u; n < FRAMES_PER_BUFFER; n++)
		{
			High[n] = REPORT_LEVEL * NoiseNext(&nNoise);
		}
		nStart = emuclk();
		for (nBlock = 0u; nBlock < REPORT_HOP_BLOCKS; nBlock++)
		{
			(void)DecimatorProcess(&Dec, High, FRAMES_PER_BUFFER, Low);
		}
		ReportKeep(emuclk() - nStart, &nDec);
	}

	InterpolatorInit(&Int, Rate16kTaps, RateDelay, OLS_RATE_TAPS, OLS_FACTOR);
	for (nRun = 0u; nRun < REPORT_RUNS; nRun++)
	{
		nStart = emuclk();
		for (nBlock = 0u; nBlock < REPORT_HOP_BLOCKS; nBlock++)
		{
			(void)InterpolatorProcess(&Int, Low, High, FRAMES_PER_BUFFER);
		}
		ReportKeep(emuclk() - nStart, &nInt);
	}

	ReportCycles("fft512", WPE_FFT_LEN, nFwd);
	ReportCycles("ifft512", WPE_FFT_LEN, nInv);
	ReportCycles("wpe_bin", 1u, nBin);
	ReportCycles("resample", REPORT_HOP_FRAMES, (WPE_CHANNELS * nDec) + (2u * WPE_CHANNELS * nInt));
}

void ReportE06(void)
{
	RunSignal();
	TimeParts();
}

#endif /* EXPERIMENT_BUILT(6u) */
