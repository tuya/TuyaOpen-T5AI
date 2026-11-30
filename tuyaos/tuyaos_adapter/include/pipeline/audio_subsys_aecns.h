/* audio_subsys_aecns.h -- BF + 时延对齐 + FDAF AEC + NS 流水线模块接口
 * 内部链路: [前置 HPF (hpf_enable, 仅 mic 各路)] -> [DAS BF] -> 时延对齐
 *           (ref_delay 可负, BF 固有延迟自动并入)
 *           -> FDAF AEC -> (linear dump) -> speex NS -> (callback)
 *
 * 音频约定 (即 T5 板端 tuya_app_aec_test.c 验证过的基线流程, 1584us/帧):
 *   采样率 16000 Hz, 帧长每通道 128 点 (8 ms), S16LE 本机字节序。
 *   输入交织顺序 (每个采样时刻): mic[0]..mic[M-1] ref[0]..ref[R-1]
 *   hpf_enable=1: mic 各路先过一阶高通 (60Hz DC blocker, 数学同板端
 *   dmic 前端手抄版) 再进 BF; ref 不过。HPF 在拆通道段执行, 计入
 *   process_us, 不进 stage_us 阶段计时。
 *   bf_enable=1: 全部 mic 通道经 DAS 波束形成合并为单声道进 AEC;
 *   bf_enable=0: 仅取 mic[0] 直进 AEC。参考恒取 ref[0]。
 *   输出: 单声道 int16_t, 每帧 256 字节。
 * NS 只放开噪声抑制下限 (config.ns_level, 默认 -3 dB, 同 speex 默认),
 * 其余参数仍走 speex 默认。
 *
 * 并发: 单实例的 create/process/ioctl/destroy 由调用方串行调度;
 * 模块无全局状态, 可多实例并存 (受堆余量限制)。
 */

#ifndef AUDIO_SUBSYS_AECNS_H
#define AUDIO_SUBSYS_AECNS_H

#include <stdint.h>
#include "common/audio_subsys_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * 配置
 * ------------------------------------------------------------------------- */

typedef struct audio_subsys_aecns_config {
    int   framelen;             /* 帧长, 必须为 128 */
    int   fs;                   /* 采样率, 必须为 16000 */
    int   mic_num;              /* 输入 mic 通道数 1..4 */
    int   ref_num;              /* 输入参考通道数 >= 1, 内部取 ref[0] */
    int   hpf_enable;           /* 1: mic 各路过一阶高通 DC blocker (ref 不过), 默认 0 */
    float hpf_cutoff_hz;        /* 高通截止 Hz, 默认 60, <=0 按 60 */
    int   bf_enable;            /* 1: 全部 mic 经 DAS BF 合并 (需 2..4 路) */
    float bf_azimuth_deg;       /* BF 方位角, 度, 默认 90 (端射) */
    float bf_mic_spacing_m;     /* BF 阵元间距, 米, > 0, 默认 0.03 */
    int   filterlen;            /* AEC 回声尾长样本数, 默认 256 (核心内取整) */
    float mu;                   /* AEC 步长 (0,1], 默认 0.1; MDF 钳到 0.01..0.40 */
    int   ref_delay;            /* 参考路径时延 tau, 样本, 可负, 默认 -20 */
    int   residual_suppression; /* 残留抑制 0..1000, 默认 200 */
    int   ns_level;             /* NS 噪声抑制下限 dB, -100..0, 默认 -3 */
} audio_subsys_aecns_config_t;

/* ---------------------------------------------------------------------------
 * ioctl 命令 (arg 类型; 不支持的命令返回 -1)
 * ------------------------------------------------------------------------- */

