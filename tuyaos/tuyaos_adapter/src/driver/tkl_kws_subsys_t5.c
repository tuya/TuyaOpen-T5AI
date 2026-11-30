#include "tkl_audio_subsys_t5.h"
#include "tkl_kws.h"
#include "tkl_mutex.h"
#include "tkl_output.h"
#include "tuya_kconfig.h"

#include "kws/audio_subsys_kws.h"

#define SUBSYS_KWS_NAME      "嘿涂鸦"
#if defined(AUDIO_SUBSYS_T5_KWS_THRESHOLD_X100)
#define SUBSYS_KWS_THRESHOLD ((float)AUDIO_SUBSYS_T5_KWS_THRESHOLD_X100 / 100.0f)
#else
#define SUBSYS_KWS_THRESHOLD 0.7f
#endif

static const int sg_kws_token_ids[] = {27, 8, 22, 5, 38, 1};

static audio_subsys_module_t sg_kws;
static TKL_MUTEX_HANDLE      sg_kws_mutex;
static TKL_KWS_WAKEUP_CB     sg_wakeup_cb;
static bool                  sg_kws_enabled;
static bool                  sg_kws_failed;
static float                 sg_kws_threshold = SUBSYS_KWS_THRESHOLD;

OPERATE_RET tkl_audio_subsys_t5_kws_prepare(void)
{
    if (sg_kws_mutex != NULL) {
        return OPRT_OK;
    }
    return tkl_mutex_create_init(&sg_kws_mutex);
}

static OPERATE_RET __kws_create_locked(void)
{
    audio_subsys_kws_config_t  config;
    audio_subsys_kws_keyword_t keyword;
    int                        ret;

    audio_subsys_kws_instance(&sg_kws);
    audio_subsys_kws_config_default(&config);
    keyword.name         = SUBSYS_KWS_NAME;
    keyword.token_ids    = sg_kws_token_ids;
    keyword.num_ids      = (int)(sizeof(sg_kws_token_ids) / sizeof(sg_kws_token_ids[0]));
    keyword.threshold    = sg_kws_threshold;
    config.keywords      = &keyword;
    config.keyword_count = 1;
    ret                  = sg_kws.create(&sg_kws.self, &config);
    sg_kws_failed        = ret != 0;
    sg_kws_enabled       = false;
    return ret == 0 ? OPRT_OK : OPRT_COM_ERROR;
}

static void __kws_destroy_locked(void)
{
    if (sg_kws.self != NULL) {
        sg_kws.destroy(sg_kws.self);
        sg_kws.self = NULL;
    }
    sg_kws_enabled = false;
    sg_kws_failed  = false;
}

OPERATE_RET tkl_kws_init(void)
{
    if (sg_kws_mutex == NULL) {
        OPERATE_RET result = tkl_audio_subsys_t5_kws_prepare();
        if (result != OPRT_OK) {
            return result;
        }
    }
    tkl_mutex_lock(sg_kws_mutex);
    if (sg_kws.self != NULL && !sg_kws_failed) {
        tkl_mutex_unlock(sg_kws_mutex);
        return OPRT_OK;
    }
    __kws_destroy_locked();
    OPERATE_RET rt = __kws_create_locked();
    tkl_mutex_unlock(sg_kws_mutex);
    return rt;
}

