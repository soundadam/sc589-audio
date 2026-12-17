/*!
 * @file      experiment.h
 * @brief     Which experiment the firmware runs after reset.
 *
 *            AUDIO_PROCESS_DEFAULT is the number n of the chain (chain.h)
 *            AudioProcessInit() sets up and of the report FilterReport()
 *            prints. host/build/remote_build.sh rewrites that line in the
 *            build snapshot when `make board EXPERIMENT=E<nn>` asks for
 *            another experiment; the committed value is the newest one.
 *
 *            On the SHARC only that experiment's chain and report are
 *            compiled, so that its internal memory need not hold all the
 *            chains' buffers at once. On the host all of them are, and
 *            AudioProcessSelect() switches between them.
 */

#ifndef __EXPERIMENT_H__
#define __EXPERIMENT_H__

#define AUDIO_PROCESS_DEFAULT (6u)

#if defined(__ADSPSHARC__)
#define EXPERIMENT_BUILT(n)     ((n) == AUDIO_PROCESS_DEFAULT)
#else
#define EXPERIMENT_BUILT(n)     (1)
#endif

#endif /* __EXPERIMENT_H__ */
