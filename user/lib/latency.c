/*
 * EchOS — latency histograms (Project AURORA).
 *
 * See <echos/latency.h>. Pure arithmetic: no clock, no framebuffer, no global
 * state beyond the histogram the caller passes in, so the host test exercises
 * the same code the graphics session links.
 */

#include <echos/latency.h>

uint32_t latency_bucket_of(uint64_t ticks) {
    if (ticks >= LATENCY_BUCKETS - 1) {
        return LATENCY_BUCKETS - 1;
    }
    return (uint32_t)ticks;
}

void latency_reset(struct latency_hist *hist) {
    if (hist == NULL) {
        return;
    }
    for (uint32_t index = 0; index < LATENCY_BUCKETS; index++) {
        hist->buckets[index] = 0;
    }
    hist->samples = 0;
    hist->sum = 0;
    hist->min = 0;
    hist->max = 0;
    hist->have_min = false;
}

void latency_record(struct latency_hist *hist, uint64_t ticks) {
    if (hist == NULL) {
        return;
    }
    hist->buckets[latency_bucket_of(ticks)]++;
    hist->samples++;
    hist->sum += ticks;
    if (!hist->have_min || ticks < hist->min) {
        hist->min = ticks;
        hist->have_min = true;
    }
    if (ticks > hist->max) {
        hist->max = ticks;
    }
}

uint64_t latency_percentile(const struct latency_hist *hist, uint32_t percent) {
    if (hist == NULL || hist->samples == 0) {
        return 0;
    }
    if (percent == 0) {
        percent = 1;
    }
    if (percent > 100) {
        percent = 100;
    }
    /* Ceiling, so p95 of 10 samples is the 10th sample, not the 9th. */
    uint64_t target = (hist->samples * percent + 99) / 100;
    uint64_t seen = 0;
    for (uint32_t index = 0; index < LATENCY_BUCKETS; index++) {
        seen += hist->buckets[index];
        if (seen >= target) {
            return index;
        }
    }
    return LATENCY_BUCKETS - 1;
}

bool latency_bucket_is_overflow(uint64_t bucket) {
    return bucket >= LATENCY_BUCKETS - 1;
}

uint64_t latency_average_tenths(const struct latency_hist *hist) {
    if (hist == NULL || hist->samples == 0) {
        return 0;
    }
    return (hist->sum * 10) / hist->samples;
}
