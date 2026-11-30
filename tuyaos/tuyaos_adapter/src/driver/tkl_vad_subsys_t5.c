#include <string.h>
#include <os/os.h>

#include "tuya_kconfig.h"
#include "tkl_audio_subsys_t5.h"
#include "tkl_memory.h"
#include "tkl_mutex.h"
#include "tkl_output.h"
#include "tkl_system.h"
#include "tkl_thread.h"
#include "tkl_vad.h"

#include "agc/audio_subsys_agc.h"
#include "hpf/audio_subsys_hpf.h"
#include "pipeline/audio_subsys_aecns.h"
#include "vad/audio_subsys_fsmn_vad.h"

#define SUBSYS_INPUT_SAMPLES   128
#define SUBSYS_OUTPUT_SAMPLES  320
#define SUBSYS_CHANNELS        3
#define SUBSYS_OUTPUT_CAPACITY 512
#define SUBSYS_OUTPUT_DELAY    64
#define SUBSYS_DETECT_FRAMES   8
#define SUBSYS_MIC_CHANNELS    2
#define SUBSYS_AGC_FRAME_SAMPLES 160 /* WebRTC AGC2 lite: fixed 10 ms frame */

typedef struct {
    audio_subsys_module_t          aec;
    audio_subsys_module_t          vad;
    audio_subsys_module_t          agc;
    void                          *agc_self;
    bool                           agc_failed;
    audio_subsys_hpf_t             hpf[SUBSYS_MIC_CHANNELS];
    audio_subsys_fsmn_vad_config_t vad_config;
    TKL_MUTEX_HANDLE               aec_mutex;
    TKL_MUTEX_HANDLE               vad_mutex;
    TKL_MUTEX_HANDLE               queue_mutex;
    beken_semaphore_t              work;
    beken_semaphore_t              exited;
    TKL_THREAD_HANDLE              thread;
    bool                           running;
    bool                           aec_failed;
    bool                           vad_failed;
    bool                           vad_enabled;
    bool                           reset_pending;
    TKL_VAD_STATUS_T               vad_status;
    uint32_t                       speech_ms;
    uint32_t                       silence_ms;
    uint32_t                       min_speech_ms;
    uint32_t                       min_silence_ms;
    uint32_t                       input_samples;
    uint32_t                       output_samples;
    uint32_t                       queue_head;
    uint32_t                       queue_count;
    int16_t                        input[SUBSYS_INPUT_SAMPLES * SUBSYS_CHANNELS];
    int16_t                        output[SUBSYS_OUTPUT_CAPACITY];
    int16_t                        queue[SUBSYS_DETECT_FRAMES][SUBSYS_OUTPUT_SAMPLES];
} TKL_AUDIO_SUBSYS_T5_T;

static TKL_AUDIO_SUBSYS_T5_T *sg_subsys;

static int __vad_recreate(TKL_AUDIO_SUBSYS_T5_T *state)
{
    if (state->vad.self != NULL) {
        state->vad.destroy(state->vad.self);
        state->vad.self = NULL;
    }
    state->speech_ms  = 0;
    state->silence_ms = 0;
    state->vad_status = TKL_VAD_STATUS_NONE;
    state->vad_failed = state->vad.create(&state->vad.self, &state->vad_config) != 0;
    return state->vad_failed ? -1 : 0;
}

