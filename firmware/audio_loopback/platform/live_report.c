/*!
 * @file      live_report.c
 * @brief     Console output while the audio runs.
 */

#include <sys/platform.h>
#include <stddef.h>
#include <stdint.h>
#include "dsp/audio_process.h"
#include "platform/live_report.h"

static int (*pNextLine)(char *pLine) = NULL;
static char Line[LIVE_LINE_CHARS];
static uint32_t nLength = 0u;
static uint32_t nSent = 0u;

/*
 * The transmit register empties into the shift register, so when both are
 * free two characters go at once.
 */
static void LiveReportPoll(void)
{
	if (nSent == nLength)
	{
		int nChars = pNextLine(Line);

		if (nChars <= 0)
		{
			return;
		}
		Line[nChars] = '\r';
		Line[nChars + 1] = '\n';
		nLength = (uint32_t)nChars + 2u;
		nSent = 0u;
	}
	while ((nSent < nLength) && ((*pREG_UART0_STAT & BITM_UART_STAT_THRE) != 0u))
	{
		*pREG_UART0_THR = (uint32_t)(unsigned char)Line[nSent];
		nSent++;
	}
}

void LiveReportStart(int (*pNext)(char *pLine))
{
	pNextLine = pNext;
	nLength = 0u;
	nSent = 0u;
	AudioProcessSetHook((pNext != NULL) ? LiveReportPoll : NULL);
}
