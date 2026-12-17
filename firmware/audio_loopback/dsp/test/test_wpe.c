/*!
 * @file      test_wpe.c
 * @brief     Host-side tests for the online WPE dereverberation filter.
 *
 *            The update of one bin is checked against the same recursion
 *            written out in double precision with full matrices; the frames
 *            around it against a plain delay, which they are as long as the
 *            filter predicts nothing. The inverse correlation is watched over
 *            long runs of the inputs that are hard on recursive least
 *            squares: silence, and the same signal on both channels. Builds
 *            with any C99 compiler; see Makefile.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rfft.c"
#include "../wpe.c"
#include "../wpe_tables.c"
#include "../noise.h"

#define LEN             WPE_FFT_LEN
#define HOP             WPE_HOP
#define CHANNELS        (2u)
/* More than the firmware's chunks of 22 samples, and not a divisor of the hop */
#define SLACK           (50u)
/* The firmware's size, and a longer single-channel filter */
#define MAX_SIZE        (12u)
#define MAX_PAST        (16u)

/* Frames of the comparison with the double-precision recursion */
#define REF_FRAMES      (600u)
/* Allowed error of the output, relative to the input's rms */
#define REF_TOL         (2e-4)
/* Allowed error of reconstruction: two transforms' float rounding */
#define RECON_TOL       (2e-6)
/* Frames of the long runs: ten minutes at 16 ms each */
#define LONG_FRAMES     (37500u)

static uint32_t nFailures = 0u;

#define CHECK(cond, ...)                                   \
	do                                                     \
	{                                                      \
		if (!(cond))                                       \
		{                                                  \
			nFailures++;                                   \
			printf("  FAIL %s:%d: ", __FILE__, __LINE__);  \
			printf(__VA_ARGS__);                           \
			printf("\n");                                  \
		}                                                  \
	} while (0)

static float Twiddle[FFT_TWIDDLE_FLOATS(LEN)];
static RealFft Fft;
static float In[CHANNELS * WPE_IN_FLOATS(HOP)];
static float Out[CHANNELS * WPE_OUT_FLOATS(HOP)];
static float Spectra[CHANNELS * FFT_SPECTRUM_FLOATS(LEN)];
static float Cov[WPE_BINS * WPE_COV_FLOATS(MAX_SIZE)];
static Cplx Filter[WPE_BINS * WPE_FILTER_CPLX(MAX_SIZE, CHANNELS)];
static Cplx Past[WPE_BINS * MAX_PAST];

static WpeTuning MakeTuning(uint32_t nChannels, uint32_t nDelay, uint32_t nTaps)
{
	WpeTuning Tuning;

	Tuning.nChannels = nChannels;
	Tuning.nDelay = nDelay;
	Tuning.nTaps = nTaps;
	Tuning.fForget = WpeSettings[WPE_SET_FORGET];
	Tuning.fFloor = WpeSettings[WPE_SET_FLOOR];
	Tuning.fLoad = WpeSettings[WPE_SET_LOAD];
	return Tuning;
}

/* Splits the bins into two uneven bands over the shared buffers */
static void MakeBands(const WpeTuning *pTuning, WpeBand *pBands)
{
	uint32_t nSize = pTuning->nTaps * pTuning->nChannels;
	uint32_t nFirst = 100u;

	pBands[0].nBins = nFirst;
	pBands[0].pCov = Cov;
	pBands[0].pFilter = Filter;
	pBands[0].pPast = Past;
	pBands[1].nBins = WPE_BINS - nFirst;
	pBands[1].pCov = &Cov[nFirst * WPE_COV_FLOATS(nSize)];
	pBands[1].pFilter = &Filter[nFirst * WPE_FILTER_CPLX(nSize, pTuning->nChannels)];
	pBands[1].pPast = &Past[nFirst * WPE_PAST_CPLX(pTuning->nDelay, pTuning->nTaps, pTuning->nChannels)];
}

/*
 * The recursion of wpe.h in double precision: full matrices, nothing packed,
 * G and not its conjugate.
 */
