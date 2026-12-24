/*
 * PCG Random Number Generation for C.
 *
 * Copyright 2014 Melissa O'Neill <oneill@pcg-random.org>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * For additional information about the PCG random number generation scheme,
 * including its license and other licensing options, visit
 *
 *     http://www.pcg-random.org
 */

#include "pcg_basic.h"

#define PCG_DEFAULT_MULTIPLIER_64 6364136223846793005ULL

void pcg32_srandom_r(pcg32_random_t* rng, uint64_t initstate, uint64_t initseq)
{
    rng->state = 0U;
    rng->inc = (initseq << 1u) | 1u;
    pcg32_random_r(rng);
    rng->state += initstate;
    pcg32_random_r(rng);
}

uint32_t pcg32_random_r(pcg32_random_t* rng)
{
    uint64_t oldstate = rng->state;
    rng->state = oldstate * PCG_DEFAULT_MULTIPLIER_64 + rng->inc;
    uint32_t xorshifted = (uint32_t)(((oldstate >> 18u) ^ oldstate) >> 27u);
    uint32_t rot = (uint32_t)(oldstate >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((0u - rot) & 31u));
}

uint32_t pcg32_boundedrand_r(pcg32_random_t* rng, uint32_t bound)
{
    /* To avoid bias, we need to make the range of the RNG a multiple of
     * bound, which we do by dropping output less than a threshold.
     * A naive scheme to calculate the threshold would be to do
     *
     *     uint32_t threshold = 0x100000000ull % bound;
     *
     * but 64-bit div/mod is slower than 32-bit div/mod (especially on
     * 32-bit platforms).  In essence, we do
     *
     *     uint32_t threshold = (0x100000000ull-bound) % bound;
     *
     * because this version will calculate the same modulus, but the LHS
     * value is less than 2^32.
     */
    uint32_t threshold = (0u - bound) % bound;

    /* Uniformity guarantees that this loop will terminate.  In practice, it
     * should usually terminate quickly; on average (assuming all bounds are
     * equally likely), 82.25% of the time, we can expect it to require just
     * one iteration.  In the worst case (bound == 2^31 + 1), the loop
     * executes 2 times on average.
     */
    for (;;) {
        uint32_t r = pcg32_random_r(rng);
        if (r >= threshold)
            return r % bound;
    }
}

void pcg32_advance_r(pcg32_random_t* rng, uint64_t delta)
{
    uint64_t cur_mult = PCG_DEFAULT_MULTIPLIER_64;
    uint64_t cur_plus = rng->inc;
    uint64_t acc_mult = 1u;
    uint64_t acc_plus = 0u;
    while (delta > 0u) {
        if (delta & 1u) {
            acc_mult *= cur_mult;
            acc_plus = acc_plus * cur_mult + cur_plus;
        }
        cur_plus = (cur_mult + 1u) * cur_plus;
        cur_mult *= cur_mult;
        delta /= 2u;
    }
    rng->state = acc_mult * rng->state + acc_plus;
}
