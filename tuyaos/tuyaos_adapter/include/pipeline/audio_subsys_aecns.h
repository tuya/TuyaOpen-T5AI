/* audio_subsys_aecns.h -- BF + delay alignment + FDAF AEC + NS pipeline module interface
 * Internal chain: [pre HPF (hpf_enable, mic channels only)] -> [DAS BF] -> delay alignment
 *           (ref_delay may be negative, BF inherent delay folded in automatically)
 *           -> FDAF AEC -> (linear dump) -> speex NS -> (callback)
 *
 * Audio contract (the baseline flow validated on T5 board tuya_app_aec_test.c,
 * 1584us/frame):
 *   sample rate 16000 Hz, frame length 128 samples per channel (8 ms),
 *   S16LE native endian.
 *   Input interleave order (per sample instant): mic[0]..mic[M-1] ref[0]..ref[R-1]
 *   hpf_enable=1: each mic channel first passes a first-order high-pass (60Hz
 *   DC blocker, mathematically the same as the board-side hand-copied dmic
 *   front end) before BF; ref does not. HPF runs in the channel-split stage
 *   and counts toward process_us, not toward stage_us stage timing.
 *   bf_enable=1: all mic channels are combined by DAS beamforming into a
 *   single channel into AEC;
 *   bf_enable=0: only mic[0] goes straight into AEC. The reference is always ref[0].
 *   Output: mono int16_t, 256 bytes per frame.
 * NS only exposes the suppression floor (config.ns_level, default -3 dB, the
 * speex default); all other parameters stay at speex defaults.
 *
 * Concurrency: create/process/ioctl/destroy on a single instance are
 * serialized by the caller; the module keeps no global state and multiple
 * instances may coexist (subject to heap headroom).
 */

#ifndef AUDIO_SUBSYS_AECNS_H
#define AUDIO_SUBSYS_AECNS_H

#include <stdint.h>
#include "common/audio_subsys_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Configuration
 * ------------------------------------------------------------------------- */

typedef struct audio_subsys_aecns_config {
    int   framelen;             /* frame length, must be 128 */
    int   fs;                   /* sample rate, must be 16000 */
    int   mic_num;              /* number of input mic channels, 1..4 */
    int   ref_num;              /* number of input reference channels >= 1, internally ref[0] */
    int   hpf_enable;           /* 1: first-order high-pass DC blocker on each mic (not ref), default 0 */
    float hpf_cutoff_hz;        /* high-pass cutoff in Hz, default 60, <=0 treated as 60 */
    int   bf_enable;            /* 1: all mics combined by DAS BF (needs 2..4 channels) */
    float bf_azimuth_deg;       /* BF azimuth in degrees, default 90 (endfire) */
    float bf_mic_spacing_m;     /* BF array spacing in meters, > 0, default 0.03 */
    int   filterlen;            /* AEC echo tail length in samples, default 256 (rounded inside the core) */
    float mu;                   /* AEC step size (0,1], default 0.1; MDF clamps to 0.01..0.40 */
    int   ref_delay;            /* reference path delay tau in samples, may be negative, default -20 */
    int   residual_suppression; /* residual suppression 0..1000, default 200 */
    int   ns_level;             /* NS suppression floor in dB, -100..0, default -3 */
} audio_subsys_aecns_config_t;

/* ---------------------------------------------------------------------------
 * ioctl commands (arg type; unsupported commands return -1)
 * ------------------------------------------------------------------------- */

