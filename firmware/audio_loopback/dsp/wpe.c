/*!
 * @file      wpe.c
 * @brief     Online dereverberation by the weighted prediction error method.
 */

#include <stddef.h>
#include <string.h>
#include "wpe.h"
#include "speed.h"

/* Hops in the input ring: the two of a frame, the one coming in, and one more for WpeGetInput() */
#define WPE_IN_HOPS     (4u)
/*
 * Rough cost of one windowed FFT or inverse, in bin updates, for spreading the
 * work evenly; being off only makes some calls longer than others
 */
#define WPE_FFT_COST    (8u)
/*
 * With the loading, P's diagonal stays near or below 1 / fLoad. Beyond this
 * many times that, rounding has taken over
 */
#define WPE_COV_LIMIT   (4.0f)

/*
 * g = P v for the packed Hermitian P. Each stored element serves its own row
 * and, conjugated, the mirrored one.
 */
static void WpeCovTimes(const float *pCov, const Cplx *pV, Cplx *pG, uint32_t nSize)
{
	uint32_t i;
	uint32_t j;

	for (i = 0u; i < nSize; i++)
	{
		pG[i] = CplxMake(0.0f, 0.0f);
	}
	for (i = 0u; i < nSize; i++)
	{
		const Cplx vi = pV[i];
		float fRe = pG[i].re + (pCov[0] * vi.re);
		float fIm = pG[i].im + (pCov[0] * vi.im);
		const Cplx *pRow = (const Cplx *)&pCov[1];
		uint32_t nRight = nSize - 1u - i;
		const Cplx *pVj = &pV[i + 1u];
		Cplx *pGj = &pG[i + 1u];

		for (j = 0u; j < nRight; j++)
		{
			const Cplx p = pRow[j];

			fRe += (p.re * pVj[j].re) - (p.im * pVj[j].im);
			fIm += (p.re * pVj[j].im) + (p.im * pVj[j].re);
			pGj[j].re += (p.re * vi.re) + (p.im * vi.im);
			pGj[j].im += (p.re * vi.im) - (p.im * vi.re);
		}
		pG[i] = CplxMake(fRe, fIm);
		pCov += 1u + (2u * nRight);
	}
}

/*
 * P <- (P - fScale v v^H) fGain. Only the diagonal and what is right of it
 * are stored, so P stays Hermitian whatever the rounding.
 *
 * Returns 0 if the diagonal is still inside (0, fLimit), 1 if not.
 */
static uint32_t WpeCovDowndate(float *pCov, const Cplx *pV, uint32_t nSize, float fScale, float fGain, float fLimit)
{
	uint32_t nBad = 0u;
	uint32_t i;
	uint32_t j;

	for (i = 0u; i < nSize; i++)
	{
		const float fRe = fScale * pV[i].re;
		const float fIm = fScale * pV[i].im;
		const float fDiag = (pCov[0] - ((fRe * pV[i].re) + (fIm * pV[i].im))) * fGain;
		Cplx *pRow = (Cplx *)&pCov[1];
		const Cplx *pVj = &pV[i + 1u];
		uint32_t nRight = nSize - 1u - i;

		pCov[0] = fDiag;
		if (!((fDiag > 0.0f) && (fDiag < fLimit)))
		{
			nBad = 1u;
		}
		for (j = 0u; j < nRight; j++)
		{
			pRow[j].re = (pRow[j].re - ((fRe * pVj[j].re) + (fIm * pVj[j].im))) * fGain;
			pRow[j].im = (pRow[j].im - ((fIm * pVj[j].re) - (fRe * pVj[j].im))) * fGain;
		}
		pCov += 1u + (2u * nRight);
	}
	return nBad;
}

/*
 * c = P e_n, column nColumn of P. Returns its diagonal element.
 */