static void __vad_process(TKL_AUDIO_SUBSYS_T5_T *state, const int16_t *pcm)
{
    audio_subsys_vad_result_t result;

    tkl_mutex_lock(state->vad_mutex);
    if (state->vad.self != NULL && state->vad_enabled && !state->vad_failed) {
        int produced =
            state->vad.process(state->vad.self, pcm, SUBSYS_OUTPUT_SAMPLES * sizeof(int16_t), &result, sizeof(result));
        if (produced != sizeof(result)) {
            state->vad_failed = true;
            state->vad_status = TKL_VAD_STATUS_NONE;
            tkl_log_output("audio subsystem VAD failed; reopen audio to recover\r\n");
        } else if (result.speech) {
            state->silence_ms = 0;
            if (state->vad_status != TKL_VAD_STATUS_SPEECH) {
                state->speech_ms += 20;
                if (state->speech_ms >= state->min_speech_ms) {
                    state->vad_status = TKL_VAD_STATUS_SPEECH;
                }
            }
        } else {
            state->speech_ms = 0;
            if (state->vad_status == TKL_VAD_STATUS_SPEECH) {
                state->silence_ms += 20;
                if (state->silence_ms >= state->min_silence_ms) {
                    state->vad_status = TKL_VAD_STATUS_NONE;
                }
            }
        }
    }
    tkl_mutex_unlock(state->vad_mutex);
}

static void __detect_task(void *args)
{
    TKL_AUDIO_SUBSYS_T5_T *state = args;
    int16_t                pcm[SUBSYS_OUTPUT_SAMPLES];

    for (;;) {
        rtos_get_semaphore(&state->work, BEKEN_WAIT_FOREVER);
        for (;;) {
            bool reset;

            tkl_mutex_lock(state->queue_mutex);
            if (!state->running) {
                tkl_mutex_unlock(state->queue_mutex);
                goto exit;
            }
            if (state->queue_count == 0) {
                tkl_mutex_unlock(state->queue_mutex);
                break;
            }
            reset                = state->reset_pending;
            state->reset_pending = false;
            memcpy(pcm, state->queue[state->queue_head], sizeof(pcm));
            state->queue_head = (state->queue_head + 1) % SUBSYS_DETECT_FRAMES;
            state->queue_count--;
            tkl_mutex_unlock(state->queue_mutex);

            if (reset) {
                tkl_mutex_lock(state->vad_mutex);
                if (state->vad.self != NULL && !state->vad_failed) {
                    __vad_recreate(state);
                }
                tkl_mutex_unlock(state->vad_mutex);
                tkl_audio_subsys_t5_kws_reset();
            }
            __vad_process(state, pcm);
            tkl_audio_subsys_t5_kws_process(pcm);
        }
    }

exit:
    rtos_set_semaphore(&state->exited);
    for (;;) {
        tkl_system_sleep(1000);
    }
}

static void __enqueue(TKL_AUDIO_SUBSYS_T5_T *state, const int16_t *pcm)
{
    uint32_t tail;

    tkl_mutex_lock(state->queue_mutex);
    if (state->queue_count == SUBSYS_DETECT_FRAMES) {
        state->queue_head    = 0;
        state->queue_count   = 0;
        state->reset_pending = true;
        tkl_log_output("audio subsystem detection queue overflow; resetting detectors\r\n");
    }
    tail = (state->queue_head + state->queue_count) % SUBSYS_DETECT_FRAMES;
    memcpy(state->queue[tail], pcm, SUBSYS_OUTPUT_SAMPLES * sizeof(int16_t));
    state->queue_count++;
    tkl_mutex_unlock(state->queue_mutex);
    rtos_set_semaphore(&state->work);
}

