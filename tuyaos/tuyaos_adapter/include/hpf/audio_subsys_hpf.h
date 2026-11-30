/* audio_subsys_hpf.h -- 一阶高通 (DC blocker) 模块接口
 *
 * 时域一阶 RC 高通的差分实现, 与 T5 板端 dmic 前端三个驱动的手抄版
 * (tuya_app_dmic_record.c __rec_hpf1 / tuya_app_vk_test.c vk_hpf1 /
 *  tuya_app_doa_test.c __doa_hpf1) 数学同源:
 *   rc = 1/(2*pi*fc),  dt = 1/fs,  alpha = rc/(rc+dt)
 *   y[n] = alpha * (y[n-1] + x[n] - x[n-1])   逐样本
 *
 * 值类型状态 (嵌入调用方实例, 无堆分配), int16 进出, 输出饱和到 int16;
 * 每声道一个独立状态。未 init 的状态直通 (返回原样本); fc < 1 时按
 * 1 Hz 初始化。
 *
 * aecns 流水线经 config.hpf_enable 将其挂在 BF 前的 mic 各路 (ref 不
 * 过, 与板端手抄一致); app 侧前端 (录音/DOA) 亦可直接调用。
 *
 * 并发: 状态归调用方所有, 单线程逐样本驱动。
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
    float prev_y;  /* y[n-1] (未饱和值) */
    int   inited;  /* 0: 直通 */
} audio_subsys_hpf_t;

/* 初始化一阶高通状态; fs 采样率 Hz, fc 截止频率 Hz (fc<1 按 1)。
 * st == NULL 或 fs<=0 时不初始化 (保持直通)。 */
void audio_subsys_hpf_init(audio_subsys_hpf_t *st, float fs, float fc);

/* 逐样本滤波: 返回滤波输出; st == NULL 或未 init 时直通返回 x。 */
int16_t audio_subsys_hpf_process(audio_subsys_hpf_t *st, int16_t x);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_HPF_H */