typedef struct
{
	double re;
	double im;
} Dc;

static Dc DcMul(Dc a, Dc b)
{
	Dc z = { (a.re * b.re) - (a.im * b.im), (a.re * b.im) + (a.im * b.re) };
	return z;
}

static Dc DcConj(Dc a)
{
	Dc z = { a.re, -a.im };
	return z;
}

static Dc RefP[MAX_SIZE][MAX_SIZE];
static Dc RefG[MAX_SIZE][CHANNELS];
static Dc RefX[REF_FRAMES][CHANNELS];

static void RefUpdate(const WpeTuning *pT, uint32_t t, Dc *pY)
{
	uint32_t nSize = pT->nTaps * pT->nChannels;
	double fForget = pT->fForget;
	double fBump = nSize * (1.0 - fForget) * pT->fLoad;
	Dc u[MAX_SIZE];
	Dc g[MAX_SIZE];
	double fVar = 0.0;
	double fQ = 0.0;
	uint32_t i;
	uint32_t j;
	uint32_t m;

	for (i = 0u; i < nSize; i++)
	{
		uint32_t nBack = pT->nDelay + (i / pT->nChannels);
		u[i].re = 0.0;
		u[i].im = 0.0;
		if (t >= nBack)
		{
			u[i] = RefX[t - nBack][i % pT->nChannels];
		}
	}
	for (m = 0u; m < pT->nChannels; m++)
	{
		pY[m] = RefX[t][m];
		for (i = 0u; i < nSize; i++)
		{
			Dc z = DcMul(DcConj(RefG[i][m]), u[i]);
			pY[m].re -= z.re;
			pY[m].im -= z.im;
		}
		fVar += (pY[m].re * pY[m].re) + (pY[m].im * pY[m].im);
	}
	fVar = fmax(fVar / pT->nChannels, pT->fFloor);
	for (i = 0u; i < nSize; i++)
	{
		g[i].re = 0.0;
		g[i].im = 0.0;
		for (j = 0u; j < nSize; j++)
		{
			Dc z = DcMul(RefP[i][j], u[j]);
			g[i].re += z.re;
			g[i].im += z.im;
		}
		fQ += DcMul(DcConj(u[i]), g[i]).re;
	}
	for (i = 0u; i < nSize; i++)
	{
		for (m = 0u; m < pT->nChannels; m++)
		{
			Dc z = DcMul(g[i], DcConj(pY[m]));
			RefG[i][m].re += z.re / ((fForget * fVar) + fQ);
			RefG[i][m].im += z.im / ((fForget * fVar) + fQ);
		}
		for (j = 0u; j < nSize; j++)
		{
			Dc z = DcMul(g[i], DcConj(g[j]));
			RefP[i][j].re = (RefP[i][j].re - (z.re / ((fForget * fVar) + fQ))) / fForget;
			RefP[i][j].im = (RefP[i][j].im - (z.im / ((fForget * fVar) + fQ))) / fForget;
		}
	}

	/* loading: (R + b e e^H)^-1 by the matrix inversion lemma, and G = (R + b e e^H)^-1 R G */
	{
		uint32_t n = t % nSize;
		Dc c[MAX_SIZE];
		Dc Gn[CHANNELS];
		double fScale = fBump / (1.0 + (fBump * RefP[n][n].re));

		for (i = 0u; i < nSize; i++)
		{
			c[i] = RefP[i][n];
		}
		memcpy(Gn, RefG[n], sizeof(Gn));
		for (i = 0u; i < nSize; i++)
		{
			for (m = 0u; m < pT->nChannels; m++)
			{
				Dc z = DcMul(c[i], Gn[m]);
				RefG[i][m].re -= fScale * z.re;
				RefG[i][m].im -= fScale * z.im;
			}
			for (j = 0u; j < nSize; j++)
			{
				Dc z = DcMul(c[i], DcConj(c[j]));
				RefP[i][j].re -= fScale * z.re;
				RefP[i][j].im -= fScale * z.im;
			}
		}
	}
}

