/*!
 * @file      report_e05.c
 * @brief     Runs E05's adaptive filters on the board and prints the result.
 *
 *            Before the audio starts, in memory only: noise through the
 *            known systems of fdaf_coeffs.h, identified by each filter.
 *              trace,erle_<name>,<n>,<dB>      power of d over power of e, in
 *                                              the n-th REPORT_WINDOW samples
 *              diff,<name>,<dB>                misalignment ||w - h||^2 / ||h||^2
 *                                              at the end
 *              ir,<name>,<n>,<w[n]>            the taps of fdaf256 and pfdaf1024
 *              cycles,<name>,<frames>,<cycles> a steady REPORT_WINDOW of samples
 *              cycles,<name>_peak,64,<cycles>  its busiest 64-frame block
 *            The names: fdaf256 (one partition), with the suffix _time
 *            (weights kept as taps) or _free (no constraint); pfdaf1024 (four
 *            partitions of 256) and pfdaf1024_free; fdaf1024 (one partition,
 *            2048-point FFT). chain is the whole of AudioProcess() with its
 *            outputs copied to its inputs.
 *
 *            While the audio runs, from what comes in at the converters:
 *              live,<s>,<x>,<d>,<e>            mean squares over a second
 *              ir,live,<n>,<w[n]>              the taps, after every
 *                                              LIVE_SETTLE_S seconds of x and
 *                                              d coming in, then
 *              live,done
 *            coursework/E05-fdaf/live.py saves them.
 */

#include <sys/platform.h>
#include <builtins.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "adc_dac_playback.h"
#include "dsp/audio_process.h"
#include "dsp/chain.h"
#include "dsp/rfft.h"
#include "dsp/fir.h"
#include "dsp/fdaf.h"
#include "dsp/fdaf_coeffs.h"
#include "dsp/noise.h"
#include "dsp/experiment.h"
#include "platform/live_report.h"
#include "platform/report.h"

#if EXPERIMENT_BUILT(5u)

#if FDAF_SAMPLE_RATE != SAMPLE_RATE
#error "fdaf_coeffs was designed for another sample rate; rerun coursework/E05-fdaf/design.py"
#endif

/* Frames of the one-partition filter with as many taps as the partitioned one */
#define REPORT_LONG_LEN     (2u * FDAF_LONG_TAPS)
/* Samples per point of the convergence traces, and per timed stretch: one hop of that filter */
#define REPORT_WINDOW       FDAF_LONG_TAPS
#define REPORT_BLOCKS       (REPORT_WINDOW / FRAMES_PER_BUFFER)
/* Half a second of noise for the 256-tap filters, two for the 1024-tap ones */
#define REPORT_SHORT_WINDOWS ((SAMPLE_RATE / 2u) / REPORT_WINDOW)
#define REPORT_LONG_WINDOWS ((SAMPLE_RATE * 2u) / REPORT_WINDOW)
/* Noise peak, as a fraction of full scale */
#define REPORT_LEVEL        (0.25f)
/* Keeps log10f() off zero: 200 dB under full scale */
#define REPORT_TINY         (1e-20f)

#if (REPORT_WINDOW % FRAMES_PER_BUFFER) != 0u
#error "a hop of the longest filter must be whole blocks"
#endif

/* Live: the filter's time to settle, and the mean square that counts as a signal, -50 dB */
#define LIVE_SETTLE_S       (10u)
#define LIVE_SIGNAL         (1e-5f)

static float ShortTwiddle[FFT_TWIDDLE_FLOATS(FDAF_FFT_LEN)];
static float LongTwiddle[FFT_TWIDDLE_FLOATS(REPORT_LONG_LEN)];
static RealFft ShortFft;
static RealFft LongFft;
/* One filter at a time; the one with the long frames needs the most */
static float State[FDAF_STATE_FLOATS(REPORT_LONG_LEN, 1u)];
static Fdaf Filter;

static uint32_t nNoise;
static float SystemDelay[FDAF_LONG_TAPS];
static FirFilter System;

static float BlockX[FRAMES_PER_BUFFER];
static float BlockD[FRAMES_PER_BUFFER];
static float BlockY[FRAMES_PER_BUFFER];
static float BlockE[FRAMES_PER_BUFFER];
static float Taps[FDAF_LONG_TAPS];
static float Spectrum[FFT_SPECTRUM_FLOATS(REPORT_LONG_LEN)];
static int32_t Frames[FRAMES_PER_BUFFER * NUM_CHANNELS];

static float Db(float fRatio)
{
	return 10.0f * log10f(fRatio + REPORT_TINY);
}

/* Prints the distance of Taps from the system's */
static void PrintMisalignment(const char *pName, const float *pSystem, uint32_t nTaps)
{
	float fErr = 0.0f;
	float fRef = 0.0f;
	uint32_t n;

	for (n = 0u; n < nTaps; n++)
	{
		fErr += (Taps[n] - pSystem[n]) * (Taps[n] - pSystem[n]);
		fRef += pSystem[n] * pSystem[n];
	}
	printf("diff,%s,%.2f\n", pName, (double)Db(fErr / fRef));
}