static int __aec_process(short *mic, short *ref, short *out)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    int                    produced;

    if (state == NULL || mic == NULL || ref == NULL || out == NULL) {
        return OPRT_INVALID_PARM;
    }
    tkl_mutex_lock(state->aec_mutex);
    if (state->aec_failed) {
        tkl_mutex_unlock(state->aec_mutex);
        return OPRT_COM_ERROR;
    }
    for (uint32_t i = 0; i < SUBSYS_OUTPUT_SAMPLES; i++) {
        uint32_t offset          = state->input_samples * SUBSYS_CHANNELS;
        state->input[offset]     = audio_subsys_hpf_process(&state->hpf[0], mic[2 * i]);
        state->input[offset + 1] = audio_subsys_hpf_process(&state->hpf[1], mic[2 * i + 1]);
        state->input[offset + 2] = ref[i];
        state->input_samples++;
        if (state->input_samples == SUBSYS_INPUT_SAMPLES) {
            if (state->output_samples + SUBSYS_INPUT_SAMPLES > SUBSYS_OUTPUT_CAPACITY) {
                goto fail;
            }
            produced =
                state->aec.process(state->aec.self, state->input, sizeof(state->input),
                                   state->output + state->output_samples, SUBSYS_INPUT_SAMPLES * sizeof(int16_t));
            if (produced != SUBSYS_INPUT_SAMPLES * sizeof(int16_t)) {
                goto fail;
            }
            state->output_samples += SUBSYS_INPUT_SAMPLES;
            state->input_samples = 0;
        }
    }
    if (state->output_samples < SUBSYS_OUTPUT_SAMPLES) {
        goto fail;
    }
    memcpy(out, state->output, SUBSYS_OUTPUT_SAMPLES * sizeof(int16_t));
    if (state->agc_self != NULL && !state->agc_failed) {
        for (uint32_t off = 0; off + SUBSYS_AGC_FRAME_SAMPLES <= SUBSYS_OUTPUT_SAMPLES;
             off += SUBSYS_AGC_FRAME_SAMPLES) {
            int agc_out = state->agc.process(state->agc_self, out + off,
                                             SUBSYS_AGC_FRAME_SAMPLES * 2, out + off,
                                             SUBSYS_AGC_FRAME_SAMPLES * 2);
            if (agc_out != SUBSYS_AGC_FRAME_SAMPLES * 2) {
                state->agc_failed = true;
                tkl_log_output("audio subsystem AGC failed; continuing without AGC\r\n");
                break;
            }
        }
    }
    state->output_samples -= SUBSYS_OUTPUT_SAMPLES;
    memmove(state->output, state->output + SUBSYS_OUTPUT_SAMPLES, state->output_samples * sizeof(int16_t));
    tkl_mutex_unlock(state->aec_mutex);
    __enqueue(state, out);
    return OPRT_OK;

fail:
    state->aec_failed = true;
    tkl_mutex_unlock(state->aec_mutex);
    tkl_log_output("audio subsystem AEC failed; reopen audio to recover\r\n");
    return OPRT_COM_ERROR;
}

static void __release(TKL_AUDIO_SUBSYS_T5_T *state)
{
    if (state->thread != NULL) {
        tkl_mutex_lock(state->queue_mutex);
        state->running = false;
        tkl_mutex_unlock(state->queue_mutex);
        rtos_set_semaphore(&state->work);
        rtos_get_semaphore(&state->exited, BEKEN_WAIT_FOREVER);
        tkl_thread_release(state->thread);
    }
    if (state->vad.self != NULL) {
        state->vad.destroy(state->vad.self);
    }
    if (state->aec.self != NULL) {
        state->aec.destroy(state->aec.self);
    }
    if (state->agc_self != NULL) {
        state->agc.destroy(state->agc_self);
        state->agc_self = NULL;
    }
    if (state->work != NULL) {
        rtos_deinit_semaphore(&state->work);
    }
    if (state->exited != NULL) {
        rtos_deinit_semaphore(&state->exited);
    }
    if (state->aec_mutex != NULL) {
        tkl_mutex_release(state->aec_mutex);
    }
    if (state->vad_mutex != NULL) {
        tkl_mutex_release(state->vad_mutex);
    }
    if (state->queue_mutex != NULL) {
        tkl_mutex_release(state->queue_mutex);
    }
    tkl_system_psram_free(state);
}