static float WpeCovColumn(const float *pCov, uint32_t nSize, uint32_t nColumn, Cplx *pC)
{
	uint32_t i;

	for (i = 0u; i < nColumn; i++)
	{
		/* row i holds P[i][i], then P[i][i+1] onwards */
		pC[i] = ((const Cplx *)&pCov[1])[nColumn - i - 1u];
		pCov += 1u + (2u * (nSize - 1u - i));
	}
	pC[nColumn] = CplxMake(pCov[0], 0.0f);
	for (i = nColumn + 1u; i < nSize; i++)
	{
		pC[i] = CplxConj(((const Cplx *)&pCov[1])[i - nColumn - 1u]);
	}
	return pCov[0];
}

void WpeBinReset(const WpeTuning *pTuning, float *pCov, Cplx *pFilter)
{
	uint32_t nSize = pTuning->nTaps * pTuning->nChannels;
	uint32_t i;

	memset(pCov, 0, WPE_COV_FLOATS(nSize) * sizeof(float));
	memset(pFilter, 0, WPE_FILTER_CPLX(nSize, pTuning->nChannels) * sizeof(Cplx));
	for (i = 0u; i < nSize; i++)
	{
		pCov[0] = 1.0f / pTuning->fLoad;
		pCov += 1u + (2u * (nSize - 1u - i));
	}
}

uint32_t WpeBinUpdate(const WpeTuning *pTuning, float *pCov, Cplx *pFilter, Cplx *pPast,
                      uint32_t nSlot, uint32_t nTurn, Cplx *pX)
{
	const uint32_t nChannels = pTuning->nChannels;
	const uint32_t nSize = pTuning->nTaps * nChannels;
	const uint32_t nSlots = WPE_SLOTS(pTuning->nDelay, pTuning->nTaps);
	const float fLimit = WPE_COV_LIMIT / pTuning->fLoad;
	const float fBump = (float)nSize * (1.0f - pTuning->fForget) * pTuning->fLoad;
	Cplx U[WPE_MAX_SIZE];
	Cplx G[WPE_MAX_SIZE];
	float fVar = 0.0f;
	float fQ = 0.0f;
	float fScale;
	uint32_t nBad;
	uint32_t nFrom;
	uint32_t nTap;
	uint32_t m;
	uint32_t i;

	/* u: from frame t - D backwards; frame t - D - K + 1 is in slot nSlot itself */
	nFrom = (nSlot + nSlots - (pTuning->nDelay % nSlots)) % nSlots;
	i = 0u;
	for (nTap = 0u; nTap < pTuning->nTaps; nTap++)
	{
		for (m = 0u; m < nChannels; m++)
		{
			U[i] = pPast[(nFrom * nChannels) + m];
			i++;
		}
		nFrom = (nFrom == 0u) ? (nSlots - 1u) : (nFrom - 1u);
	}

	/* y = x - G^H u, and its mean power as the variance */
	for (m = 0u; m < nChannels; m++)
	{
		const Cplx *pW = &pFilter[m * nSize];
		float fRe = pX[m].re;
		float fIm = pX[m].im;

		pPast[(nSlot * nChannels) + m] = pX[m];
		for (i = 0u; i < nSize; i++)
		{
			fRe -= (pW[i].re * U[i].re) - (pW[i].im * U[i].im);
			fIm -= (pW[i].re * U[i].im) + (pW[i].im * U[i].re);
		}
		pX[m] = CplxMake(fRe, fIm);
		fVar += (fRe * fRe) + (fIm * fIm);
	}
	fVar /= (float)nChannels;
	fVar = (fVar > pTuning->fFloor) ? fVar : pTuning->fFloor;

	/* recursive least squares with the frame weighted by 1 / var */
	WpeCovTimes(pCov, U, G, nSize);
	for (i = 0u; i < nSize; i++)
	{
		fQ += (U[i].re * G[i].re) + (U[i].im * G[i].im);
	}
	/* q is positive as long as P is; rounding may leave it just below zero in silence */
	fQ = (fQ > 0.0f) ? fQ : 0.0f;
	fScale = 1.0f / ((pTuning->fForget * fVar) + fQ);
	for (m = 0u; m < nChannels; m++)
	{
		Cplx *pW = &pFilter[m * nSize];
		const float fRe = fScale * pX[m].re;
		const float fIm = fScale * pX[m].im;

		/* conj(G) += conj(g) y */
		for (i = 0u; i < nSize; i++)
		{
			pW[i].re += (G[i].re * fRe) + (G[i].im * fIm);
			pW[i].im += (G[i].re * fIm) - (G[i].im * fRe);
		}
	}
	nBad = WpeCovDowndate(pCov, G, nSize, fScale, 1.0f / pTuning->fForget, fLimit);

	/*
	 * Adding fBump e e^H to the correlation is another rank-one step, along
	 * column nTurn of P. The cross-correlation stays, so G shrinks with it.
	 */
	fScale = WpeCovColumn(pCov, nSize, nTurn, G);
	fScale = fBump / (1.0f + (fBump * fScale));
	for (m = 0u; m < nChannels; m++)
	{
		Cplx *pW = &pFilter[m * nSize];
		const float fRe = fScale * pW[nTurn].re;
		const float fIm = fScale * pW[nTurn].im;

		/* conj(G) -= conj(c) conj(G)[nTurn] */
		for (i = 0u; i < nSize; i++)
		{
			pW[i].re -= (G[i].re * fRe) + (G[i].im * fIm);
			pW[i].im -= (G[i].re * fIm) - (G[i].im * fRe);
		}
	}
	nBad |= WpeCovDowndate(pCov, G, nSize, fScale, 1.0f, fLimit);

	if (nBad != 0u)
	{
		WpeBinReset(pTuning, pCov, pFilter);
	}
	return nBad;
}