/*
 * A bin whose channels are noise of changing level with an echo three and
 * four frames later, through the float recursion and the reference.
 */
static void TestBin(uint32_t nChannels, uint32_t nDelay, uint32_t nTaps)
{
	WpeTuning Tuning = MakeTuning(nChannels, nDelay, nTaps);
	uint32_t nSize = nChannels * nTaps;
	uint32_t nSlots = WPE_SLOTS(nDelay, nTaps);
	uint32_t nState = NOISE_SEED;
	double fErr = 0.0;
	double fIn = 0.0;
	double fLate = 0.0;
	double fLateIn = 0.0;
	double fCovErr = 0.0;
	uint32_t nResets = 0u;
	uint32_t t;
	uint32_t m;
	uint32_t i;
	uint32_t j;

	memset(RefP, 0, sizeof(RefP));
	memset(RefG, 0, sizeof(RefG));
	for (i = 0u; i < nSize; i++)
	{
		RefP[i][i].re = 1.0 / Tuning.fLoad;
	}
	WpeBinReset(&Tuning, Cov, Filter);
	memset(Past, 0, sizeof(Past));

	for (t = 0u; t < REF_FRAMES; t++)
	{
		double fLevel = 0.1 + (2.0 * ((t / 7u) % 3u));
		double fRe = fLevel * NoiseNext(&nState);
		double fIm = fLevel * NoiseNext(&nState);
		Cplx X[CHANNELS];
		Dc Y[CHANNELS];

		for (m = 0u; m < nChannels; m++)
		{
			Dc x = { fRe, fIm + (0.1 * NoiseNext(&nState)) };

			if (t >= 4u)
			{
				x.re += (0.5 * RefX[t - 3u][0].re) - ((0.2 + (0.1 * m)) * RefX[t - 4u][0].im);
				x.im += (0.5 * RefX[t - 3u][0].im) + ((0.2 + (0.1 * m)) * RefX[t - 4u][0].re);
			}
			/* both recursions see the float values */
			X[m] = CplxMake((float)x.re, (float)x.im);
			RefX[t][m].re = X[m].re;
			RefX[t][m].im = X[m].im;
			fIn += (x.re * x.re) + (x.im * x.im);
		}
		RefUpdate(&Tuning, t, Y);
		nResets += WpeBinUpdate(&Tuning, Cov, Filter, Past, t % nSlots, t % nSize, X);
		for (m = 0u; m < nChannels; m++)
		{
			fErr = fmax(fErr, hypot(X[m].re - Y[m].re, X[m].im - Y[m].im));
			if (t >= REF_FRAMES / 2u)
			{
				/* what is left besides the noise that went in this frame */
				fLate += hypot(X[m].re - fRe, X[m].im - fIm);
				fLateIn += hypot(RefX[t][m].re - fRe, RefX[t][m].im - fIm);
			}
		}
	}
	fIn = sqrt(fIn / (REF_FRAMES * nChannels));

	i = 0u;
	for (t = 0u; t < nSize; t++)
	{
		fCovErr = fmax(fCovErr, fabs(Cov[i] - RefP[t][t].re) / RefP[t][t].re);
		i++;
		for (j = t + 1u; j < nSize; j++)
		{
			fCovErr = fmax(fCovErr, hypot(Cov[i] - RefP[t][j].re, Cov[i + 1u] - RefP[t][j].im) /
			                        sqrt(RefP[t][t].re * RefP[j][j].re));
			i += 2u;
		}
	}
	printf("  %u channel(s), D %u, K %u: output error %.1e, P error %.1e, echo left %.2f\n", (unsigned)nChannels,
	       (unsigned)nDelay, (unsigned)nTaps, fErr / fIn, fCovErr, fLate / fLateIn);
	CHECK(fErr / fIn < REF_TOL, "output differs from the reference by %.2e of the input", fErr / fIn);
	CHECK(fCovErr < 1e-2, "P differs from the reference by %.2e", fCovErr);
	CHECK(fLate < 0.5 * fLateIn, "the echo is not predicted: %.2f of it left", fLate / fLateIn);
	CHECK(nResets == 0u, "%u resets", (unsigned)nResets);
}

