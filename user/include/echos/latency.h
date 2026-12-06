/*
 * EchOS — latency histograms (Project AURORA).
 *
 * The graphics server measures two waits per input event, both in whole PIT
 * ticks:
 *
 *   queue wait       arrival at the kernel's PS/2 driver -> input_poll() return
 *   latency to paint receipt in the graphics server      -> first frame painted
 *
 * Both are recorded here rather than in gfxserver.c so the arithmetic — which
 * bucket a sample falls in, what a percentile rounds to, how the mean is
 * printed — is one piece of code that can be tested on the host, not a copy
 * of it.
 *
 * The histogram keeps a separate bucket per tick from 0 to 99 and one overflow
 * bucket for 100 or more. That is deliberate: an earlier version stopped at 15
 * ticks, so every percentile in the tail printed as "15+" and said nothing
 * about how much worse the tail actually was. Bucket 100 still prints as
 * "100+" and is still only a lower bound — never a claim of exactness.
 */
#ifndef ECHOS_USER_LATENCY_H
#define ECHOS_USER_LATENCY_H

#include <echos/types.h>

/* 0..99 ticks are exact buckets; index 100 means "100 ticks or more". */
#define LATENCY_BUCKETS 101

/* The bucket a sample of `ticks` whole ticks belongs in. */
uint32_t latency_bucket_of(uint64_t ticks);

struct latency_hist {
    uint64_t buckets[LATENCY_BUCKETS];
    uint64_t samples;
    uint64_t sum;
    uint64_t min;
    uint64_t max;
    bool have_min;
};

/* Forget every sample. */
void latency_reset(struct latency_hist *hist);

/* Record one sample, in whole ticks. `ticks` is copied unmodified, so max and
 * the mean stay exact even when the distribution itself is bucketed. */
void latency_record(struct latency_hist *hist, uint64_t ticks);

/*
 * The smallest tick count whose cumulative bucket count reaches `percent`
 * (1..100) of the samples. The result is a bucket index: values below
 * LATENCY_BUCKETS - 1 are exact, and LATENCY_BUCKETS - 1 is a lower bound the
 * caller must print with a "+". Returns 0 when there are no samples.
 */
uint64_t latency_percentile(const struct latency_hist *hist, uint32_t percent);

/* True when `bucket` is the overflow bucket, i.e. the value is a lower bound. */
bool latency_bucket_is_overflow(uint64_t bucket);

/* Mean in tenths of a tick (so 8.7 ticks is 87), rounded down. */
uint64_t latency_average_tenths(const struct latency_hist *hist);

#endif
