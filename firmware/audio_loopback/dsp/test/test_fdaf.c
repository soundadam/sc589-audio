/*!
 * @file      test_fdaf.c
 * @brief     Host-side tests for the frequency-domain adaptive filter.
 *
 *            Each way of keeping the weights is checked against the plain
 *            definition in double precision: direct convolution for y, direct
 *            correlation for the gradient. That reference needs no FFT but
 *            the DFT that gives the power in each bin, so the frames here are
 *            short. The sizes of E05 are then checked by what the filter is
 *            for: finding a known system. Builds with any C99 compiler; see
 *            Makefile.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rfft.c"
#include "../fir.c"
#include "../fdaf.c"
#include "../fdaf_coeffs.c"
#include "../noise.h"

#ifndef M_PI
#define M_PI            (3.14159265358979323846)
#endif

/* The short frames compared with the reference */
#define REF_HOP         (16u)
#define REF_LEN         (2u * REF_HOP)
#define REF_PARTS       (3u)
#define REF_HOPS        (200u)
#define REF_FRAMES      (REF_HOPS * REF_HOP)
/* Allowed difference from it; signals are a quarter of full scale */
#define REF_TOL         (2e-6)

/* E05's sizes: a second of signal */
#define RUN_FRAMES      (48000u)
#define RUN_BLOCK       (64u)
#define LONG_LEN        (2u * FDAF_LONG_TAPS)

static float Twiddle[FFT_TWIDDLE_FLOATS(LONG_LEN)];
static float State[FDAF_STATE_FLOATS(LONG_LEN, 1u) + FDAF_STATE_FLOATS(FDAF_FFT_LEN, FDAF_PARTS)];
static float SigX[RUN_FRAMES];
static float SigD[RUN_FRAMES];
static float SigY[RUN_FRAMES];
static float SigE[RUN_FRAMES];
static float OtherY[RUN_FRAMES];
static float OtherE[RUN_FRAMES];
static float Taps[FDAF_LONG_TAPS];
static float SysDelay[FDAF_LONG_TAPS];

static uint32_t nFailures = 0u;

#define CHECK(cond, ...)                                   \
	do                                                     \
	{                                                      \
		if (!(cond))                                       \
		{                                                  \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);    \
			printf(__VA_ARGS__);                           \
			printf("\n");                                  \
			nFailures++;                                   \
		}                                                  \
	} while (0)

static const char *const ModeNames[] = { "frequency", "time", "unconstrained" };

/* Noise at a quarter of full scale, through pSystem into SigD */
static void MakeSignals(const float *pSystem, uint32_t nTaps, uint32_t nFrames)
{
	FirFilter Fir;
	uint32_t nState = NOISE_SEED;
	uint32_t n;

	for (n = 0u; n < nFrames; n++)
	{
		SigX[n] = 0.25f * NoiseNext(&nState);
	}
	FirInit(&Fir, pSystem, SysDelay, nTaps);
	FirProcess(&Fir, SigX, SigD, nFrames);
}

static void Run(Fdaf *pFdaf, float *pY, float *pE, uint32_t nFrames, uint32_t nBlock)
{
	uint32_t n;

	for (n = 0u; n < nFrames; n += nBlock)
	{
		uint32_t nRun = ((nFrames - n) < nBlock) ? (nFrames - n) : nBlock;
		FdafProcess(pFdaf, &SigX[n], &SigD[n], &pY[n], &pE[n], nRun);
	}
}

/* ||w - h||^2 / ||h||^2 in dB */
static double Misalignment(Fdaf *pFdaf, const float *pSystem, uint32_t nTaps)
{
	double fErr = 0.0;
	double fRef = 0.0;
	uint32_t n;

	FdafTaps(pFdaf, Taps);
	for (n = 0u; n < nTaps; n++)
	{
		double fDiff = (double)Taps[n] - (double)pSystem[n];
		fErr += fDiff * fDiff;
		fRef += (double)pSystem[n] * (double)pSystem[n];
	}
	return 10.0 * log10(fErr / fRef);
}

/*
 * The filter by its definition, in the time domain. The normalisation
 * 1 / (P S[k]) is a circular filter on e; it is applied through the DFT. The
 * constrained modes keep lags 0 .. B-1 of the gradient, the other all N, so
 * its weights are N taps per partition and convolve circularly.
 */
