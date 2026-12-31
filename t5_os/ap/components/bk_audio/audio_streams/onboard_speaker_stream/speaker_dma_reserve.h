// Modified by TUYA Start
#ifndef SPEAKER_DMA_RESERVE_H
#define SPEAKER_DMA_RESERVE_H

#include <stdint.h>

static inline void speaker_dma_reverse(uint8_t *data, uint32_t begin, uint32_t end)
{
    while (begin < end && begin < --end) {
        uint8_t byte = data[begin];
        data[begin++] = data[end];
        data[end] = byte;
    }
}

/* DMA must be stopped and its real read offset sampled before calling.
 * Rotate in-place so unread PCM starts at zero, without extra SRAM allocation.
 * The caller retains partial input/EOF state separately. Equal offsets mean
 * empty: the DMA ring always reserves at least eight bytes of free space. */
static inline int speaker_dma_normalize(uint8_t *data, uint32_t capacity,
                                        uint32_t read_offset, uint32_t write_offset,
                                        uint32_t *unread_bytes)
{
    if (!data || !unread_bytes || capacity < 8 ||
        read_offset > capacity || write_offset >= capacity)
        return -1;
    if (read_offset == capacity)
        read_offset = 0;
    uint32_t used = write_offset >= read_offset ? write_offset - read_offset :
                    capacity - read_offset + write_offset;
    if (used > capacity - 8)
        return -1;
    if (used && read_offset) {
        speaker_dma_reverse(data, 0, read_offset);
        speaker_dma_reverse(data, read_offset, capacity);
        speaker_dma_reverse(data, 0, capacity);
    }
    *unread_bytes = used;
    return 0;
}

#endif
// Modified by TUYA End
