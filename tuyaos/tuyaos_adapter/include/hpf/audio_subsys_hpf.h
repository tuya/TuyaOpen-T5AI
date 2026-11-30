/* audio_subsys_hpf.h -- first-order high-pass (DC blocker) module interface
 *
 * Difference implementation of a time-domain first-order RC high-pass,
 * mathematically equivalent to the hand-copied versions in the three T5
 * board-side dmic front-end drivers
 * (tuya_app_dmic_record.c __rec_hpf1 / tuya_app_vk_test.c vk_hpf1 /
 *  tuya_app_doa_test.c __doa_hpf1):
 *   rc = 1/(2*pi*fc),  dt = 1/fs,  alpha = rc/(rc+dt)
 *   y[n] = alpha * (y[n-1] + x[n] - x[n-1])   per sample
 *
 * Value-type state (embedded in the caller's instance, no heap allocation),
 * int16 in/out with saturation to int16; one independent state per channel.
 * An uninitialized state passes through (returns the input sample); fc < 1
 * is initialized as 1 Hz.
 *
 * The aecns pipeline attaches it ahead of BF on each mic channel via
 * config.hpf_enable (ref does not pass through, matching the board-side
 * copy); app-side front ends (record/DOA) may also call it directly.
 *
 * Concurrency: the state is owned by the caller and driven sample by sample
 * from a single thread.
 */

#ifndef AUDIO_SUBSYS_HPF_H
#define AUDIO_SUBSYS_HPF_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_subsys_hpf {
    float alpha;   /* rc/(rc+dt) */
    float prev_x;  /* x[n-1] */
    float prev_y;  /* y[n-1] (unsaturated) */
    int   inited;  /* 0: pass-through */
} audio_subsys_hpf_t;

/* Initialize the first-order high-pass state; fs is the sample rate in Hz,
 * fc the cutoff frequency in Hz (fc<1 is treated as 1).
 * No initialization (stays pass-through) when st == NULL or fs <= 0. */
void audio_subsys_hpf_init(audio_subsys_hpf_t *st, float fs, float fc);

/* Per-sample filter: returns the filtered output; passes x through when
 * st == NULL or the state is not initialized. */
int16_t audio_subsys_hpf_process(audio_subsys_hpf_t *st, int16_t x);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_HPF_H */