OPERATE_RET tkl_audio_subsys_t5_init(void)
{
    TKL_AUDIO_SUBSYS_T5_T      *state;
    audio_subsys_aecns_config_t config;
    OPERATE_RET                 ret;

#if !defined(AUDIO_SUBSYS_T5_PARAMETERS_READY) || (AUDIO_SUBSYS_T5_PARAMETERS_READY != 1)
    tkl_log_output("audio subsystem hardware parameters are unconfigured\r\n");
    return OPRT_RESOURCE_NOT_READY;
#endif
#if !defined(AUDIO_SUBSYS_T5_REFERENCE_HARDWARE) && !defined(AUDIO_SUBSYS_T5_REFERENCE_SOFTWARE)
    tkl_log_output("audio subsystem reference source is unconfigured\r\n");
    return OPRT_RESOURCE_NOT_READY;
#endif
    if (AUDIO_SUBSYS_T5_MIC_SPACING_MM <= 0 || AUDIO_SUBSYS_T5_BF_AZIMUTH_DEG < 0) {
        tkl_log_output("audio subsystem microphone geometry is unconfigured\r\n");
        return OPRT_RESOURCE_NOT_READY;
    }
    if (sg_subsys != NULL) {
        return OPRT_OK;
    }
    OPERATE_RET kws_ret = tkl_audio_subsys_t5_kws_prepare();
    if (kws_ret != OPRT_OK) {
        return kws_ret;
    }
    state = tkl_system_psram_calloc(1, sizeof(*state));
    if (state == NULL) {
        return OPRT_MALLOC_FAILED;
    }
    audio_subsys_aecns_instance(&state->aec);
    audio_subsys_fsmn_vad_instance(&state->vad);
    audio_subsys_fsmn_vad_config_default(&state->vad_config);
    state->output_samples = SUBSYS_OUTPUT_DELAY;
    ret                   = tkl_mutex_create_init(&state->aec_mutex);
    if (ret != OPRT_OK) {
        goto fail;
    }
    ret = tkl_mutex_create_init(&state->vad_mutex);
    if (ret != OPRT_OK) {
        goto fail;
    }
    ret = tkl_mutex_create_init(&state->queue_mutex);
    if (ret != OPRT_OK) {
        goto fail;
    }
    ret = rtos_init_semaphore(&state->work, 1) == BK_OK ? OPRT_OK : OPRT_OS_ADAPTER_SEM_CREAT_FAILED;
    if (ret != OPRT_OK) {
        goto fail;
    }
    ret = rtos_init_semaphore(&state->exited, 1) == BK_OK ? OPRT_OK : OPRT_OS_ADAPTER_SEM_CREAT_FAILED;
    if (ret != OPRT_OK) {
        goto fail;
    }
#if defined(AUDIO_SUBSYS_T5_HPF_ENABLE) && (AUDIO_SUBSYS_T5_HPF_ENABLE == 1)
    {
        float hpf_cutoff = (float)AUDIO_SUBSYS_T5_HPF_CUTOFF_HZ;
        for (int c = 0; c < SUBSYS_MIC_CHANNELS; c++) {
            audio_subsys_hpf_init(&state->hpf[c], 16000.0f, hpf_cutoff);
        }
        tkl_log_output("audio subsystem HPF on mic channels, cutoff %d Hz\r\n",
                       (int)hpf_cutoff);
    }
#endif
    audio_subsys_aecns_config_default(&config);
    config.mic_num          = 2;
    config.ref_num          = 1;
    config.bf_enable        = AUDIO_SUBSYS_T5_BF_ENABLE;
    config.bf_mic_spacing_m = AUDIO_SUBSYS_T5_MIC_SPACING_MM / 1000.0f;
    config.bf_azimuth_deg   = AUDIO_SUBSYS_T5_BF_AZIMUTH_DEG;
    config.ref_delay        = AUDIO_SUBSYS_T5_REF_DELAY_SAMPLES;
    config.filterlen        = AUDIO_SUBSYS_T5_AEC_FILTERLEN;
    config.mu               = (float)AUDIO_SUBSYS_T5_AEC_MU_X100 / 100.0f;
    config.residual_suppression = AUDIO_SUBSYS_T5_AEC_RESIDUAL_SUPPRESSION;
    config.ns_level         = AUDIO_SUBSYS_T5_NS_LEVEL_DB;
#if defined(AUDIO_SUBSYS_T5_HPF_ENABLE) && (AUDIO_SUBSYS_T5_HPF_ENABLE == 1)
    config.hpf_cutoff_hz    = (float)AUDIO_SUBSYS_T5_HPF_CUTOFF_HZ;
#endif
    if (state->aec.create(&state->aec.self, &config) != 0) {
        ret = OPRT_COM_ERROR;
        goto fail;
    }
#if defined(AUDIO_SUBSYS_T5_AGC_ENABLE) && (AUDIO_SUBSYS_T5_AGC_ENABLE == 1)
    audio_subsys_agc_instance(&state->agc);
    {
        audio_subsys_agc_config_t agc_cfg;
        audio_subsys_agc_config_default(&agc_cfg);
        agc_cfg.fs       = 16000;
        agc_cfg.framelen = SUBSYS_AGC_FRAME_SAMPLES;
        agc_cfg.gain_db  = (float)AUDIO_SUBSYS_T5_AGC_GAIN_DB;
        if (state->agc.create(&state->agc_self, &agc_cfg) != 0) {
            state->agc_self = NULL;
            tkl_log_output("audio subsystem AGC create failed; continuing without AGC\r\n");
        } else {
            tkl_log_output("audio subsystem AGC on, gain %d dB\r\n",
                           (int)AUDIO_SUBSYS_T5_AGC_GAIN_DB);
        }
    }
#endif
    state->running = true;
    ret            = tkl_thread_create(&state->thread, "audio_detect", 16 * 1024, 4, __detect_task, state);
    if (ret != OPRT_OK) {
        goto fail;
    }
    sg_subsys = state;
    ret       = tkl_ai_set_vad_aec_algorithm(__aec_process);
    if (ret != OPRT_OK) {
        sg_subsys = NULL;
        goto fail;
    }
    return OPRT_OK;

fail:
    __release(state);
    return ret;
}