/* arg = audio_subsys_aecns_info_t * (只读拷出) */
#define AUDIO_SUBSYS_AECNS_GET_INFO          0x4100
/* arg = audio_subsys_aecns_stats_t * (只读拷出, 不清零; destroy 即失效) */
#define AUDIO_SUBSYS_AECNS_GET_STATS         0x4101
/* arg = audio_subsys_aecns_dump_t * (拷贝注册; NULL 回调注销; 默认关闭) */
#define AUDIO_SUBSYS_AECNS_SET_BF_DUMP       0x4110
/* arg = audio_subsys_aecns_dump_t * (同上; dump 点在 AEC 后 NS 前) */
#define AUDIO_SUBSYS_AECNS_SET_LINEAR_DUMP   0x4111
/* arg = audio_subsys_aecns_direction_t * (运行中 BF 转向, 仅 bf_enable=1) */
#define AUDIO_SUBSYS_AECNS_SET_BF_DIRECTION  0x4112
/* arg = audio_subsys_aecns_direction_t * (只读拷出当前朝向, 仅 bf_enable=1) */
#define AUDIO_SUBSYS_AECNS_GET_BF_DIRECTION  0x4113
/* arg = audio_subsys_aecns_config_t * (只读拷出当前生效配置) */
#define AUDIO_SUBSYS_AECNS_GET_CONFIG        0x4120
/* arg = float * (AEC 步长, (0,1]; 核心按引擎钳位, 回读以 GET 为准) */
#define AUDIO_SUBSYS_AECNS_SET_AEC_MU        0x4121
/* arg = float * (只读拷出当前 AEC 步长) */
#define AUDIO_SUBSYS_AECNS_GET_AEC_MU        0x4122
/* arg = int * (残留抑制 0..1000, 0.01 单位) */
#define AUDIO_SUBSYS_AECNS_SET_RESIDUAL_SUPPRESSION 0x4123
/* arg = int * (只读拷出残留抑制) */
#define AUDIO_SUBSYS_AECNS_GET_RESIDUAL_SUPPRESSION 0x4124
/* arg = int * (NS 抑制下限 dB, -100..0, 内部取 -abs; 0 = 不抑制) */
#define AUDIO_SUBSYS_AECNS_SET_NS_LEVEL      0x4125
/* arg = int * (只读拷出 NS 抑制下限, 负值) */
#define AUDIO_SUBSYS_AECNS_GET_NS_LEVEL      0x4126
/* arg = float * (前置 HPF 截止 Hz, 1..500; hpf_enable=0 时仅记录,
 *                不改变链路, 供后续重建使用) */
#define AUDIO_SUBSYS_AECNS_SET_HPF_CUTOFF    0x4127
/* arg = float * (只读拷出 HPF 截止 Hz) */
#define AUDIO_SUBSYS_AECNS_GET_HPF_CUTOFF    0x4128

typedef struct audio_subsys_aecns_info {
    int framelen;
    int samplerate;
    int input_bytes;     /* 每帧输入字节 = 128*(mic_num+ref_num)*2 */
    int output_bytes;    /* 每帧输出字节 = 256 */
    int latency_samples; /* 全链固有延迟样本数; 未表征为 -1 */
    int multi_instance;  /* 1: 支持多实例并存 */
} audio_subsys_aecns_info_t;

typedef struct audio_subsys_aecns_stats {
    uint32_t frames;          /* process 成功帧数 */
    uint64_t stage_us[3];     /* 阶段累计耗时 us: 0=BF 1=AEC 2=NS */
    uint32_t stage_max_us[3]; /* 阶段单帧最大耗时 us */
    uint64_t process_us;      /* process() 全程累计 (含拆通道/延迟线) */
    uint32_t process_max_us;
} audio_subsys_aecns_stats_t;

/* dump 回调: pcm 借用只读 int16 单声道帧 (128 点 = 256 字节), 返回前消费
 * (拷贝或写出); 不得重入/销毁/重配置模块; 返回非 0 则 process 以 -1 中止
 * (该帧 NS 与输出不发生, 算法状态已推进, 应停流重建实例)。 */
typedef int (*audio_subsys_aecns_dump_callback_t)(const int16_t *pcm, int bytes, void *userdata);

typedef struct audio_subsys_aecns_dump {
    audio_subsys_aecns_dump_callback_t callback; /* NULL = 注销 */
    void *userdata;                            /* 调用方所有 */
} audio_subsys_aecns_dump_t;

typedef struct audio_subsys_aecns_direction {
    float azimuth_deg;     /* 两字段均必填 */
    float mic_spacing_m;
} audio_subsys_aecns_direction_t;

/* ---------------------------------------------------------------------------
 * 模块入口
 * ------------------------------------------------------------------------- */

void audio_subsys_aecns_config_default(audio_subsys_aecns_config_t *cfg);
void audio_subsys_aecns_instance(audio_subsys_module_t *module);

/* 以下函数即函数表成员的本体, 也可直接调用 */
int audio_subsys_aecns_create(void **self, void *cfg);
int audio_subsys_aecns_destroy(void *self);
int audio_subsys_aecns_set_callback(void *self, audio_subsys_callback_t cb, void *userdata);
int audio_subsys_aecns_ioctl(void *self, int cmd, void *arg);
int audio_subsys_aecns_process(void *self, const void *in, int inlen, void *out, int outlen);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_AECNS_H */