OPERATE_RET tkl_kws_enable(void)
{
    int ret;

    if (sg_kws_mutex == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(sg_kws_mutex);
    if (sg_kws.self == NULL || sg_kws_failed) {
        __kws_destroy_locked();
        if (__kws_create_locked() != OPRT_OK) {
            tkl_mutex_unlock(sg_kws_mutex);
            tkl_log_output("kws re-create failed\r\n");
            return OPRT_COM_ERROR;
        }
        tkl_log_output("kws instance re-created\r\n");
    }
    ret = sg_kws.ioctl(sg_kws.self, AUDIO_SUBSYS_KWS_RESET, NULL);
    if (ret != 0) {
        __kws_destroy_locked();
        tkl_mutex_unlock(sg_kws_mutex);
        tkl_log_output("kws reset failed, instance dropped\r\n");
        return OPRT_COM_ERROR;
    }
    sg_kws_enabled = true;
    tkl_mutex_unlock(sg_kws_mutex);
    return OPRT_OK;
}

OPERATE_RET tkl_kws_disable(void)
{
    if (sg_kws_mutex == NULL) {
        return OPRT_OK;
    }
    tkl_mutex_lock(sg_kws_mutex);
    sg_kws_enabled = false;
    tkl_mutex_unlock(sg_kws_mutex);
    return OPRT_OK;
}

OPERATE_RET tkl_kws_set_threshold(float threshold)
{
    OPERATE_RET ret;
    bool        re_enable;

    if (!(threshold > 0.0f) || threshold >= 1.0f) {
        return OPRT_INVALID_PARM;
    }
    if (sg_kws_mutex == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(sg_kws_mutex);
    sg_kws_threshold = threshold;
    if (sg_kws.self == NULL) {
        /* nothing built yet; the next create picks the new value up */
        tkl_mutex_unlock(sg_kws_mutex);
        return OPRT_OK;
    }
    re_enable = sg_kws_enabled;
    __kws_destroy_locked();
    ret = __kws_create_locked();
    if (ret == OPRT_OK && re_enable) {
        ret = sg_kws.ioctl(sg_kws.self, AUDIO_SUBSYS_KWS_RESET, NULL) == 0 ? OPRT_OK : OPRT_COM_ERROR;
        sg_kws_enabled = ret == OPRT_OK;
    }
    tkl_mutex_unlock(sg_kws_mutex);
    return ret;
}

OPERATE_RET tkl_kws_get_threshold(float *threshold)
{
    if (threshold == NULL) {
        return OPRT_INVALID_PARM;
    }
    if (sg_kws_mutex == NULL) {
        return OPRT_RESOURCE_NOT_READY;
    }
    tkl_mutex_lock(sg_kws_mutex);
    *threshold = sg_kws_threshold;
    tkl_mutex_unlock(sg_kws_mutex);
    return OPRT_OK;
}

OPERATE_RET tkl_kws_reg_wakeup_cb(TKL_KWS_WAKEUP_CB wakeup_cb)
{
    if (sg_kws_mutex == NULL) {
        OPERATE_RET ret = tkl_audio_subsys_t5_kws_prepare();
        if (ret != OPRT_OK) {
            return ret;
        }
    }
    tkl_mutex_lock(sg_kws_mutex);
    sg_wakeup_cb = wakeup_cb;
    tkl_mutex_unlock(sg_kws_mutex);
    return OPRT_OK;
}

void tkl_audio_subsys_t5_kws_process(const int16_t *pcm)
{
    audio_subsys_kws_result_t result;
    TKL_KWS_WAKEUP_CB         callback = NULL;
    int                       produced;

    if (pcm == NULL || sg_kws_mutex == NULL) {
        return;
    }
    tkl_mutex_lock(sg_kws_mutex);
    if (sg_kws.self == NULL || !sg_kws_enabled || sg_kws_failed) {
        tkl_mutex_unlock(sg_kws_mutex);
        return;
    }
    produced = sg_kws.process(sg_kws.self, pcm, AUDIO_SUBSYS_KWS_INPUT_BYTES, &result, sizeof(result));
    if (produced < 0) {
        __kws_destroy_locked();
        tkl_log_output("audio subsystem KWS failed; instance dropped\r\n");
    } else if (produced == sizeof(result)) {
        callback = sg_wakeup_cb;
    }
    tkl_mutex_unlock(sg_kws_mutex);
    if (callback != NULL) {
        callback(TKL_KWS_WAKEUP_HEY_TUYA);
    }
}

void tkl_audio_subsys_t5_kws_reset(void)
{
    if (sg_kws_mutex == NULL) {
        return;
    }
    tkl_mutex_lock(sg_kws_mutex);
    if (sg_kws.self != NULL && !sg_kws_failed) {
        if (sg_kws.ioctl(sg_kws.self, AUDIO_SUBSYS_KWS_RESET, NULL) != 0) {
            __kws_destroy_locked();
        }
    }
    tkl_mutex_unlock(sg_kws_mutex);
}

OPERATE_RET tkl_kws_deinit(void)
{
    if (sg_kws_mutex == NULL) {
        return OPRT_OK;
    }
    tkl_mutex_lock(sg_kws_mutex);
    sg_kws_enabled = false;
    if (sg_kws.self != NULL) {
        sg_kws.destroy(sg_kws.self);
        sg_kws.self = NULL;
    }
    sg_kws_failed = false;
    tkl_mutex_unlock(sg_kws_mutex);
    return OPRT_OK;
}