/* Cholesky factorisation of the packed P; returns 0 if a pivot is not positive */
static int32_t IsPositive(const float *pCov, uint32_t nSize)
{
	static Dc A[MAX_SIZE][MAX_SIZE];
	uint32_t i;
	uint32_t j;
	uint32_t k;

	for (i = 0u; i < nSize; i++)
	{
		A[i][i].re = *pCov++;
		A[i][i].im = 0.0;
		for (j = i + 1u; j < nSize; j++)
		{
			/* lower triangle: the conjugate of the stored one */
			A[j][i].re = *pCov++;
			A[j][i].im = -(double)*pCov++;
		}
	}
	for (k = 0u; k < nSize; k++)
	{
		if (!(A[k][k].re > 0.0))
		{
			return 0;
		}
		for (i = k + 1u; i < nSize; i++)
		{
			for (j = k + 1u; j <= i; j++)
			{
				Dc z = DcMul(A[i][k], DcConj(A[j][k]));
				A[i][j].re -= z.re / A[k][k].re;
				A[i][j].im -= z.im / A[k][k].re;
			}
		}
	}
	return 1;
}

typedef enum
{
	LONG_NOISE,         /* independent channels */
	LONG_SAME,          /* the same signal on both */
	LONG_ONE,           /* the second channel silent */
	LONG_BURSTS         /* noise with long digital silences */
} LongInput;

static void TestLongRun(LongInput nKind, const char *pName)
{
	WpeTuning Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_TAPS);
	uint32_t nSize = CHANNELS * WPE_TAPS;
	uint32_t nState = NOISE_SEED;
	uint32_t nResets = 0u;
	uint32_t nNegative = 0u;
	double fIn = 0.0;
	double fOut = 0.0;
	double fMax = 0.0;
	uint32_t t;
	uint32_t i;

	WpeBinReset(&Tuning, Cov, Filter);
	memset(Past, 0, sizeof(Past));
	for (t = 0u; t < LONG_FRAMES; t++)
	{
		Cplx X[CHANNELS];
		uint32_t nRow = 0u;

		X[0] = CplxMake(NoiseNext(&nState), NoiseNext(&nState));
		X[1] = CplxMake(NoiseNext(&nState), NoiseNext(&nState));
		if (nKind == LONG_SAME)
		{
			X[1] = X[0];
		}
		if ((nKind == LONG_ONE) || ((nKind == LONG_BURSTS) && ((t % 8000u) >= 1000u)))
		{
			X[1] = CplxMake(0.0f, 0.0f);
		}
		if ((nKind == LONG_BURSTS) && ((t % 8000u) >= 1000u))
		{
			X[0] = X[1];
		}
		fIn += (X[0].re * X[0].re) + (X[0].im * X[0].im);
		nResets += WpeBinUpdate(&Tuning, Cov, Filter, Past, t % WPE_SLOTS(WPE_DELAY, WPE_TAPS), t % nSize, X);
		fOut += (X[0].re * X[0].re) + (X[0].im * X[0].im);
		nNegative += (IsPositive(Cov, nSize) != 0) ? 0u : 1u;
		for (i = 0u; i < nSize; i++)
		{
			fMax = fmax(fMax, Cov[nRow]);
			nRow += 1u + (2u * (nSize - 1u - i));
		}
	}
	printf("  %-22s power out/in %.3f, largest P %.2f, resets %u\n", pName, fOut / fIn, fMax, (unsigned)nResets);
	CHECK(nNegative == 0u, "%s: P not positive definite in %u frames", pName, (unsigned)nNegative);
	CHECK(nResets == 0u, "%s: %u resets", pName, (unsigned)nResets);
	/*
	 * White frames cannot be predicted, so the output keeps the power but for
	 * the filter's own noise: a few per cent once it has settled, more while
	 * it has only seen a few times L frames, as after each silence
	 */
	CHECK((fOut / fIn > 0.95) && (fOut / fIn < ((nKind == LONG_BURSTS) ? 1.2 : 1.1)), "%s: power changed by %.3f",
	      pName, fOut / fIn);
}

