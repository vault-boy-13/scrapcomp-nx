#ifndef SCRAP_SWITCH_GUEST_FAST_H
#define SCRAP_SWITCH_GUEST_FAST_H

/* Force-included only by the selected generated Switch units. */
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include <stdbool.h>

/* The tile aperture is exactly one 64 MiB bank. Keep the conversion for
 * that bank and preserve all other RAM and MMIO virtual addresses. */
static inline uint32_t scrap_guest_va(uint32_t address)
{
    return (address >> 26) == 0x3c ? address & 0x8fffffffu : address;
}

#undef XBOX_PTR
#define XBOX_PTR(addr) ((uintptr_t)scrap_guest_va((uint32_t)(addr)) + g_xbox_mem_offset)

/* The packet loop reads whole blocks before writing each block. Copy at
 * once only when neither range can alias the other. The last 64 bytes
 * also supply the lifted loop's outgoing MMX state. */
static inline bool scrap_guest_index_copy(uint32_t src, uint32_t dst, uint32_t blocks,
                                         RecompMmx last[8])
{
    enum { RAM_BYTES = 64 * 1024 * 1024, COPY_BYTES = 64 };
    if (!blocks || blocks > RAM_BYTES / COPY_BYTES)
        return false;
    const uint32_t bytes = blocks * COPY_BYTES;
    const uint32_t from = scrap_guest_va(src), to = scrap_guest_va(dst);
    if ((from >> 26 != 0 && from >> 26 != 0x20) || (to >> 26 != 0 && to >> 26 != 0x20))
        return false;
    const uint32_t from_ram = from & (RAM_BYTES - 1), to_ram = to & (RAM_BYTES - 1);
    if (from_ram < 0x10000 || to_ram < 0x10000 ||
        from_ram > RAM_BYTES - bytes || to_ram > RAM_BYTES - bytes ||
        (from_ram < to_ram + bytes && to_ram < from_ram + bytes))
        return false;
    const uint8_t *input = (const uint8_t *)((uintptr_t)from + g_xbox_mem_offset);
    uint8_t *output = (uint8_t *)((uintptr_t)to + g_xbox_mem_offset);
    memcpy(output, input, bytes);
    memcpy(last, input + bytes - COPY_BYTES, COPY_BYTES);
    return true;
}

#endif
