/**
* @file tkl_kws.h
* @brief keyword spotting module head file
* @version 0.1
* @date 2021-08-18
*
* @copyright Copyright 2021-2030 Tuya Inc. All Rights Reserved.
*
*/
#ifndef __TKL_KWS_H__
#define __TKL_KWS_H__


#include "tuya_cloud_types.h"


#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TKL_KWS_WAKEUP_WORD_UNKNOWN,
    TKL_KWS_WAKEUP_NIHAO_TUYA,
    TKL_KWS_WAKEUP_NIHAO_XIAOZHI,
    TKL_KWS_WAKEUP_HEY_TUYA,
    TKL_KWS_WAKEUP_SMARTLIFE, 
    TKL_KWS_WAKEUP_ZHINENGGUANJIA,
    TKL_KWS_WAKEUP_XIAOZHI_TONGXUE,
    TKL_KWS_WAKEUP_XIAOZHI_GUANJIA,
    TKL_KWS_WAKEUP_XIAOAI_XIAOAI,
    TKL_KWS_WAKEUP_XIAODU_XIAODU,
    TKL_KWS_WAKEUP_WORD_MAX,
} TKL_KWS_WAKEUP_WORD_E;

typedef void (*TKL_KWS_WAKEUP_CB)(TKL_KWS_WAKEUP_WORD_E wakeup_word);

OPERATE_RET tkl_kws_init(void);

OPERATE_RET tkl_kws_reg_wakeup_cb(TKL_KWS_WAKEUP_CB wakeup_cb);

OPERATE_RET tkl_kws_enable(void);

OPERATE_RET tkl_kws_disable(void);

/* 唤醒词门限 (0,1). 门限在实例创建时生效, 所以改完会重建 KWS 实例
 * (含模型加载), 重建期间不响应唤醒; 返回 OPRT_OK / OPRT_INVALID_PARM /
 * OPRT_RESOURCE_NOT_READY. */
OPERATE_RET tkl_kws_set_threshold(float threshold);

/* 读回当前门限; 未初始化返回 OPRT_RESOURCE_NOT_READY. */
OPERATE_RET tkl_kws_get_threshold(float *threshold);

OPERATE_RET tkl_kws_deinit(void);


#ifdef __cplusplus
}
#endif

#endif