OPERATE_RET tkl_audio_subsys_t5_deinit(void)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;

    if (state == NULL) {
        return OPRT_OK;
    }
    tkl_ai_set_vad_aec_algorithm(NULL);
    __release(state);
    sg_subsys = NULL;
    tkl_audio_subsys_t5_kws_reset();
    return OPRT_OK;
}

OPERATE_RET tkl_vad_init(TKL_VAD_CONFIG_T *config)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    int                    ret;

    if (config == NULL || config->sample_rate != 16000 || config->channel_num != 1 || config->speech_min_ms < 0 ||
        config->noise_min_ms < 0) {
        return OPRT_INVALID_PARM;
    }
    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(state->vad_mutex);
    state->min_speech_ms         = config->speech_min_ms;
    state->min_silence_ms        = config->noise_min_ms;
    state->vad_config.energy_thd = -60.0f;
    state->vad_enabled           = false;
    ret                          = __vad_recreate(state);
    tkl_mutex_unlock(state->vad_mutex);
    return ret == 0 ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_vad_set_threshold(TKL_AUDIO_VAD_THRESHOLD_E level)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    float                  threshold;
    int                    ret;

    switch (level) {
    case TKL_AUDIO_VAD_HIGH:
        threshold = -40.0f;
        break;
    case TKL_AUDIO_VAD_MID:
        threshold = -60.0f;
        break;
    case TKL_AUDIO_VAD_LOW:
        threshold = -80.0f;
        break;
    default:
        return OPRT_INVALID_PARM;
    }
    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(state->vad_mutex);
    if (state->vad.self == NULL || state->vad_failed) {
        tkl_mutex_unlock(state->vad_mutex);
        return OPRT_RESOURCE_NOT_READY;
    }
    ret = state->vad.ioctl(state->vad.self, AUDIO_SUBSYS_VAD_SET_ENERGY_THRESHOLD, &threshold);
    if (ret == 0) {
        state->vad_config.energy_thd = threshold;
    }
    tkl_mutex_unlock(state->vad_mutex);
    return ret == 0 ? OPRT_OK : OPRT_COM_ERROR;
}

TKL_VAD_STATUS_T tkl_vad_get_status(void)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    TKL_VAD_STATUS_T       status;

    if (state == NULL) {
        return TKL_VAD_STATUS_NONE;
    }
    tkl_mutex_lock(state->vad_mutex);
    status = state->vad_status;
    tkl_mutex_unlock(state->vad_mutex);
    return status;
}