static void TestReference(FdafMode eMode)
{
	static double W[REF_PARTS][REF_LEN];
	static double S[REF_HOP + 1u];
	static float RefSystem[REF_PARTS * REF_HOP];
	Fdaf Filter;
	RealFft Fft;
	double fWorstY = 0.0;
	double fWorstE = 0.0;
	double fWorstW = 0.0;
	uint32_t nHop;
	uint32_t p;
	uint32_t k;
	uint32_t n;
	uint32_t m;

	for (n = 0u; n < REF_PARTS * REF_HOP; n++)
	{
		RefSystem[n] = FdafSystemShort[n + 4u] * 2.0f;
	}
	MakeSignals(RefSystem, REF_PARTS * REF_HOP, REF_FRAMES);
	(void)RealFftInit(&Fft, Twiddle, REF_LEN);
	FdafInit(&Filter, &Fft, State, REF_PARTS, eMode, FDAF_STEP);
	Run(&Filter, SigY, SigE, REF_FRAMES, 5u);

	memset(W, 0, sizeof(W));
	memset(S, 0, sizeof(S));
	for (nHop = 0u; nHop + 1u < REF_HOPS; nHop++)
	{
		double X[REF_PARTS][REF_LEN];
		double fErr[REF_LEN];
		double fRe[REF_LEN];
		double fIm[REF_LEN];
		double fStep[REF_LEN];
		double fSum = 0.0;

		/* partition p's frame is the newest one p hops ago */
		for (p = 0u; p < REF_PARTS; p++)
		{
			for (n = 0u; n < REF_LEN; n++)
			{
				int32_t nAt = (int32_t)(nHop * REF_HOP + n) - (int32_t)((p + 1u) * REF_HOP);
				X[p][n] = (nAt >= 0) ? (double)SigX[nAt] : 0.0;
			}
		}

		for (n = 0u; n < REF_LEN; n++)
		{
			double fY = 0.0;

			fErr[n] = 0.0;
			if (n < REF_HOP)
			{
				continue;
			}
			for (p = 0u; p < REF_PARTS; p++)
			{
				for (m = 0u; m < REF_LEN; m++)
				{
					fY += W[p][m] * X[p][(n + REF_LEN - m) % REF_LEN];
				}
			}
			fErr[n] = (double)SigD[(nHop * REF_HOP) + n - REF_HOP] - fY;
			/* the C gives this hop's outputs during the next one */
			k = (nHop * REF_HOP) + n;
			fWorstY = fmax(fWorstY, fabs(fY - (double)SigY[k]));
			fWorstE = fmax(fWorstE, fabs(fErr[n] - (double)SigE[k]));
		}

		/* S, and E times the step over P S */
		for (k = 0u; k <= REF_HOP; k++)
		{
			double fXr = 0.0;
			double fXi = 0.0;

			fRe[k] = 0.0;
			fIm[k] = 0.0;
			for (n = 0u; n < REF_LEN; n++)
			{
				double fAngle = -2.0 * M_PI * (double)((k * n) % REF_LEN) / (double)REF_LEN;
				fXr += X[0][n] * cos(fAngle);
				fXi += X[0][n] * sin(fAngle);
				fRe[k] += fErr[n] * cos(fAngle);
				fIm[k] += fErr[n] * sin(fAngle);
			}
			fXr = (fXr * fXr) + (fXi * fXi);
			S[k] = fmax(fXr, (0.9 * S[k]) + (0.1 * fXr));
			fSum += S[k];
		}
		for (k = 0u; k <= REF_HOP; k++)
		{
			double fGain = 0.5 / (REF_PARTS * (S[k] + (0.1 * fSum / (REF_HOP + 1u)) + (1e-6 * REF_LEN)));
			fRe[k] *= fGain;
			fIm[k] *= fGain;
		}
		for (n = 0u; n < REF_LEN; n++)
		{
			fStep[n] = 0.0;
			for (k = 0u; k <= REF_HOP; k++)
			{
				double fAngle = 2.0 * M_PI * (double)((k * n) % REF_LEN) / (double)REF_LEN;
				double fTwice = ((k == 0u) || (k == REF_HOP)) ? 1.0 : 2.0;
				fStep[n] += fTwice * ((fRe[k] * cos(fAngle)) - (fIm[k] * sin(fAngle))) / (double)REF_LEN;
			}
		}

		for (p = 0u; p < REF_PARTS; p++)
		{
			for (m = 0u; m < ((eMode == FDAF_UNCONSTRAINED) ? REF_LEN : REF_HOP); m++)
			{
				for (n = 0u; n < REF_LEN; n++)
				{
					W[p][m] += fStep[n] * X[p][(n + REF_LEN - m) % REF_LEN];
				}
			}
		}
	}

	/* the taps after the same REF_HOPS - 1 frames */
	FdafInit(&Filter, &Fft, State, REF_PARTS, eMode, FDAF_STEP);
	Run(&Filter, OtherY, OtherE, (REF_HOPS - 1u) * REF_HOP, 5u);
	FdafTaps(&Filter, Taps);
	for (p = 0u; p < REF_PARTS; p++)
	{
		for (m = 0u; m < REF_HOP; m++)
		{
			fWorstW = fmax(fWorstW, fabs(W[p][m] - (double)Taps[(p * REF_HOP) + m]));
		}
	}

	printf("  %-13s y %.1e, e %.1e, taps %.1e\n", ModeNames[eMode], fWorstY, fWorstE, fWorstW);
	CHECK(fWorstY < REF_TOL, "%s: y is off by %.3g", ModeNames[eMode], fWorstY);
	CHECK(fWorstE < REF_TOL, "%s: e is off by %.3g", ModeNames[eMode], fWorstE);
	CHECK(fWorstW < REF_TOL, "%s: the taps are off by %.3g", ModeNames[eMode], fWorstW);
}

