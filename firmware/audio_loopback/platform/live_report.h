/*!
 * @file      live_report.h
 * @brief     Console output while the audio runs.
 *
 *            printf() waits for the UART and would make the play-back loop
 *            miss buffers. Here a line waits in a buffer instead, and each
 *            AudioProcess() call hands the UART as many characters as it
 *            takes without waiting, one or two.
 */

#ifndef __LIVE_REPORT_H__
#define __LIVE_REPORT_H__

/* Longest line, with its line end */
#define LIVE_LINE_CHARS     (64u)

/*
 * Starts calling pNext for lines: whenever the previous line has gone out, at
 * most once per AudioProcess() call. pNext writes a line without its line end
 * into pLine, LIVE_LINE_CHARS - 2 characters at most, and returns its length,
 * or 0 when it has nothing to say yet. NULL stops.
 *
 * Nothing may printf() from the first block on, as both write to UART0.
 */
void LiveReportStart(int (*pNext)(char *pLine));

#endif /* __LIVE_REPORT_H__ */
