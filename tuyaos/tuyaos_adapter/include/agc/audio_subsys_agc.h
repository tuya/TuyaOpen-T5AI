/* audio_subsys_agc.h -- WebRTC AGC2 固定数字增益 + Limiter 模块接口
 *
 * 内部链路: GainApplier (固定增益, 帧内斜坡过渡) -> Limiter (interpolated
 *           gain curve 限幅, 饱和即压制)。源基线 WebRTC commit 24d4c4c633
 *           的 agc2 固定增益子集, 纯 C99 移植 (src/agc/agc2_lite/,
 *           与 C++ 版 bit-exact, 见 THIRD_PARTY_NOTICES.md)。
 *
 * 音频约定: 单声道, S16LE 本机字节序, 帧长 10ms (fs/100 样本, 16k=160),
 *           每帧输入/输出 framelen*2 字节。fs 须为 2000 的倍数且 <=48000。
 *           gain_db 固定数字增益 [0,50), 0 = 仅限幅不放大。
 *
 * 并发: 单实例的 create/process/ioctl/destroy 由调用方串行调度;
 *       模块无全局状态, 可多实例并存。
 */

#ifndef AUDIO_SUBSYS_AGC_H
#define AUDIO_SUBSYS_AGC_H

#include <stdint.h>
#include "common/audio_subsys_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * 配置
 * ------------------------------------------------------------------------- */

typedef struct audio_subsys_agc_config {
    int   framelen;   /* 帧长样本数, 必须为 fs/100 (10ms) */
    int   fs;         /* 采样率, 2000 的倍数且 <=48000, 默认 16000 */
    float gain_db;    /* 固定数字增益 dB, [0,50), 默认 0 (仅限幅) */
} audio_subsys_agc_config_t;

/* ---------------------------------------------------------------------------
 * ioctl 命令 (arg 类型; 不支持的命令返回 -1)
 * ------------------------------------------------------------------------- */

/* arg = audio_subsys_agc_info_t * (只读拷出) */
#define AUDIO_SUBSYS_AGC_GET_INFO     0x4400
/* arg = audio_subsys_agc_stats_t * (只读拷出, 不清零; destroy 即失效) */
#define AUDIO_SUBSYS_AGC_GET_STATS    0x4401
/* arg = float * (新增益 dB, [0,50); 改增益会使 limiter 重适应) */
#define AUDIO_SUBSYS_AGC_SET_GAIN_DB  0x4410
/* arg = float * (只读拷出当前增益 dB) */
#define AUDIO_SUBSYS_AGC_GET_GAIN_DB  0x4411

typedef struct audio_subsys_agc_info {
    int framelen;
    int samplerate;
    int input_bytes;     /* 每帧输入字节 = framelen*2 */
    int output_bytes;    /* 每帧输出字节 = framelen*2 */
    int latency_samples; /* 全链固有延迟样本数; 未表征为 -1 */
    int multi_instance;  /* 1: 支持多实例并存 */
} audio_subsys_agc_info_t;

typedef struct audio_subsys_agc_stats {
    uint32_t frames;         /* process 成功帧数 */
    uint64_t process_us;     /* process() 全程累计 */
    uint32_t process_max_us; /* process() 单帧最大 */
    float last_level;        /* 最近一帧处理后峰值 (FloatS16 量纲) */
} audio_subsys_agc_stats_t;

/* ---------------------------------------------------------------------------
 * 模块入口
 * ------------------------------------------------------------------------- */

void audio_subsys_agc_config_default(audio_subsys_agc_config_t *cfg);
void audio_subsys_agc_instance(audio_subsys_module_t *module);

/* 以下函数即函数表成员的本体, 也可直接调用 */
int audio_subsys_agc_create(void **self, void *cfg);
int audio_subsys_agc_destroy(void *self);
int audio_subsys_agc_set_callback(void *self, audio_subsys_callback_t cb, void *userdata); /* 桩: 恒 -1 */
int audio_subsys_agc_ioctl(void *self, int cmd, void *arg);
int audio_subsys_agc_process(void *self, const void *in, int inlen, void *out, int outlen);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_AGC_H */
