/* audio_subsys_module.h -- 音频算法模块通用函数表 (与 t9 audio_subsys_module_t 同构)
 *
 * 所有 audio_subsys_* 模块 (aecns / 后续 doa / eq / ...) 填充同一张函数表,
 * 调用方按统一生命周期驱动:
 *   instance() 填表 (不建状态) -> create() -> [set_callback()/ioctl()]*
 *   -> process()* -> destroy()
 *
 * 音频数据均为 S16LE 本机字节序交织字节流, 长度参数以字节计;
 * 各模块的交织顺序/帧长/采样率约束见各自头文件。
 */

#ifndef AUDIO_SUBSYS_MODULE_H
#define AUDIO_SUBSYS_MODULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*audio_subsys_callback_t)(void *data, int dlen, int flag, void *userdata);

typedef struct audio_subsys_module {
    void *self;                                            /* 实例句柄 */
    char *name;                                            /* 模块名 */
    int (*create)(void **self, void *cfg);                 /* 0 成功 */
    int (*destroy)(void *self);                            /* 0 成功 */
    int (*set_callback)(void *self, audio_subsys_callback_t cb, void *userdata);
    int (*ioctl)(void *self, int cmd, void *arg);          /* 0 成功 */
    /* 返回实际输出字节数; 失败 -1。inlen/outlen 以字节计 */
    int (*process)(void *self, const void *in, int inlen, void *out, int outlen);
} audio_subsys_module_t;

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_MODULE_H */