/* Units of work per frame: each channel's FFT, the bins, each channel's inverse */
static uint32_t WpeUnits(const Wpe *pWpe)
{
	return (2u * pWpe->Tuning.nChannels) + pWpe->nHop + 1u;
}

int32_t WpeInit(Wpe *pWpe, const WpeTuning *pTuning, const RealFft *pFft, const float *pWindow,
                const WpeBand *pBands, uint32_t nBands, float *pIn, float *pOut, float *pSpectra,
                uint32_t nSlack)
{
	uint32_t nHop = pFft->nLen / 2u;
	uint32_t nSize = pTuning->nTaps * pTuning->nChannels;
	uint32_t nBins = 0u;
	uint32_t nBand;
	uint32_t k;

	for (nBand = 0u; nBand < nBands; nBand++)
	{
		nBins += pBands[nBand].nBins;
	}
	if ((nSize == 0u) || (nSize > WPE_MAX_SIZE) || (pTuning->nDelay == 0u) || (nBins != nHop + 1u) ||
	    (nSlack == 0u) || (nSlack >= nHop))
	{
		return -1;
	}

	pWpe->Tuning = *pTuning;
	pWpe->pFft = pFft;
	pWpe->pWindow = pWindow;
	pWpe->pBands = pBands;
	pWpe->nBands = nBands;
	pWpe->pIn = pIn;
	pWpe->pOut = pOut;
	pWpe->pSpectra = pSpectra;
	pWpe->nHop = nHop;
	pWpe->nSlack = nSlack;
	pWpe->nHopIndex = 0u;
	pWpe->nFill = 0u;
	pWpe->nSlot = 0u;
	/* the first frame is worked on after one step of WpeAdvance()'s count, and starts the turns at 0 */
	pWpe->nTurn = nSize - 1u;
	/* no frame is complete yet, so there is no work in the first hop */
	pWpe->nUnit = WpeUnits(pWpe);
	pWpe->nCost = 0u;
	pWpe->nResets = 0u;

	for (nBand = 0u; nBand < nBands; nBand++)
	{
		const WpeBand *pBand = &pBands[nBand];

		for (k = 0u; k < pBand->nBins; k++)
		{
			WpeBinReset(pTuning, &pBand->pCov[k * WPE_COV_FLOATS(nSize)],
			            &pBand->pFilter[k * WPE_FILTER_CPLX(nSize, pTuning->nChannels)]);
		}
		memset(pBand->pPast, 0, pBand->nBins * WPE_PAST_CPLX(pTuning->nDelay, pTuning->nTaps, pTuning->nChannels) *
		                        sizeof(Cplx));
	}
	memset(pIn, 0, pTuning->nChannels * WPE_IN_FLOATS(nHop) * sizeof(float));
	memset(pOut, 0, pTuning->nChannels * WPE_OUT_FLOATS(nHop) * sizeof(float));
	return 0;
}

