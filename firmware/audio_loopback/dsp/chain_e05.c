/*!
 * @file      chain_e05.c
 * @brief     E05's chain: white noise through an unknown system, identified by
 *            the partitioned FDAF from what comes back at the inputs.
 *
 *            Channel 0 sends the noise x, channel 1 the same noise through
 *            the FDAF_LONG_TAPS system of fdaf_coeffs.h. With output 0 wired
 *            to input 0 and output 1 to input 1, both pass the same
 *            converters, so their delay cancels and the filter sees only the
 *            system. The converters add a constant of their own to each, which
 *            no common system explains and which the filter would fit instead
 *            of the noise, so both inputs pass the same DC blocker first.
 *            Being the same, it leaves the system between them unchanged.
 *            Channel 2 sends the error e, channel 3 the filter's
 *            output y; e fades away as the filter converges.
 *
 *            Everything runs at the codec rate. One hop is FDAF_HOP frames,
 *            four 64-frame blocks.
 */

#include <string.h>
#include "audio_process.h"
#include "chain.h"
#include "fir.h"
#include "fdaf.h"
#include "fdaf_coeffs.h"
#include "noise.h"
#include "experiment.h"

#if EXPERIMENT_BUILT(5u)

#if (FDAF_FFT_LEN != 2u * FDAF_HOP) || (FDAF_LONG_TAPS != FDAF_PARTS * FDAF_HOP)
#error "fdaf_coeffs.h does not match the overlap-save layout; rerun coursework/E05-fdaf/design.py"
#endif

/*
 * Noise peak as a fraction of full scale. The system has unit energy and
 * many taps, so its output is close to Gaussian with the noise's RMS, 0.14;
 * full scale is seven times that.
 */
#define E05_NOISE_LEVEL     (0.25f)
/* Pole of the DC blocker (1 - z^-1) / (1 - R z^-1): -3 dB near 10 Hz */
#define E05_DC_POLE         (0.9987f)

typedef struct
{
	float fIn;              /* the last input and output */
	float fOut;
} DcBlocker;

static float FdafTwiddle[FFT_TWIDDLE_FLOATS(FDAF_FFT_LEN)];
static RealFft FdafFft;
static float FdafState[FDAF_STATE_FLOATS(FDAF_FFT_LEN, FDAF_PARTS)];
static Fdaf FdafLive;

static uint32_t nNoiseState;
static float SystemDelay[FDAF_LONG_TAPS];
static FirFilter System;

static DcBlocker BlockerX;
static DcBlocker BlockerD;

/* The current chunk: the noise, what came back of it, and the filter's outputs */
static float ChunkNoise[AUDIO_PROCESS_MAX_FRAMES];
static float ChunkX[AUDIO_PROCESS_MAX_FRAMES];
static float ChunkD[AUDIO_PROCESS_MAX_FRAMES];
static float ChunkY[AUDIO_PROCESS_MAX_FRAMES];
static float ChunkE[AUDIO_PROCESS_MAX_FRAMES];

static ChainE05Level Level;

static void DcBlock(DcBlocker *pBlocker, const float *pIn, float *pOut, uint32_t nFrames)
{
	uint32_t n;

	for (n = 0u; n < nFrames; n++)
	{
		pBlocker->fOut = (pIn[n] - pBlocker->fIn) + (E05_DC_POLE * pBlocker->fOut);
		pBlocker->fIn = pIn[n];
		pOut[n] = pBlocker->fOut;
	}
}

void ChainE05Init(void)
{
	(void)RealFftInit(&FdafFft, FdafTwiddle, FDAF_FFT_LEN);
	FdafInit(&FdafLive, &FdafFft, FdafState, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
	FirInit(&System, FdafSystemLong, SystemDelay, FDAF_LONG_TAPS);
	nNoiseState = NOISE_SEED;
	memset(&BlockerX, 0, sizeof(BlockerX));
	memset(&BlockerD, 0, sizeof(BlockerD));
	memset(ChunkX, 0, sizeof(ChunkX));
	memset(ChunkY, 0, sizeof(ChunkY));
	memset(ChunkE, 0, sizeof(ChunkE));
	memset(&Level, 0, sizeof(Level));
}

void ChainE05Channel(uint32_t nChannel, const float *pIn, float *pOut, uint32_t nFrames)
{
	uint32_t n;

	switch (nChannel)
	{
		case 0u:
			for (n = 0u; n < nFrames; n++)
			{
				ChunkNoise[n] = E05_NOISE_LEVEL * NoiseNext(&nNoiseState);
			}
			DcBlock(&BlockerX, pIn, ChunkX, nFrames);
			memcpy(pOut, ChunkNoise, nFrames * sizeof(float));
			break;
		case 1u:
			FirProcess(&System, ChunkNoise, pOut, nFrames);
			DcBlock(&BlockerD, pIn, ChunkD, nFrames);
			FdafProcess(&FdafLive, ChunkX, ChunkD, ChunkY, ChunkE, nFrames);
			for (n = 0u; n < nFrames; n++)
			{
				Level.fX += ChunkX[n] * ChunkX[n];
				Level.fD += ChunkD[n] * ChunkD[n];
				Level.fE += ChunkE[n] * ChunkE[n];
			}
			Level.nFrames += nFrames;
			break;
		case 2u:
			memcpy(pOut, ChunkE, nFrames * sizeof(float));
			break;
		default:
			memcpy(pOut, ChunkY, nFrames * sizeof(float));
			break;
	}
}

ChainE05Level ChainE05TakeLevel(void)
{
	ChainE05Level Taken = Level;

	memset(&Level, 0, sizeof(Level));
	return Taken;
}

void ChainE05Taps(float *pTaps)
{
	FdafTaps(&FdafLive, pTaps);
}

#endif /* EXPERIMENT_BUILT(5u) */