/* A P that has gone wrong is replaced, and the bin works again */
static void TestRecovery(void)
{
	WpeTuning Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_TAPS);
	uint32_t nState = NOISE_SEED;
	uint32_t nResets = 0u;
	uint32_t t;
	Cplx X[CHANNELS];

	WpeBinReset(&Tuning, Cov, Filter);
	memset(Past, 0, sizeof(Past));
	for (t = 0u; t < 200u; t++)
	{
		if (t == 100u)
		{
			Cov[0] = -1.0f;
		}
		X[0] = CplxMake(NoiseNext(&nState), NoiseNext(&nState));
		X[1] = CplxMake(NoiseNext(&nState), NoiseNext(&nState));
		nResets += WpeBinUpdate(&Tuning, Cov, Filter, Past, t % WPE_SLOTS(WPE_DELAY, WPE_TAPS),
		                        t % (CHANNELS * WPE_TAPS), X);
	}
	CHECK(nResets == 1u, "%u resets, expected 1", (unsigned)nResets);
	CHECK(IsPositive(Cov, CHANNELS * WPE_TAPS) != 0, "P not positive definite after the reset");
	CHECK(isfinite(X[0].re) && isfinite(X[1].im), "output not finite after the reset");
}

#define STREAM_FRAMES   (40u * HOP)
static float StreamIn[CHANNELS][STREAM_FRAMES];
static float StreamOut[CHANNELS][STREAM_FRAMES];
static float StreamDelayed[CHANNELS][STREAM_FRAMES];
static float StreamOther[CHANNELS][STREAM_FRAMES];

/* Runs StreamIn through a fresh filter, nBlock samples a call */
static void RunStream(Wpe *pWpe, const WpeTuning *pTuning, uint32_t nBlock, float (*pOut)[STREAM_FRAMES])
{
	static WpeBand Bands[2];
	uint32_t nAt;
	uint32_t m;

	MakeBands(pTuning, Bands);
	CHECK(WpeInit(pWpe, pTuning, &Fft, WpeWindow, Bands, 2u, In, Out, Spectra, SLACK) == 0, "WpeInit refused");
	for (nAt = 0u; nAt < STREAM_FRAMES; nAt += nBlock)
	{
		uint32_t n = (STREAM_FRAMES - nAt < nBlock) ? (STREAM_FRAMES - nAt) : nBlock;

		for (m = 0u; m < pTuning->nChannels; m++)
		{
			WpePut(pWpe, m, &StreamIn[m][nAt], n);
			WpeGet(pWpe, m, &pOut[m][nAt], n);
			WpeGetInput(pWpe, m, &StreamDelayed[m][nAt], n);
		}
		WpeAdvance(pWpe, n);
	}
}

static double DelayError(float (*pOut)[STREAM_FRAMES], uint32_t nChannels)
{
	double fErr = 0.0;
	uint32_t m;
	uint32_t n;

	for (m = 0u; m < nChannels; m++)
	{
		for (n = 0u; n < STREAM_FRAMES; n++)
		{
			double fRef = (n >= 3u * HOP) ? StreamIn[m][n - (3u * HOP)] : 0.0;
			fErr = fmax(fErr, fabs(pOut[m][n] - fRef));
		}
	}
	return fErr;
}