void WpePut(Wpe *pWpe, uint32_t nChannel, const float *pIn, uint32_t nFrames)
{
	uint32_t nMask = (WPE_IN_HOPS * pWpe->nHop) - 1u;
	uint32_t nAt = (pWpe->nHopIndex * pWpe->nHop) + pWpe->nFill;
	float *pRing = &pWpe->pIn[nChannel * WPE_IN_FLOATS(pWpe->nHop)];
	uint32_t n;

	for (n = 0u; n < nFrames; n++)
	{
		pRing[(nAt + n) & nMask] = (pIn != NULL) ? pIn[n] : 0.0f;
	}
}

void WpeGet(const Wpe *pWpe, uint32_t nChannel, float *pOut, uint32_t nFrames)
{
	uint32_t nMask = (2u * pWpe->nHop) - 1u;
	uint32_t nAt = (pWpe->nHopIndex * pWpe->nHop) + pWpe->nFill;
	const float *pRing = &pWpe->pOut[nChannel * WPE_OUT_FLOATS(pWpe->nHop)];
	uint32_t n;

	for (n = 0u; n < nFrames; n++)
	{
		pOut[n] = pRing[(nAt + n) & nMask];
	}
}

void WpeGetInput(const Wpe *pWpe, uint32_t nChannel, float *pOut, uint32_t nFrames)
{
	uint32_t nMask = (WPE_IN_HOPS * pWpe->nHop) - 1u;
	/* three hops back in a ring of four is one hop ahead */
	uint32_t nAt = ((pWpe->nHopIndex + 1u) * pWpe->nHop) + pWpe->nFill;
	const float *pRing = &pWpe->pIn[nChannel * WPE_IN_FLOATS(pWpe->nHop)];
	uint32_t n;

	for (n = 0u; n < nFrames; n++)
	{
		pOut[n] = pRing[(nAt + n) & nMask];
	}
}

/* Windows and transforms the frame that ended with the previous hop */
static void WpeAnalyse(Wpe *pWpe, uint32_t nChannel)
{
	uint32_t nLen = pWpe->pFft->nLen;
	uint32_t nMask = (WPE_IN_HOPS * pWpe->nHop) - 1u;
	uint32_t nAt = (pWpe->nHopIndex + WPE_IN_HOPS - 2u) * pWpe->nHop;
	const float *pRing = &pWpe->pIn[nChannel * WPE_IN_FLOATS(pWpe->nHop)];
	float *pX = &pWpe->pSpectra[nChannel * FFT_SPECTRUM_FLOATS(nLen)];
	uint32_t n;

	for (n = 0u; n < nLen; n++)
	{
		pX[n] = pWpe->pWindow[n] * pRing[(nAt + n) & nMask];
	}
	RealFftForward(pWpe->pFft, pX);
}

/* Transforms the frame back and overlap-adds it into the hop that goes out next */
static void WpeSynthesise(Wpe *pWpe, uint32_t nChannel)
{
	uint32_t nLen = pWpe->pFft->nLen;
	uint32_t nHop = pWpe->nHop;
	float fScale = 1.0f / (float)nLen;
	float *pY = &pWpe->pSpectra[nChannel * FFT_SPECTRUM_FLOATS(nLen)];
	float *pRing = &pWpe->pOut[nChannel * WPE_OUT_FLOATS(nHop)];
	float *pNext = &pRing[((pWpe->nHopIndex + 1u) % 2u) * nHop];
	float *pOverlap = &pRing[2u * nHop];
	uint32_t n;

	RealFftInverse(pWpe->pFft, pY);
	for (n = 0u; n < nHop; n++)
	{
		pNext[n] = pOverlap[n] + (fScale * pWpe->pWindow[n] * pY[n]);
		pOverlap[n] = fScale * pWpe->pWindow[nHop + n] * pY[nHop + n];
	}
}

