/* audio_subsys_agc.h -- WebRTC AGC2 fixed digital gain + limiter module interface
 *
 * Internal chain: GainApplier (fixed gain with intra-frame ramp) -> Limiter
 *           (interpolated gain curve limiting, saturation is suppressed).
 *           A subset of WebRTC agc2 fixed gain from commit 24d4c4c633,
 *           ported to pure C99 (src/agc/agc2_lite/,
 *           bit-exact with the C++ version, see THIRD_PARTY_NOTICES.md).
 *
 * Audio contract: mono, S16LE native endian, 10 ms frames (fs/100 samples,
 *           16k = 160), framelen*2 bytes in/out per frame. fs must be a
 *           multiple of 2000 and <= 48000. gain_db is the fixed digital gain
 *           [0,50); 0 = limiting only, no amplification.
 *
 * Concurrency: create/process/ioctl/destroy on a single instance are
 *           serialized by the caller; the module keeps no global state and
 *           multiple instances may coexist.
 */

#ifndef AUDIO_SUBSYS_AGC_H
#define AUDIO_SUBSYS_AGC_H

#include <stdint.h>
#include "common/audio_subsys_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Configuration
 * ------------------------------------------------------------------------- */

typedef struct audio_subsys_agc_config {
    int   framelen;   /* frame length in samples, must be fs/100 (10 ms) */
    int   fs;         /* sample rate, multiple of 2000 and <= 48000, default 16000 */
    float gain_db;    /* fixed digital gain in dB, [0,50), default 0 (limiting only) */
} audio_subsys_agc_config_t;

/* ---------------------------------------------------------------------------
 * ioctl commands (arg type; unsupported commands return -1)
 * ------------------------------------------------------------------------- */

/* arg = audio_subsys_agc_info_t * (copy out, read-only) */
#define AUDIO_SUBSYS_AGC_GET_INFO     0x4400
/* arg = audio_subsys_agc_stats_t * (copy out, read-only, not cleared; invalid after destroy) */
#define AUDIO_SUBSYS_AGC_GET_STATS    0x4401
/* arg = float * (new gain in dB, [0,50); changing it makes the limiter re-adapt) */
#define AUDIO_SUBSYS_AGC_SET_GAIN_DB  0x4410
/* arg = float * (copy out, read-only, current gain in dB) */
#define AUDIO_SUBSYS_AGC_GET_GAIN_DB  0x4411

typedef struct audio_subsys_agc_info {
    int framelen;
    int samplerate;
    int input_bytes;     /* input bytes per frame = framelen*2 */
    int output_bytes;    /* output bytes per frame = framelen*2 */
    int latency_samples; /* inherent full-chain latency in samples; -1 if uncharacterized */
    int multi_instance;  /* 1: multiple instances supported */
} audio_subsys_agc_info_t;

typedef struct audio_subsys_agc_stats {
    uint32_t frames;         /* number of successfully processed frames */
    uint64_t process_us;     /* cumulative process() time */
    uint32_t process_max_us; /* worst single-frame process() time */
    float last_level;        /* peak of the last processed frame (FloatS16 scale) */
} audio_subsys_agc_stats_t;

/* ---------------------------------------------------------------------------
 * Module entry points
 * ------------------------------------------------------------------------- */

void audio_subsys_agc_config_default(audio_subsys_agc_config_t *cfg);
void audio_subsys_agc_instance(audio_subsys_module_t *module);

/* The functions below are the table members themselves and may also be called directly. */
int audio_subsys_agc_create(void **self, void *cfg);
int audio_subsys_agc_destroy(void *self);
int audio_subsys_agc_set_callback(void *self, audio_subsys_callback_t cb, void *userdata); /* stub: always -1 */
int audio_subsys_agc_ioctl(void *self, int cmd, void *arg);
int audio_subsys_agc_process(void *self, const void *in, int inlen, void *out, int outlen);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_AGC_H */