OPERATE_RET tkl_vad_start(void)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    int                    ret;

    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(state->vad_mutex);
    if (state->vad.self == NULL) {
        tkl_mutex_unlock(state->vad_mutex);
        return OPRT_RESOURCE_NOT_READY;
    }
    ret                = __vad_recreate(state);
    state->vad_enabled = ret == 0;
    tkl_mutex_unlock(state->vad_mutex);
    return ret == 0 ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_vad_stop(void)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;

    if (state == NULL) {
        return OPRT_OK;
    }
    tkl_mutex_lock(state->vad_mutex);
    state->vad_enabled = false;
    state->vad_status  = TKL_VAD_STATUS_NONE;
    state->speech_ms   = 0;
    state->silence_ms  = 0;
    tkl_mutex_unlock(state->vad_mutex);
    return OPRT_OK;
}

OPERATE_RET tkl_vad_deinit(void)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;

    if (state == NULL) {
        return OPRT_OK;
    }
    tkl_mutex_lock(state->vad_mutex);
    state->vad_enabled = false;
    state->vad_status  = TKL_VAD_STATUS_NONE;
    if (state->vad.self != NULL) {
        state->vad.destroy(state->vad.self);
        state->vad.self = NULL;
    }
    tkl_mutex_unlock(state->vad_mutex);
    return OPRT_OK;
}

/* ---------------------------------------------------------------------------
 * runtime algorithm parameters (AEC / NS / HPF / BF via the AECNS instance,
 * AGC via its own module; all serialised with the processing thread)
 * --------------------------------------------------------------------------- */

static OPERATE_RET __aec_param_locked(TKL_AUDIO_SUBSYS_T5_T *state, int cmd, void *arg)
{
    if (state == NULL || state->aec.self == NULL || state->aec_failed) {
        return OPRT_RESOURCE_NOT_READY;
    }
    return state->aec.ioctl(state->aec.self, cmd, arg) == 0 ? OPRT_OK : OPRT_COM_ERROR;
}

static OPERATE_RET __aec_param(TKL_AUDIO_SUBSYS_T5_T *state, int cmd, void *arg)
{
    OPERATE_RET ret;

    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    if (arg == NULL) {
        return OPRT_INVALID_PARM;
    }
    tkl_mutex_lock(state->aec_mutex);
    ret = __aec_param_locked(state, cmd, arg);
    tkl_mutex_unlock(state->aec_mutex);
    return ret;
}

OPERATE_RET tkl_audio_subsys_t5_get_config(audio_subsys_aecns_config_t *config)
{
    OPERATE_RET ret = __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_GET_CONFIG, config);

    if (ret == OPRT_OK) {
#if defined(AUDIO_SUBSYS_T5_HPF_ENABLE) && (AUDIO_SUBSYS_T5_HPF_ENABLE == 1)
        /* this board filters in the adapter, not inside the instance, so the
         * instance copy alone would report hpf_enable = 0 */
        config->hpf_enable = 1;
#endif
    }
    return ret;
}

OPERATE_RET tkl_audio_subsys_t5_set_aec_mu(float mu)
{
    if (!(mu > 0.0f) || mu > 1.0f) {
        return OPRT_INVALID_PARM;
    }
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_SET_AEC_MU, &mu);
}

OPERATE_RET tkl_audio_subsys_t5_get_aec_mu(float *mu)
{
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_GET_AEC_MU, mu);
}

OPERATE_RET tkl_audio_subsys_t5_set_residual_suppression(int level)
{
    if (level < 0 || level > 1000) {
        return OPRT_INVALID_PARM;
    }
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_SET_RESIDUAL_SUPPRESSION, &level);
}

OPERATE_RET tkl_audio_subsys_t5_get_residual_suppression(int *level)
{
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_GET_RESIDUAL_SUPPRESSION, level);
}

