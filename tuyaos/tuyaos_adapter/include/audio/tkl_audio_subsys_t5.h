#ifndef TKL_AUDIO_SUBSYS_T5_H
#define TKL_AUDIO_SUBSYS_T5_H

#include "tkl_audio.h"
#include "pipeline/audio_subsys_aecns.h"

OPERATE_RET tkl_audio_subsys_t5_init(void);
OPERATE_RET tkl_audio_subsys_t5_deinit(void);
OPERATE_RET tkl_audio_subsys_t5_kws_prepare(void);
void        tkl_audio_subsys_t5_kws_process(const int16_t *pcm);
void        tkl_audio_subsys_t5_kws_reset(void);

/* ---------------------------------------------------------------------------
 * Runtime algorithm parameters
 *
 * 音频初始化完成后可用; 内部与处理线程共用同一把互斥锁, 任意任务可调用.
 * 返回: OPRT_OK / OPRT_INVALID_PARM (越界) / OPRT_RESOURCE_NOT_READY
 * (未初始化, 或该模块未编进固件) / OPRT_COM_ERROR (算法核心拒绝).
 *
 * 取值范围 (超出即 OPRT_INVALID_PARM):
 *   aec mu         (0, 1], MDF 实际生效 0.01..0.40, 回读为准
 *   residual supp  0..1000, 1/100 单位, 50 = leak 0.50
 *   ns level       -100..0 dB, 0 = 不抑制
 *   hpf cutoff     1..500 Hz
 *   agc gain       0..<50 dB
 *   bf azimuth     0..180 度 / spacing > 0 米
 * ------------------------------------------------------------------------- */

/* 拷出 AECNS 实例(HPF/BF/AEC/NS 段)的当前配置. 不含 AGC: AGC 是独立
 * 模块, 用 get_agc_gain(); 也不含 KWS. 本板高通在适配层执行, 这里返回的
 * hpf_enable/hpf_cutoff_hz 是适配层实际生效的值. */
OPERATE_RET tkl_audio_subsys_t5_get_config(audio_subsys_aecns_config_t *config);

/* AEC 步长. 核心会钳位, 需要精确值时以 get 回读为准. */
OPERATE_RET tkl_audio_subsys_t5_set_aec_mu(float mu);
OPERATE_RET tkl_audio_subsys_t5_get_aec_mu(float *mu);

/* 残留回声强度. 调大 = 残留更多、双讲更保近端. */
OPERATE_RET tkl_audio_subsys_t5_set_residual_suppression(int level);
OPERATE_RET tkl_audio_subsys_t5_get_residual_suppression(int *level);

/* 降噪下限 dB. 越负压得越狠, 低电平语音也会一起吃掉. */
OPERATE_RET tkl_audio_subsys_t5_set_ns_level(int db);
OPERATE_RET tkl_audio_subsys_t5_get_ns_level(int *db);

/* 高通截止. 会重初始化滤波状态, 有一帧以内的瞬态, 建议静音时改.
 * Kconfig 未打开 AUDIO_SUBSYS_T5_HPF_ENABLE 时只记录不启用滤波. */
OPERATE_RET tkl_audio_subsys_t5_set_hpf_cutoff(float hz);
OPERATE_RET tkl_audio_subsys_t5_get_hpf_cutoff(float *hz);

/* AGC 固定增益; AGC 未编进固件时 set/get 都返回 OPRT_RESOURCE_NOT_READY. */
OPERATE_RET tkl_audio_subsys_t5_set_agc_gain(float db);
OPERATE_RET tkl_audio_subsys_t5_get_agc_gain(float *db);

/* 波束朝向(度)与阵元间距(米); 需 bf_enable=1, 否则返回 OPRT_COM_ERROR. */
OPERATE_RET tkl_audio_subsys_t5_set_bf_direction(float azimuth_deg, float mic_spacing_m);
OPERATE_RET tkl_audio_subsys_t5_get_bf_direction(float *azimuth_deg, float *mic_spacing_m);

#endif
