/*!
 * @file      report.h
 * @brief     The experiments' board reports behind FilterReport(), and the
 *            timing helpers they share.
 *
 *            Each report_e<nn>.c defines one function, compiled only into
 *            that experiment's firmware (dsp/experiment.h). Not for use
 *            outside platform/.
 */

#ifndef __REPORT_H__
#define __REPORT_H__

#include <stdint.h>
#include <stdio.h>

/* Timed runs per stage; the fastest one counts, the first warms the cache */
#define REPORT_RUNS         (8u)

void ReportE04(void);
void ReportE05(void);
void ReportE06(void);

/* Starts E05's report of the running chain; call after the last printf() */
void LiveE05(void);

/* Keeps the smaller of nCycles and *pBest; start *pBest at ~0ull */
static inline void ReportKeep(unsigned long long nCycles, unsigned long long *pBest)
{
	*pBest = (nCycles < *pBest) ? nCycles : *pBest;
}

/* Prints one cycles line (filter_report.h) */
static inline void ReportCycles(const char *pName, uint32_t nFrames, unsigned long long nCycles)
{
	printf("cycles,%s,%u,%lu\n", pName, (unsigned)nFrames, (unsigned long)nCycles);
}

#endif /* __REPORT_H__ */
