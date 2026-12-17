/*!
 * @file      filter_report.c
 * @brief     Prints the measurements of the experiment this firmware was built for.
 */

#include <sys/platform.h>
#include <services/pwr/adi_pwr.h>
#include <stdint.h>
#include <stdio.h>
#include "dsp/audio_process.h"
#include "dsp/experiment.h"
#include "platform/filter_report.h"
#include "platform/report.h"

void FilterReport(void)
{
	uint32_t nCclk = 0u;

	if (adi_pwr_GetCoreFreq(0u, &nCclk) == ADI_PWR_SUCCESS)
	{
		printf("clock,cclk,%lu\n", (unsigned long)nCclk);
	}

#if AUDIO_PROCESS_DEFAULT == 4u
	ReportE04();
#elif AUDIO_PROCESS_DEFAULT == 5u
	ReportE05();
#elif AUDIO_PROCESS_DEFAULT == 6u
	ReportE06();
#endif

	/* the reports run the chain, so start the audio from cleared state */
	AudioProcessInit();

	/* the report goes on while the audio runs, from the first block on */
#if AUDIO_PROCESS_DEFAULT == 5u
	LiveE05();
#endif
}