static void TestStream(void)
{
	static const uint32_t Blocks[] = { 1u, 2u, 7u, 21u, 22u, 37u, SLACK };
	WpeTuning Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_TAPS);
	uint32_t nState = NOISE_SEED;
	double fErr;
	uint32_t nIndex;
	uint32_t m;
	uint32_t n;
	Wpe Filt;

	for (n = 0u; n < STREAM_FRAMES; n++)
	{
		for (m = 0u; m < CHANNELS; m++)
		{
			StreamIn[m][n] = 0.5f * NoiseNext(&nState);
		}
	}

	/* a floor far above the signal leaves the filter at zero: analysis and synthesis alone */
	Tuning.fFloor = 1e30f;
	RunStream(&Filt, &Tuning, 22u, StreamOut);
	fErr = DelayError(StreamOut, CHANNELS);
	printf("  reconstruction error %.1e after 3 hops\n", fErr);
	CHECK(fErr < RECON_TOL, "analysis and synthesis are not a delay of 3 hops: %.2e", fErr);
	CHECK(DelayError(StreamDelayed, CHANNELS) == 0.0, "WpeGetInput() is not the input 3 hops ago");

	Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_TAPS);
	RunStream(&Filt, &Tuning, 22u, StreamOut);
	CHECK(DelayError(StreamOut, CHANNELS) > 1e-3, "the filter did nothing");
	for (nIndex = 0u; nIndex < sizeof(Blocks) / sizeof(Blocks[0]); nIndex++)
	{
		RunStream(&Filt, &Tuning, Blocks[nIndex], StreamOther);
		CHECK(memcmp(StreamOther, StreamOut, sizeof(StreamOut)) == 0, "blocks of %u samples change the output",
		      (unsigned)Blocks[nIndex]);
	}
	CHECK(Filt.nResets == 0u, "%u resets", (unsigned)Filt.nResets);

	/* one channel, with as many taps as fit the same memory */
	Tuning = MakeTuning(1u, WPE_DELAY, 12u);
	RunStream(&Filt, &Tuning, 22u, StreamOut);
	CHECK(isfinite(StreamOut[0][STREAM_FRAMES - 1u]), "one channel: output not finite");

	/* digital silence stays silence */
	memset(StreamIn, 0, sizeof(StreamIn));
	Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_TAPS);
	RunStream(&Filt, &Tuning, 22u, StreamOut);
	CHECK(DelayError(StreamOut, CHANNELS) == 0.0, "silence in, sound out");
	CHECK(Filt.nResets == 0u, "silence: %u resets", (unsigned)Filt.nResets);
}

static void TestArguments(void)
{
	WpeTuning Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_TAPS);
	WpeBand Bands[2];
	Wpe Filt;

	MakeBands(&Tuning, Bands);
	CHECK(WpeInit(&Filt, &Tuning, &Fft, WpeWindow, Bands, 1u, In, Out, Spectra, SLACK) != 0, "missing bins accepted");
	CHECK(WpeInit(&Filt, &Tuning, &Fft, WpeWindow, Bands, 2u, In, Out, Spectra, HOP) != 0, "slack of a hop accepted");
	Tuning.nDelay = 0u;
	CHECK(WpeInit(&Filt, &Tuning, &Fft, WpeWindow, Bands, 2u, In, Out, Spectra, SLACK) != 0, "no delay accepted");
	Tuning = MakeTuning(CHANNELS, WPE_DELAY, WPE_MAX_SIZE);
	CHECK(WpeInit(&Filt, &Tuning, &Fft, WpeWindow, Bands, 2u, In, Out, Spectra, SLACK) != 0, "too many taps accepted");
}

int main(void)
{
	(void)RealFftInit(&Fft, Twiddle, LEN);

	printf("WPE settings\n");
	TestArguments();
	printf("WPE in one bin against double precision\n");
	TestBin(1u, WPE_DELAY, 12u);
	TestBin(CHANNELS, WPE_DELAY, WPE_TAPS);
	TestBin(CHANNELS, 3u, 4u);
	printf("WPE over %u frames\n", (unsigned)LONG_FRAMES);
	TestLongRun(LONG_NOISE, "independent channels");
	TestLongRun(LONG_SAME, "same on both channels");
	TestLongRun(LONG_ONE, "one channel silent");
	TestLongRun(LONG_BURSTS, "bursts and silence");
	TestRecovery();
	printf("WPE stream\n");
	TestStream();

	if (nFailures != 0u)
	{
		printf("%u check(s) failed\n", (unsigned)nFailures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
