/* audio_subsys_module.h -- common function table for audio algorithm modules
 * (isomorphic to the t9 audio_subsys_module_t)
 *
 * Every audio_subsys_* module (aecns / future doa / eq / ...) fills the same
 * table; callers drive a uniform lifecycle:
 *   instance() fills the table (no state) -> create() -> [set_callback()/ioctl()]*
 *   -> process()* -> destroy()
 *
 * Audio data is S16LE native-endian interleaved bytes; length arguments are
 * in bytes. Interleave order, frame length and sample rate constraints are
 * documented in each module header.
 */

#ifndef AUDIO_SUBSYS_MODULE_H
#define AUDIO_SUBSYS_MODULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*audio_subsys_callback_t)(void *data, int dlen, int flag, void *userdata);

typedef struct audio_subsys_module {
    void *self;                                            /* instance handle */
    char *name;                                            /* module name */
    int (*create)(void **self, void *cfg);                 /* 0 = success */
    int (*destroy)(void *self);                            /* 0 = success */
    int (*set_callback)(void *self, audio_subsys_callback_t cb, void *userdata);
    int (*ioctl)(void *self, int cmd, void *arg);          /* 0 = success */
    /* Returns the number of output bytes written; -1 on failure.
     * inlen/outlen are in bytes. */
    int (*process)(void *self, const void *in, int inlen, void *out, int outlen);
} audio_subsys_module_t;

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_SUBSYS_MODULE_H */
