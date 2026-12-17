/*!
 * @file      fdaf.c
 * @brief     Frequency-domain adaptive filter (FDAF), plain or partitioned.
 */

#include <string.h>
#include "fdaf.h"
#include "speed.h"

void FdafInit(Fdaf *pFdaf, const RealFft *pFft, float *pState, uint32_t nParts, FdafMode eMode, float fStep)
{
	uint32_t nLen = pFft->nLen;
	uint32_t nHop = nLen / 2u;
	uint32_t nFloats = FFT_SPECTRUM_FLOATS(nLen);

	memset(pState, 0, FDAF_STATE_FLOATS(nLen, nParts) * sizeof(float));
	pFdaf->pFft = pFft;
	pFdaf->pWeights = pState;
	pFdaf->pFdl = &pFdaf->pWeights[nParts * nFloats];
	pFdaf->pError = &pFdaf->pFdl[nParts * nFloats];
	pFdaf->pWork = &pFdaf->pError[nFloats];
	pFdaf->pTaps = &pFdaf->pWork[nFloats];
	pFdaf->pFrame = &pFdaf->pTaps[nParts * nHop];
	pFdaf->pDesired = &pFdaf->pFrame[nLen];
	pFdaf->pOutY = &pFdaf->pDesired[nHop];
	pFdaf->pOutE = &pFdaf->pOutY[nHop];
	pFdaf->pPower = &pFdaf->pOutE[nHop];
	pFdaf->fStep = fStep;
	pFdaf->nHop = nHop;
	pFdaf->nParts = nParts;
	pFdaf->nNewest = 0u;
	pFdaf->nFill = 0u;
	/* no frame yet, so no partition is waiting for an update */
	pFdaf->nUpdated = nParts;
	pFdaf->eMode = eMode;
}

/*
 * Corrects the weights of one partition with the last frame's error:
 * G = conj(X_{m-p}) E, constrained to the partition's B taps.
 */
static void FdafUpdate(Fdaf *pFdaf, uint32_t nPart)
{
	const RealFft *pFft = pFdaf->pFft;
	uint32_t nHop = pFdaf->nHop;
	uint32_t nFloats = FFT_SPECTRUM_FLOATS(pFft->nLen);
	float fScale = 1.0f / (float)pFft->nLen;
	uint32_t nSlot = (pFdaf->nNewest >= nPart) ? (pFdaf->nNewest - nPart)
	                                           : (pFdaf->nNewest + pFdaf->nParts - nPart);
	const float *pX = &pFdaf->pFdl[nSlot * nFloats];
	const float *pE = pFdaf->pError;
	float *pW = &pFdaf->pWeights[nPart * nFloats];
	float *pG = pFdaf->pWork;
	uint32_t k;
	uint32_t n;

	for (k = 0u; k < nFloats; k += 2u)
	{
		pG[k] = (pX[k] * pE[k]) + (pX[k + 1u] * pE[k + 1u]);
		pG[k + 1u] = (pX[k] * pE[k + 1u]) - (pX[k + 1u] * pE[k]);
	}

	if (pFdaf->eMode == FDAF_UNCONSTRAINED)
	{
		for (k = 0u; k < nFloats; k++)
		{
			pW[k] += pG[k] * fScale;
		}
		return;
	}

	/* lags 0 .. B-1 belong to the taps; the rest wrapped around and go */
	RealFftInverse(pFft, pG);
	memset(&pG[nHop], 0, (nFloats - nHop) * sizeof(float));

	if (pFdaf->eMode == FDAF_TIME)
	{
		float *pTaps = &pFdaf->pTaps[nPart * nHop];

		for (n = 0u; n < nHop; n++)
		{
			pTaps[n] += pG[n] * fScale;
			pG[n] = pTaps[n] * fScale;
		}
		RealFftForward(pFft, pG);
		memcpy(pW, pG, nFloats * sizeof(float));
	}
	else
	{
		/* 1 / N for the inverse, and 1 / N the weights carry */
		for (n = 0u; n < nHop; n++)
		{
			pG[n] *= fScale * fScale;
		}
		RealFftForward(pFft, pG);
		for (k = 0u; k < nFloats; k++)
		{
			pW[k] += pG[k];
		}
	}
}

/* Updates the partitions before nParts that still wait for it */
static void FdafUpdateTo(Fdaf *pFdaf, uint32_t nParts)
{
	while (pFdaf->nUpdated < nParts)
	{
		FdafUpdate(pFdaf, pFdaf->nUpdated);
		pFdaf->nUpdated++;
	}
}

/*
 * Follows |X|^2 and scales E by the step over P S. S jumps up with a louder
 * frame at once and only falls gradually, so the first frames after a pause
 * are not divided by the pause's power.
 */
static void FdafNormalise(Fdaf *pFdaf, const float *pX)
{
	uint32_t nBins = pFdaf->nHop + 1u;
	float *pS = pFdaf->pPower;
	float *pE = pFdaf->pError;
	float fSum = 0.0f;
	float fAdd;
	uint32_t k;

	for (k = 0u; k < nBins; k++)
	{
		float fNow = (pX[2u * k] * pX[2u * k]) + (pX[(2u * k) + 1u] * pX[(2u * k) + 1u]);
		float fSmooth = (FDAF_POWER_KEEP * pS[k]) + ((1.0f - FDAF_POWER_KEEP) * fNow);

		pS[k] = (fNow > fSmooth) ? fNow : fSmooth;
		fSum += pS[k];
	}

	fAdd = (FDAF_POWER_SHARE * (fSum / (float)nBins)) + (FDAF_POWER_FLOOR * (float)pFdaf->pFft->nLen);
	for (k = 0u; k < nBins; k++)
	{
		float fGain = pFdaf->fStep / ((float)pFdaf->nParts * (pS[k] + fAdd));

		pE[2u * k] *= fGain;
		pE[(2u * k) + 1u] *= fGain;
	}
}