/* The next block of noise and of the system's output */
static void NextBlock(void)
{
	uint32_t n;

	for (n = 0u; n < FRAMES_PER_BUFFER; n++)
	{
		BlockX[n] = REPORT_LEVEL * NoiseNext(&nNoise);
	}
	FirProcess(&System, BlockX, BlockD, FRAMES_PER_BUFFER);
}

/*
 * Lets one filter identify a system from nWindows of noise and prints how it
 * converged, then times it on REPORT_RUNS more.
 *
 * Parameters
 *  pName       name in the printed lines
 *  pFft        transform of the filter's frames
 *  nParts      partitions of the filter
 *  eMode       how it keeps its weights
 *  pSystem     the system, as many taps as the filter
 *  nWindows    noise to run, in REPORT_WINDOWs
 *  bPrintTaps  whether to print the taps it finds
 *
 * Returns
 *  None
 *
 */
static void Identify(const char *pName, const RealFft *pFft, uint32_t nParts, FdafMode eMode,
                     const float *pSystem, uint32_t nWindows, uint32_t bPrintTaps)
{
	static unsigned long long Best[REPORT_BLOCKS];
	char Name[32];
	uint32_t nTaps = nParts * (pFft->nLen / 2u);
	unsigned long long nSum = 0ull;
	unsigned long long nPeak = 0ull;
	unsigned long long nStart;
	uint32_t nWindow;
	uint32_t nBlock;
	uint32_t n;

	nNoise = NOISE_SEED;
	FirInit(&System, pSystem, SystemDelay, nTaps);
	FdafInit(&Filter, pFft, State, nParts, eMode, FDAF_STEP);

	for (nWindow = 0u; nWindow < nWindows; nWindow++)
	{
		float fD = 0.0f;
		float fE = 0.0f;

		for (nBlock = 0u; nBlock < REPORT_BLOCKS; nBlock++)
		{
			NextBlock();
			FdafProcess(&Filter, BlockX, BlockD, BlockY, BlockE, FRAMES_PER_BUFFER);
			for (n = 0u; n < FRAMES_PER_BUFFER; n++)
			{
				/* y + e is the d that belongs to this e, one hop ago */
				fD += (BlockY[n] + BlockE[n]) * (BlockY[n] + BlockE[n]);
				fE += BlockE[n] * BlockE[n];
			}
		}
		/* the first window of the long frames has no output yet */
		printf("trace,erle_%s,%u,%.2f\n", pName, (unsigned)nWindow,
		       (double)((fD > 0.0f) ? Db(fD / (fE + REPORT_TINY)) : 0.0f));
	}

	FdafTaps(&Filter, Taps);
	PrintMisalignment(pName, pSystem, nTaps);
	for (n = 0u; (bPrintTaps != 0u) && (n < nTaps); n++)
	{
		printf("ir,%s,%u,%.9g\n", pName, (unsigned)n, (double)Taps[n]);
	}

	for (nBlock = 0u; nBlock < REPORT_BLOCKS; nBlock++)
	{
		Best[nBlock] = ~0ull;
	}
	for (nWindow = 0u; nWindow < REPORT_RUNS; nWindow++)
	{
		for (nBlock = 0u; nBlock < REPORT_BLOCKS; nBlock++)
		{
			NextBlock();
			nStart = emuclk();
			FdafProcess(&Filter, BlockX, BlockD, BlockY, BlockE, FRAMES_PER_BUFFER);
			ReportKeep(emuclk() - nStart, &Best[nBlock]);
		}
	}
	for (nBlock = 0u; nBlock < REPORT_BLOCKS; nBlock++)
	{
		nSum += Best[nBlock];
		nPeak = (Best[nBlock] > nPeak) ? Best[nBlock] : nPeak;
	}
	ReportCycles(pName, REPORT_WINDOW, nSum);
	(void)sprintf(Name, "%s_peak", pName);
	ReportCycles(Name, FRAMES_PER_BUFFER, nPeak);
}

/* Times one forward transform */
static void TimeFft(const char *pName, const RealFft *pFft)
{
	unsigned long long nBest = ~0ull;
	unsigned long long nStart;
	uint32_t nRun;
	uint32_t n;

	for (nRun = 0u; nRun < REPORT_RUNS; nRun++)
	{
		for (n = 0u; n < pFft->nLen; n++)
		{
			Spectrum[n] = REPORT_LEVEL * NoiseNext(&nNoise);
		}
		nStart = emuclk();
		RealFftForward(pFft, Spectrum);
		ReportKeep(emuclk() - nStart, &nBest);
	}
	ReportCycles(pName, pFft->nLen, nBest);
}

/*
 * Runs AudioProcess() in place, so each block's outputs are the next one's
 * inputs: the wiring of the experiment without the converters. Times it over
 * one hop once the filter has converged.
 */