OPERATE_RET tkl_audio_subsys_t5_set_ns_level(int db)
{
    if (db > 0 || db < -100) {
        return OPRT_INVALID_PARM;
    }
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_SET_NS_LEVEL, &db);
}

OPERATE_RET tkl_audio_subsys_t5_get_ns_level(int *db)
{
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_GET_NS_LEVEL, db);
}

OPERATE_RET tkl_audio_subsys_t5_set_hpf_cutoff(float hz)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    OPERATE_RET            ret;

    if (!(hz >= 1.0f) || hz > 500.0f) {
        return OPRT_INVALID_PARM;
    }
    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(state->aec_mutex);
    ret = __aec_param_locked(state, AUDIO_SUBSYS_AECNS_SET_HPF_CUTOFF, &hz);
    if (ret == OPRT_OK) {
#if defined(AUDIO_SUBSYS_T5_HPF_ENABLE) && (AUDIO_SUBSYS_T5_HPF_ENABLE == 1)
        for (int c = 0; c < SUBSYS_MIC_CHANNELS; c++) {
            audio_subsys_hpf_init(&state->hpf[c], 16000.0f, hz);
        }
#endif
    }
    tkl_mutex_unlock(state->aec_mutex);
    return ret;
}

OPERATE_RET tkl_audio_subsys_t5_get_hpf_cutoff(float *hz)
{
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_GET_HPF_CUTOFF, hz);
}

OPERATE_RET tkl_audio_subsys_t5_set_agc_gain(float db)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    OPERATE_RET            ret;

    if (!(db >= 0.0f) || db >= 50.0f) {
        return OPRT_INVALID_PARM;
    }
    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(state->aec_mutex);
    if (state->agc_self == NULL || state->agc_failed) {
        ret = OPRT_RESOURCE_NOT_READY;
    } else {
        ret = state->agc.ioctl(state->agc_self, AUDIO_SUBSYS_AGC_SET_GAIN_DB, &db) == 0
                  ? OPRT_OK
                  : OPRT_COM_ERROR;
    }
    tkl_mutex_unlock(state->aec_mutex);
    return ret;
}

OPERATE_RET tkl_audio_subsys_t5_get_agc_gain(float *db)
{
    TKL_AUDIO_SUBSYS_T5_T *state = sg_subsys;
    OPERATE_RET            ret;

    if (db == NULL) {
        return OPRT_INVALID_PARM;
    }
    if (state == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(state->aec_mutex);
    if (state->agc_self == NULL || state->agc_failed) {
        ret = OPRT_RESOURCE_NOT_READY;
    } else {
        ret = state->agc.ioctl(state->agc_self, AUDIO_SUBSYS_AGC_GET_GAIN_DB, db) == 0
                  ? OPRT_OK
                  : OPRT_COM_ERROR;
    }
    tkl_mutex_unlock(state->aec_mutex);
    return ret;
}

OPERATE_RET tkl_audio_subsys_t5_set_bf_direction(float azimuth_deg, float mic_spacing_m)
{
    audio_subsys_aecns_direction_t direction;

    if (azimuth_deg < 0.0f || azimuth_deg > 180.0f || !(mic_spacing_m > 0.0f)) {
        return OPRT_INVALID_PARM;
    }
    direction.azimuth_deg   = azimuth_deg;
    direction.mic_spacing_m = mic_spacing_m;
    return __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_SET_BF_DIRECTION, &direction);
}

OPERATE_RET tkl_audio_subsys_t5_get_bf_direction(float *azimuth_deg, float *mic_spacing_m)
{
    audio_subsys_aecns_direction_t direction;
    OPERATE_RET                    ret;

    if (azimuth_deg == NULL || mic_spacing_m == NULL) {
        return OPRT_INVALID_PARM;
    }
    ret = __aec_param(sg_subsys, AUDIO_SUBSYS_AECNS_GET_BF_DIRECTION, &direction);
    if (ret == OPRT_OK) {
        *azimuth_deg   = direction.azimuth_deg;
        *mic_spacing_m = direction.mic_spacing_m;
    }
    return ret;
}
