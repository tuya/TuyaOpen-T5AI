#ifndef TKL_AUDIO_SUBSYS_T5_H
#define TKL_AUDIO_SUBSYS_T5_H

#include "tkl_audio.h"
#include "pipeline/audio_subsys_aecns.h"
#include "tuya_kconfig.h"

#ifndef AUDIO_SUBSYS_T5_PARAMETERS_READY
#define AUDIO_SUBSYS_T5_PARAMETERS_READY 1
#endif

#ifndef AUDIO_SUBSYS_T5_REFERENCE_HARDWARE
#define AUDIO_SUBSYS_T5_REFERENCE_HARDWARE 1
#endif

#ifndef AUDIO_SUBSYS_T5_MIC_SPACING_MM
#define AUDIO_SUBSYS_T5_MIC_SPACING_MM 30
#endif

#ifndef AUDIO_SUBSYS_T5_BF_AZIMUTH_DEG
#define AUDIO_SUBSYS_T5_BF_AZIMUTH_DEG 90
#endif

#ifndef AUDIO_SUBSYS_T5_REF_DELAY_SAMPLES
#define AUDIO_SUBSYS_T5_REF_DELAY_SAMPLES 316
#endif

#ifndef AUDIO_SUBSYS_T5_AEC_FILTERLEN
#define AUDIO_SUBSYS_T5_AEC_FILTERLEN 256
#endif

#ifndef AUDIO_SUBSYS_T5_AEC_RESIDUAL_SUPPRESSION
#define AUDIO_SUBSYS_T5_AEC_RESIDUAL_SUPPRESSION 50
#endif

#ifndef AUDIO_SUBSYS_T5_BF_ENABLE
#define AUDIO_SUBSYS_T5_BF_ENABLE 1
#endif

#ifndef AUDIO_SUBSYS_T5_AEC_MU_X100
#define AUDIO_SUBSYS_T5_AEC_MU_X100 10
#endif

#ifndef AUDIO_SUBSYS_T5_NS_LEVEL_DB
#define AUDIO_SUBSYS_T5_NS_LEVEL_DB -3
#endif

#ifndef AUDIO_SUBSYS_T5_KWS_THRESHOLD_X100
#define AUDIO_SUBSYS_T5_KWS_THRESHOLD_X100 70
#endif

#ifndef AUDIO_SUBSYS_T5_HPF_ENABLE
#define AUDIO_SUBSYS_T5_HPF_ENABLE 1
#endif

#ifndef AUDIO_SUBSYS_T5_HPF_CUTOFF_HZ
#define AUDIO_SUBSYS_T5_HPF_CUTOFF_HZ 60
#endif

#ifndef AUDIO_SUBSYS_T5_AGC_ENABLE
#define AUDIO_SUBSYS_T5_AGC_ENABLE 0
#endif

#ifndef AUDIO_SUBSYS_T5_AGC_GAIN_DB
#define AUDIO_SUBSYS_T5_AGC_GAIN_DB 0
#endif

OPERATE_RET tkl_audio_subsys_t5_init(void);
OPERATE_RET tkl_audio_subsys_t5_deinit(void);
OPERATE_RET tkl_audio_subsys_t5_kws_prepare(void);
void        tkl_audio_subsys_t5_kws_process(const int16_t *pcm);
void        tkl_audio_subsys_t5_kws_reset(void);

/* ---------------------------------------------------------------------------
 * Runtime algorithm parameters
 *
 * Available once audio initialization has completed; shares one mutex with the
 * processing thread, so any task may call these.
 * Returns: OPRT_OK / OPRT_INVALID_PARM (out of range) /
 * OPRT_RESOURCE_NOT_READY (not initialized, or the module is not built into
 * the firmware) / OPRT_COM_ERROR (the algorithm core rejected the value).
 *
 * Ranges (out of range -> OPRT_INVALID_PARM):
 *   aec mu         (0, 1], MDF effectively 0.01..0.40, trust the readback
 *   residual supp  0..1000, 1/100 units, 50 = leak 0.50
 *   ns level       -100..0 dB, 0 = no suppression
 *   hpf cutoff     1..500 Hz
 *   agc gain       0..<50 dB
 *   bf azimuth     0..180 deg / spacing > 0 m
 * ------------------------------------------------------------------------- */

/* Copy out the current configuration of the AECNS instance (HPF/BF/AEC/NS
 * stages). Excludes AGC: AGC is a separate module, use get_agc_gain(); also
 * excludes KWS. The high-pass on this board runs in the adapter layer, so the
 * hpf_enable/hpf_cutoff_hz returned here are the values actually in effect. */
OPERATE_RET tkl_audio_subsys_t5_get_config(audio_subsys_aecns_config_t *config);

/* AEC step size. The core clamps it; use the getter readback when the exact
 * value matters. */
OPERATE_RET tkl_audio_subsys_t5_set_aec_mu(float mu);
OPERATE_RET tkl_audio_subsys_t5_get_aec_mu(float *mu);

/* Residual echo level. Higher = more residual, better near-end protection
 * during double talk. */
OPERATE_RET tkl_audio_subsys_t5_set_residual_suppression(int level);
OPERATE_RET tkl_audio_subsys_t5_get_residual_suppression(int *level);

/* Noise suppression floor in dB. More negative suppresses harder and also
 * eats low-level speech. */
OPERATE_RET tkl_audio_subsys_t5_set_ns_level(int db);
OPERATE_RET tkl_audio_subsys_t5_get_ns_level(int *db);

/* High-pass cutoff. Reinitializes the filter state, causing a transient of up
 * to one frame; change it while silent.
 * When AUDIO_SUBSYS_T5_HPF_ENABLE is not enabled in Kconfig the value is only
 * recorded and no filtering is applied. */
OPERATE_RET tkl_audio_subsys_t5_set_hpf_cutoff(float hz);
OPERATE_RET tkl_audio_subsys_t5_get_hpf_cutoff(float *hz);

/* AGC fixed gain; set/get both return OPRT_RESOURCE_NOT_READY when AGC is not
 * built into the firmware. */
OPERATE_RET tkl_audio_subsys_t5_set_agc_gain(float db);
OPERATE_RET tkl_audio_subsys_t5_get_agc_gain(float *db);

/* Beamformer direction (degrees) and array spacing (meters); requires
 * bf_enable=1, otherwise returns OPRT_COM_ERROR. */
OPERATE_RET tkl_audio_subsys_t5_set_bf_direction(float azimuth_deg, float mic_spacing_m);
OPERATE_RET tkl_audio_subsys_t5_get_bf_direction(float *azimuth_deg, float *mic_spacing_m);

#endif