static void WpeBin(Wpe *pWpe, uint32_t nBin)
{
	const WpeTuning *pTuning = &pWpe->Tuning;
	const WpeBand *pBand = pWpe->pBands;
	uint32_t nChannels = pTuning->nChannels;
	uint32_t nSize = pTuning->nTaps * nChannels;
	uint32_t nFloats = FFT_SPECTRUM_FLOATS(pWpe->pFft->nLen);
	uint32_t k = nBin;
	Cplx X[WPE_MAX_SIZE];
	uint32_t m;

	while (k >= pBand->nBins)
	{
		k -= pBand->nBins;
		pBand++;
	}
	for (m = 0u; m < nChannels; m++)
	{
		X[m] = ((const Cplx *)&pWpe->pSpectra[m * nFloats])[nBin];
	}
	pWpe->nResets += WpeBinUpdate(pTuning, &pBand->pCov[k * WPE_COV_FLOATS(nSize)],
	                              &pBand->pFilter[k * WPE_FILTER_CPLX(nSize, nChannels)],
	                              &pBand->pPast[k * WPE_PAST_CPLX(pTuning->nDelay, pTuning->nTaps, nChannels)],
	                              pWpe->nSlot, pWpe->nTurn, X);
	for (m = 0u; m < nChannels; m++)
	{
		((Cplx *)&pWpe->pSpectra[m * nFloats])[nBin] = X[m];
	}
}

/*
 * Works on the frame until its share for nFill samples of the hop is done:
 * all of it nSlack samples before the end, because WpeGet() may by then
 * reach into the next hop.
 */
static void WpeWork(Wpe *pWpe)
{
	uint32_t nChannels = pWpe->Tuning.nChannels;
	uint32_t nUnits = WpeUnits(pWpe);
	uint32_t nBins = pWpe->nHop + 1u;
	uint32_t nTotal = (2u * nChannels * WPE_FFT_COST) + nBins;
	uint32_t nSpan = pWpe->nHop - pWpe->nSlack;
	uint32_t nFill = (pWpe->nFill < nSpan) ? pWpe->nFill : nSpan;
	uint32_t nDue = ((nTotal * nFill) + nSpan - 1u) / nSpan;

	while ((pWpe->nUnit < nUnits) && (pWpe->nCost < nDue))
	{
		uint32_t nUnit = pWpe->nUnit;

		if (nUnit < nChannels)
		{
			WpeAnalyse(pWpe, nUnit);
			pWpe->nCost += WPE_FFT_COST;
		}
		else if (nUnit < nChannels + nBins)
		{
			WpeBin(pWpe, nUnit - nChannels);
			pWpe->nCost += 1u;
		}
		else
		{
			WpeSynthesise(pWpe, nUnit - nChannels - nBins);
			pWpe->nCost += WPE_FFT_COST;
		}
		pWpe->nUnit++;
	}
}

void WpeAdvance(Wpe *pWpe, uint32_t nFrames)
{
	while (nFrames > 0u)
	{
		uint32_t nRoom = pWpe->nHop - pWpe->nFill;
		uint32_t nStep = (nFrames < nRoom) ? nFrames : nRoom;

		pWpe->nFill += nStep;
		nFrames -= nStep;
		WpeWork(pWpe);
		if (pWpe->nFill == pWpe->nHop)
		{
			/* the hop just filled completes a frame; its work starts with the next samples */
			pWpe->nFill = 0u;
			pWpe->nHopIndex = (pWpe->nHopIndex + 1u) % WPE_IN_HOPS;
			pWpe->nSlot = (pWpe->nSlot + 1u) % WPE_SLOTS(pWpe->Tuning.nDelay, pWpe->Tuning.nTaps);
			pWpe->nTurn = (pWpe->nTurn + 1u) % (pWpe->Tuning.nTaps * pWpe->Tuning.nChannels);
			pWpe->nUnit = 0u;
			pWpe->nCost = 0u;
		}
	}
}
