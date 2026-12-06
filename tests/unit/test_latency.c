/*
 * EchOS — deterministic tests for the latency histograms.
 *
 * These run on the host: the histogram is pure arithmetic, so every case is an
 * exact expected value rather than a screenshot or a timing run. The code
 * under test is user/lib/latency.c, the same file the graphics server links.
 *
 * The point of the wide histogram is checked here too: a sample past the old
 * 15 tick ceiling must land in its own bucket, so a tail percentile reports a
 * real tick count instead of a blanket "15+".
 */

#include <echos/latency.h>

#include <stdio.h>

static int checks;
static int failures;

static void check(int condition, const char *what) {
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s\n", what);
    }
}

static void check_u64(uint64_t got, uint64_t want, const char *what) {
    checks++;
    if (got != want) {
        failures++;
        printf("FAIL %s (got %llu, want %llu)\n", what,
               (unsigned long long)got, (unsigned long long)want);
    }
}

int main(void) {
    struct latency_hist hist;

    /* 1. Bucket mapping is exact in the region the desktop lives in. */
    check_u64(latency_bucket_of(0), 0, "0 ticks is bucket 0");
    check_u64(latency_bucket_of(1), 1, "1 tick is bucket 1");
    check_u64(latency_bucket_of(15), 15, "15 ticks is bucket 15, not a ceiling");
    check_u64(latency_bucket_of(16), 16, "16 ticks is bucket 16");
    check_u64(latency_bucket_of(42), 42, "42 ticks keeps its own bucket");
    check_u64(latency_bucket_of(99), 99, "the last exact bucket is 99");
    check_u64(latency_bucket_of(100), LATENCY_BUCKETS - 1,
              "100 ticks lands in the overflow bucket");
    check_u64(latency_bucket_of(1000000), LATENCY_BUCKETS - 1,
              "a huge sample still fits the overflow bucket");
    check(latency_bucket_is_overflow(LATENCY_BUCKETS - 1),
          "the last bucket is reported as an overflow");
    check(!latency_bucket_is_overflow(LATENCY_BUCKETS - 2),
          "the bucket below it is exact");

    /* 2. An empty histogram reports nothing rather than dividing by zero. */
    latency_reset(&hist);
    check_u64(hist.samples, 0, "reset clears the sample count");
    check_u64(latency_average_tenths(&hist), 0, "no samples average to zero");
    check_u64(latency_percentile(&hist, 95), 0, "no samples has no percentile");

    /* 3. One sample is its own minimum, maximum, mean and every percentile. */
    latency_record(&hist, 7);
    check_u64(hist.samples, 1, "one sample is counted");
    check(hist.have_min, "the first sample sets the minimum");
    check_u64(hist.min, 7, "the minimum is the sample");
    check_u64(hist.max, 7, "the maximum is the sample");
    check_u64(hist.buckets[7], 1, "the sample is in its exact bucket");
    check_u64(latency_average_tenths(&hist), 70, "one sample of 7 averages 7.0");
    check_u64(latency_percentile(&hist, 50), 7, "p50 of one sample is 7");
    check_u64(latency_percentile(&hist, 99), 7, "p99 of one sample is 7");

    /* 4. The mean keeps sub-tick precision in tenths and truncates down. */
    latency_reset(&hist);
    latency_record(&hist, 1);
    latency_record(&hist, 2);
    latency_record(&hist, 2);
    check_u64(hist.samples, 3, "three samples are counted");
    check_u64(hist.sum, 5, "the sum is exact");
    check_u64(latency_average_tenths(&hist), 16, "5/3 ticks is 1.6, not 1.7");
    check_u64(hist.min, 1, "the minimum is the smallest sample");
    check_u64(hist.max, 2, "the maximum is the largest sample");
    check_u64(hist.buckets[1], 1, "the first bucket holds one sample");
    check_u64(hist.buckets[2], 2, "the second bucket holds two samples");

    /* 5. Percentiles use a ceiling rank: p95 of 10 samples is the 10th. */
    latency_reset(&hist);
    for (uint32_t i = 0; i < 10; i++) {
        latency_record(&hist, i);
    }
    /* 50% of ten samples is the 5th, which holds 4 ticks: a percentile is a
     * lower bound on the bucket, so it never rounds the tail downwards. */
    check_u64(latency_percentile(&hist, 50), 4, "p50 of 0..9 is the 5th sample");
    check_u64(latency_percentile(&hist, 95), 9, "p95 of 0..9 is the 10th sample");
    check_u64(latency_percentile(&hist, 100), 9, "p100 of 0..9 is the maximum");

    /* 6. A tail beyond the old 15 tick ceiling keeps its own bucket. */
    latency_reset(&hist);
    for (uint32_t i = 0; i < 90; i++) {
        latency_record(&hist, 0);
    }
    for (uint32_t i = 90; i < 100; i++) {
        latency_record(&hist, 40);
    }
    check_u64(latency_percentile(&hist, 50), 0, "p50 is unaffected by the tail");
    check_u64(latency_percentile(&hist, 90), 0, "p90 is still inside the mass");
    check_u64(latency_percentile(&hist, 95), 40,
              "p95 reports the real 40 tick tail, not a 15+ ceiling");
    check_u64(hist.buckets[40], 10, "the tail is in the 40 tick bucket");
    check_u64(latency_average_tenths(&hist), 40, "90 zeros and 10 forties average 4.0");

    /* 7. Only the overflow bucket is collapsed, and it stays a lower bound. */
    latency_reset(&hist);
    latency_record(&hist, 99);
    latency_record(&hist, 100);
    latency_record(&hist, 250);
    check_u64(hist.buckets[99], 1, "99 ticks is exact");
    check_u64(hist.buckets[LATENCY_BUCKETS - 1], 2,
              "100 and 250 ticks share the overflow bucket");
    check_u64(hist.max, 250, "the maximum stays exact past the overflow");
    check_u64(latency_percentile(&hist, 100), LATENCY_BUCKETS - 1,
              "a percentile in the overflow bucket is a lower bound");
    check_u64(latency_average_tenths(&hist), 1496,
              "the mean uses the exact samples, not the bucket");

    /* 8. Reset forgets everything, including the minimum state. */
    latency_reset(&hist);
    check_u64(hist.samples, 0, "reset clears the count");
    check_u64(hist.sum, 0, "reset clears the sum");
    check(!hist.have_min, "reset clears the minimum flag");
    check_u64(hist.max, 0, "reset clears the maximum");
    check_u64(hist.buckets[0], 0, "reset clears every bucket");

    printf("%d latency checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