static void RunChain(void)
{
	static unsigned long long Best[FDAF_HOP / FRAMES_PER_BUFFER];
	const uint32_t nHopBlocks = FDAF_HOP / FRAMES_PER_BUFFER;
	const uint32_t nBlocks = REPORT_LONG_WINDOWS * REPORT_BLOCKS;
	unsigned long long nSum = 0ull;
	unsigned long long nPeak = 0ull;
	unsigned long long nStart;
	uint32_t nBlock;

	for (nBlock = 0u; nBlock < nHopBlocks; nBlock++)
	{
		Best[nBlock] = ~0ull;
	}
	memset(Frames, 0, sizeof(Frames));
	AudioProcessInit();
	for (nBlock = 0u; nBlock < nBlocks; nBlock++)
	{
		nStart = emuclk();
		AudioProcess(Frames, Frames, FRAMES_PER_BUFFER, NUM_CHANNELS);
		ReportKeep(emuclk() - nStart, &Best[nBlock % nHopBlocks]);
	}
	ChainE05Taps(Taps);
	PrintMisalignment("chain", FdafSystemLong, FDAF_LONG_TAPS);

	for (nBlock = 0u; nBlock < nHopBlocks; nBlock++)
	{
		nSum += Best[nBlock];
		nPeak = (Best[nBlock] > nPeak) ? Best[nBlock] : nPeak;
	}
	ReportCycles("audio_process", FDAF_HOP, nSum);
	ReportCycles("audio_process_peak", FRAMES_PER_BUFFER, nPeak);
}

void ReportE05(void)
{
	(void)RealFftInit(&ShortFft, ShortTwiddle, FDAF_FFT_LEN);
	(void)RealFftInit(&LongFft, LongTwiddle, REPORT_LONG_LEN);
	nNoise = NOISE_SEED;
	TimeFft("fft512", &ShortFft);
	TimeFft("fft2048", &LongFft);

	Identify("fdaf256", &ShortFft, 1u, FDAF_FREQUENCY, FdafSystemShort, REPORT_SHORT_WINDOWS, 1u);
	Identify("fdaf256_time", &ShortFft, 1u, FDAF_TIME, FdafSystemShort, REPORT_SHORT_WINDOWS, 0u);
	Identify("fdaf256_free", &ShortFft, 1u, FDAF_UNCONSTRAINED, FdafSystemShort, REPORT_SHORT_WINDOWS, 0u);
	Identify("pfdaf1024", &ShortFft, FDAF_PARTS, FDAF_FREQUENCY, FdafSystemLong, REPORT_LONG_WINDOWS, 1u);
	Identify("pfdaf1024_free", &ShortFft, FDAF_PARTS, FDAF_UNCONSTRAINED, FdafSystemLong, REPORT_LONG_WINDOWS, 0u);
	Identify("fdaf1024", &LongFft, 1u, FDAF_FREQUENCY, FdafSystemLong, REPORT_LONG_WINDOWS, 0u);
	RunChain();
}

/* Where the live report has got to */
static uint32_t nLiveBlocks;
static uint32_t nLiveSeconds;
static uint32_t nSignalSeconds;
static uint32_t nTapsSent;
static uint32_t bTapsHeld;

/*
 * The next live line, or none: the levels once a second, and one copy of the
 * taps whenever LIVE_SETTLE_S seconds of signal have gone by, so a reader may
 * join at any time. The counts run in blocks of AudioProcess(), as this is called
 * after each while no line is going out.
 */
static int LiveLine(char *pLine)
{
	ChainE05Level Now;
	float fScale;

	if (bTapsHeld != 0u)
	{
		if (nTapsSent < FDAF_LONG_TAPS)
		{
			int nChars = sprintf(pLine, "ir,live,%u,%.6e", (unsigned)nTapsSent, (double)Taps[nTapsSent]);
			nTapsSent++;
			return nChars;
		}
		bTapsHeld = 0u;
		nSignalSeconds = 0u;
		(void)ChainE05TakeLevel();
		return sprintf(pLine, "live,done");
	}

	nLiveBlocks++;
	if (nLiveBlocks < (SAMPLE_RATE / FRAMES_PER_BUFFER))
	{
		return 0;
	}
	nLiveBlocks = 0u;
	nLiveSeconds++;
	Now = ChainE05TakeLevel();
	fScale = 1.0f / (float)Now.nFrames;
	if (((Now.fX * fScale) > LIVE_SIGNAL) && ((Now.fD * fScale) > LIVE_SIGNAL))
	{
		nSignalSeconds++;
	}
	else
	{
		nSignalSeconds = 0u;
	}
	if (nSignalSeconds == LIVE_SETTLE_S)
	{
		/* a copy, as the filter goes on adapting while they are sent */
		ChainE05Taps(Taps);
		nTapsSent = 0u;
		bTapsHeld = 1u;
	}
	return sprintf(pLine, "live,%u,%.4e,%.4e,%.4e", (unsigned)nLiveSeconds,
	               (double)(Now.fX * fScale), (double)(Now.fD * fScale), (double)(Now.fE * fScale));
}

void LiveE05(void)
{
	nLiveBlocks = 0u;
	nLiveSeconds = 0u;
	nSignalSeconds = 0u;
	nTapsSent = 0u;
	bTapsHeld = 0u;
	LiveReportStart(LiveLine);
}

#endif /* EXPERIMENT_BUILT(5u) */