/* E05's filters find their systems; without the constraint the partitions do not */
static void TestIdentify(void)
{
	static const struct
	{
		const char *pName;
		const float *pSystem;
		uint32_t nLen;
		uint32_t nParts;
		FdafMode eMode;
		double fBelow;      /* misalignment after a second, dB */
		double fAbove;
	} Runs[] =
	{
		{ "plain 256, frequency", FdafSystemShort, FDAF_FFT_LEN, 1u, FDAF_FREQUENCY, -100.0, -200.0 },
		{ "plain 256, time", FdafSystemShort, FDAF_FFT_LEN, 1u, FDAF_TIME, -100.0, -200.0 },
		{ "partitioned 4 x 256, frequency", FdafSystemLong, FDAF_FFT_LEN, FDAF_PARTS, FDAF_FREQUENCY, -35.0, -200.0 },
		{ "partitioned 4 x 256, time", FdafSystemLong, FDAF_FFT_LEN, FDAF_PARTS, FDAF_TIME, -35.0, -200.0 },
		{ "partitioned, unconstrained", FdafSystemLong, FDAF_FFT_LEN, FDAF_PARTS, FDAF_UNCONSTRAINED, -10.0, -25.0 },
		{ "plain 1024, frequency", FdafSystemLong, LONG_LEN, 1u, FDAF_FREQUENCY, -35.0, -200.0 },
	};
	Fdaf Filter;
	RealFft Fft;
	uint32_t nIndex;

	for (nIndex = 0u; nIndex < sizeof(Runs) / sizeof(Runs[0]); nIndex++)
	{
		uint32_t nTaps = Runs[nIndex].nParts * (Runs[nIndex].nLen / 2u);
		double fDb;

		MakeSignals(Runs[nIndex].pSystem, nTaps, RUN_FRAMES);
		(void)RealFftInit(&Fft, Twiddle, Runs[nIndex].nLen);
		FdafInit(&Filter, &Fft, State, Runs[nIndex].nParts, Runs[nIndex].eMode, FDAF_STEP);
		Run(&Filter, SigY, SigE, RUN_FRAMES, RUN_BLOCK);
		fDb = Misalignment(&Filter, Runs[nIndex].pSystem, nTaps);
		printf("  %-31s %7.1f dB\n", Runs[nIndex].pName, fDb);
		CHECK((fDb < Runs[nIndex].fBelow) && (fDb > Runs[nIndex].fAbove),
		      "%s: misalignment %.1f dB", Runs[nIndex].pName, fDb);
	}
}