/*
 * One hop: filters the frame by overlap-save, takes the error of its B valid
 * samples and transforms it for the updates that follow.
 */
static void FdafFrame(Fdaf *pFdaf)
{
	const RealFft *pFft = pFdaf->pFft;
	uint32_t nHop = pFdaf->nHop;
	uint32_t nParts = pFdaf->nParts;
	uint32_t nFloats = FFT_SPECTRUM_FLOATS(pFft->nLen);
	float *pY = pFdaf->pWork;
	float *pNew;
	uint32_t nPart;
	uint32_t nSlot;
	uint32_t k;
	uint32_t n;

	/* the newest frame spectrum replaces the oldest in the delay line */
	nSlot = (pFdaf->nNewest + 1u == nParts) ? 0u : (pFdaf->nNewest + 1u);
	pFdaf->nNewest = nSlot;
	pNew = &pFdaf->pFdl[nSlot * nFloats];
	memcpy(pNew, pFdaf->pFrame, pFft->nLen * sizeof(float));
	RealFftForward(pFft, pNew);

	memset(pY, 0, nFloats * sizeof(float));
	for (nPart = 0u; nPart < nParts; nPart++)
	{
		const float *pW = &pFdaf->pWeights[nPart * nFloats];
		const float *pX = &pFdaf->pFdl[nSlot * nFloats];

		for (k = 0u; k < nFloats; k += 2u)
		{
			pY[k] += (pW[k] * pX[k]) - (pW[k + 1u] * pX[k + 1u]);
			pY[k + 1u] += (pW[k] * pX[k + 1u]) + (pW[k + 1u] * pX[k]);
		}
		nSlot = (nSlot == 0u) ? (nParts - 1u) : (nSlot - 1u);
	}
	RealFftInverse(pFft, pY);

	/* only the last B outputs are a linear convolution, so only they have an error */
	memset(pFdaf->pError, 0, nFloats * sizeof(float));
	for (n = 0u; n < nHop; n++)
	{
		float fY = pY[nHop + n];
		float fE = pFdaf->pDesired[n] - fY;

		pFdaf->pOutY[n] = fY;
		pFdaf->pOutE[n] = fE;
		pFdaf->pError[nHop + n] = fE;
	}
	RealFftForward(pFft, pFdaf->pError);
	FdafNormalise(pFdaf, pNew);
	pFdaf->nUpdated = 0u;

	/* the new half of this frame is the old half of the next */
	memcpy(pFdaf->pFrame, &pFdaf->pFrame[nHop], nHop * sizeof(float));
}

void FdafProcess(Fdaf *pFdaf, const float *pX, const float *pD, float *pY, float *pE, uint32_t nFrames)
{
	uint32_t nHop = pFdaf->nHop;
	uint32_t nDone = 0u;

	while (nDone < nFrames)
	{
		uint32_t nFill = pFdaf->nFill;
		uint32_t nRun = nHop - nFill;
		uint32_t n;

		if (nRun > (nFrames - nDone))
		{
			nRun = nFrames - nDone;
		}
		for (n = 0u; n < nRun; n++)
		{
			/* read each input before its output overwrites it */
			float fX = pX[nDone + n];
			float fD = pD[nDone + n];

			pFdaf->pFrame[nHop + nFill + n] = fX;
			pFdaf->pDesired[nFill + n] = fD;
			pY[nDone + n] = pFdaf->pOutY[nFill + n];
			pE[nDone + n] = pFdaf->pOutE[nFill + n];
		}
		nDone += nRun;
		nFill += nRun;

		/* partition p is due (p + 1) / (P + 1) of the way through the hop */
		FdafUpdateTo(pFdaf, ((nFill * (pFdaf->nParts + 1u)) / nHop < pFdaf->nParts)
		                    ? ((nFill * (pFdaf->nParts + 1u)) / nHop) : pFdaf->nParts);
		if (nFill == nHop)
		{
			FdafFrame(pFdaf);
			nFill = 0u;
		}
		pFdaf->nFill = nFill;
	}
}

void FdafTaps(Fdaf *pFdaf, float *pTaps)
{
	uint32_t nHop = pFdaf->nHop;
	uint32_t nFloats = FFT_SPECTRUM_FLOATS(pFdaf->pFft->nLen);
	uint32_t nPart;

	FdafUpdateTo(pFdaf, pFdaf->nParts);
	for (nPart = 0u; nPart < pFdaf->nParts; nPart++)
	{
		/* the weights carry the 1 / N, so the unscaled inverse is the taps */
		memcpy(pFdaf->pWork, &pFdaf->pWeights[nPart * nFloats], nFloats * sizeof(float));
		RealFftInverse(pFdaf->pFft, pFdaf->pWork);
		memcpy(&pTaps[nPart * nHop], pFdaf->pWork, nHop * sizeof(float));
	}
}