/* arg = audio_subsys_aecns_info_t * (copy out, read-only) */
#define AUDIO_SUBSYS_AECNS_GET_INFO          0x4100
/* arg = audio_subsys_aecns_stats_t * (copy out, read-only, not cleared; invalid after destroy) */
#define AUDIO_SUBSYS_AECNS_GET_STATS         0x4101
/* arg = audio_subsys_aecns_dump_t * (copy-register; NULL callback unregisters; off by default) */
#define AUDIO_SUBSYS_AECNS_SET_BF_DUMP       0x4110
/* arg = audio_subsys_aecns_dump_t * (same as above; dump point is after AEC, before NS) */
#define AUDIO_SUBSYS_AECNS_SET_LINEAR_DUMP   0x4111
/* arg = audio_subsys_aecns_direction_t * (steer BF at run time, bf_enable=1 only) */
#define AUDIO_SUBSYS_AECNS_SET_BF_DIRECTION  0x4112
/* arg = audio_subsys_aecns_direction_t * (copy out, read-only, current direction, bf_enable=1 only) */
#define AUDIO_SUBSYS_AECNS_GET_BF_DIRECTION  0x4113
/* arg = audio_subsys_aecns_config_t * (copy out, read-only, currently effective configuration) */
#define AUDIO_SUBSYS_AECNS_GET_CONFIG        0x4120
/* arg = float * (AEC step size, (0,1]; the core clamps per engine, trust GET readback) */
#define AUDIO_SUBSYS_AECNS_SET_AEC_MU        0x4121
/* arg = float * (copy out, read-only, current AEC step size) */
#define AUDIO_SUBSYS_AECNS_GET_AEC_MU        0x4122
/* arg = int * (residual suppression 0..1000, 0.01 units) */
#define AUDIO_SUBSYS_AECNS_SET_RESIDUAL_SUPPRESSION 0x4123
/* arg = int * (copy out, read-only, residual suppression) */
#define AUDIO_SUBSYS_AECNS_GET_RESIDUAL_SUPPRESSION 0x4124
/* arg = int * (NS suppression floor in dB, -100..0, internally -abs; 0 = no suppression) */
#define AUDIO_SUBSYS_AECNS_SET_NS_LEVEL      0x4125
/* arg = int * (copy out, read-only, NS suppression floor, negative) */
#define AUDIO_SUBSYS_AECNS_GET_NS_LEVEL      0x4126
/* arg = float * (pre HPF cutoff in Hz, 1..500; when hpf_enable=0 it is only
 *                recorded without changing the chain, for a later rebuild) */
#define AUDIO_SUBSYS_AECNS_SET_HPF_CUTOFF    0x4127
/* arg = float * (copy out, read-only, HPF cutoff in Hz) */
#define AUDIO_SUBSYS_AECNS_GET_HPF_CUTOFF    0x4128

typedef struct audio_subsys_aecns_info {
    int framelen;
    int samplerate;
    int input_bytes;     /* input bytes per frame = 128*(mic_num+ref_num)*2 */
    int output_bytes;    /* output bytes per frame = 256 */
    int latency_samples; /* inherent full-chain latency in samples; -1 if uncharacterized */
    int multi_instance;  /* 1: multiple instances supported */
} audio_subsys_aecns_info_t;

typedef struct audio_subsys_aecns_stats {
    uint32_t frames;          /* number of successfully processed frames */
    uint64_t stage_us[3];     /* cumulative stage time us: 0=BF 1=AEC 2=NS */
    uint32_t stage_max_us[3]; /* worst single-frame stage time us */
    uint64_t process_us;      /* cumulative process() time (incl. channel split / delay line) */
    uint32_t process_max_us;
} audio_subsys_aecns_stats_t;

/* dump callback: pcm borrows a read-only mono int16 frame (128 samples = 256
 * bytes); consume it before returning (copy or write out). Must not re-enter,
 * destroy or reconfigure the module; a non-zero return makes process() abort
 * with -1 (NS and output for that frame do not happen, algorithm state has
 * advanced, so stop the stream and recreate the instance). */
typedef int (*audio_subsys_aecns_dump_callback_t)(const int16_t *pcm, int bytes, void *userdata);

typedef struct audio_subsys_aecns_dump {
    audio_subsys_aecns_dump_callback_t callback; /* NULL = unregister */
    void *userdata;                            /* owned by the caller */
} audio_subsys_aecns_dump_t;

typedef struct audio_subsys_aecns_direction {
    float azimuth_deg;     /* both fields are required */
    float mic_spacing_m;
} audio_subsys_aecns_direction_t;

/* ---------------------------------------------------------------------------
 * Module entry points
 * ------------------------------------------------------------------------- */

void audio_subsys_aecns_config_default(audio_subsys_aecns_config_t *cfg);
void audio_subsys_aecns_instance(audio_subsys_module_t *module);

/* The functions below are the table members themselves and may also be called directly. */
int audio_subsys_aecns_create(void **self, void *cfg);
int audio_subsys_aecns_destroy(void *self);
int audio_subsys_aecns_set_callback(void *self, audio_subsys_callback_t cb, void *userdata);
int audio_subsys_aecns_ioctl(void *self, int cmd, void *arg);
int audio_subsys_aecns_process(void *self, const void *in, int inlen, void *out, int outlen);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_AECNS_H */