/* Spreading the updates over the hop must not depend on how the blocks fall */
static void TestBlocks(void)
{
	static const uint32_t Blocks[] = { 1u, 7u, 255u, 256u, 1000u };
	Fdaf Filter;
	RealFft Fft;
	uint32_t nIndex;
	const uint32_t nFrames = 12000u;

	MakeSignals(FdafSystemLong, FDAF_LONG_TAPS, nFrames);
	(void)RealFftInit(&Fft, Twiddle, FDAF_FFT_LEN);
	FdafInit(&Filter, &Fft, State, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
	Run(&Filter, SigY, SigE, nFrames, RUN_BLOCK);
	for (nIndex = 0u; nIndex < sizeof(Blocks) / sizeof(Blocks[0]); nIndex++)
	{
		FdafInit(&Filter, &Fft, State, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
		Run(&Filter, OtherY, OtherE, nFrames, Blocks[nIndex]);
		CHECK(memcmp(SigY, OtherY, nFrames * sizeof(float)) == 0, "y changes with blocks of %u", (unsigned)Blocks[nIndex]);
		CHECK(memcmp(SigE, OtherE, nFrames * sizeof(float)) == 0, "e changes with blocks of %u", (unsigned)Blocks[nIndex]);
	}
}

/* Reading the taps in the middle of a hop finishes its updates early, which must change nothing */
static void TestTapsMidHop(void)
{
	Fdaf Filter;
	RealFft Fft;
	uint32_t n;
	const uint32_t nFrames = 6400u;

	MakeSignals(FdafSystemLong, FDAF_LONG_TAPS, nFrames);
	(void)RealFftInit(&Fft, Twiddle, FDAF_FFT_LEN);
	FdafInit(&Filter, &Fft, State, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
	Run(&Filter, SigY, SigE, nFrames, RUN_BLOCK);
	FdafInit(&Filter, &Fft, State, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
	for (n = 0u; n < nFrames; n += RUN_BLOCK)
	{
		FdafProcess(&Filter, &SigX[n], &SigD[n], &OtherY[n], &OtherE[n], RUN_BLOCK);
		FdafTaps(&Filter, Taps);
	}
	CHECK(memcmp(SigE, OtherE, nFrames * sizeof(float)) == 0, "reading the taps changes the filter");
}

/*
 * Silence leaves the weights alone, and the filter stays stable when the
 * signal starts, stops and comes back at another level, as when a cable is
 * plugged in while the board runs.
 */
static void TestSilence(void)
{
	Fdaf Filter;
	RealFft Fft;
	uint32_t n;
	float fPeak = 0.0f;
	double fDb;

	(void)RealFftInit(&Fft, Twiddle, FDAF_FFT_LEN);
	memset(SigX, 0, sizeof(SigX));
	memset(SigD, 0, sizeof(SigD));
	FdafInit(&Filter, &Fft, State, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
	Run(&Filter, SigY, SigE, 4096u, RUN_BLOCK);
	FdafTaps(&Filter, Taps);
	for (n = 0u; n < FDAF_LONG_TAPS; n++)
	{
		fPeak = (fabsf(Taps[n]) > fPeak) ? fabsf(Taps[n]) : fPeak;
	}
	CHECK(fPeak == 0.0f, "silence moved the weights by %g", (double)fPeak);

	MakeSignals(FdafSystemLong, FDAF_LONG_TAPS, RUN_FRAMES);
	for (n = 0u; n < RUN_FRAMES; n++)
	{
		/* 0.1 s off, 0.4 s on, 0.1 s off, then on 26 dB louder than the part before */
		float fGain = (n < 4800u) ? 0.0f : ((n < 24000u) ? 0.1f : ((n < 28800u) ? 0.0f : 2.0f));
		SigX[n] *= fGain;
	}
	{
		FirFilter Fir;
		FirInit(&Fir, FdafSystemLong, SysDelay, FDAF_LONG_TAPS);
		FirProcess(&Fir, SigX, SigD, RUN_FRAMES);
	}
	FdafInit(&Filter, &Fft, State, FDAF_PARTS, FDAF_FREQUENCY, FDAF_STEP);
	Run(&Filter, SigY, SigE, RUN_FRAMES, RUN_BLOCK);
	fPeak = 0.0f;
	for (n = 0u; n < RUN_FRAMES; n++)
	{
		fPeak = (fabsf(SigE[n]) > fPeak) ? fabsf(SigE[n]) : fPeak;
	}
	fDb = Misalignment(&Filter, FdafSystemLong, FDAF_LONG_TAPS);
	printf("  largest error %.2f, misalignment at the end %.1f dB\n", (double)fPeak, fDb);
	CHECK(fPeak < 1.0f, "the error reaches %g", (double)fPeak);
	CHECK(fDb < -20.0, "misalignment %.1f dB after the level changes", fDb);
}

int main(void)
{
	printf("FDAF against its definition in the time domain\n");
	TestReference(FDAF_FREQUENCY);
	TestReference(FDAF_TIME);
	TestReference(FDAF_UNCONSTRAINED);
	printf("System identification, one second of noise\n");
	TestIdentify();
	printf("FDAF block sizes\n");
	TestBlocks();
	TestTapsMidHop();
	printf("FDAF across pauses and level changes\n");
	TestSilence();

	if (nFailures != 0u)
	{
		printf("%u check(s) failed\n", nFailures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
