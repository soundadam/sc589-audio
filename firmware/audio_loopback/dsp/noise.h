/*!
 * @file      noise.h
 * @brief     Reproducible white noise, the same samples on the board and the host.
 *
 *            Marsaglia's 32-bit xorshift; each step's state, read as a
 *            signed fraction, is one sample uniform in [-1, 1). Pure C99,
 *            no CCES or board dependency.
 */

#ifndef __NOISE_H__
#define __NOISE_H__

#include <stdint.h>

/* Any non-zero start state will do */
#define NOISE_SEED      (2463534242u)

/*
 * Advances the state, which must not be zero, and returns the next sample.
 */
static inline float NoiseNext(uint32_t *pState)
{
	uint32_t n = *pState;

	n ^= n << 13;
	n ^= n >> 17;
	n ^= n << 5;
	*pState = n;
	return (float)(int32_t)n * (1.0f / 2147483648.0f);
}

#endif /* __NOISE_H__ */
