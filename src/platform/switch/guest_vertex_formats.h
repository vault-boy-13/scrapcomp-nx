#pragma once

static inline bool scrap_guest_vertex_formats(uint32_t output, uint32_t remap,
                                              uint32_t table_pointer, uint32_t last[3])
{
    enum { RAM_BYTES = 64 * 1024 * 1024, STREAMS = 16, STRIDES = 0x2b7f98 };
    const uint32_t table = MEM32(table_pointer);
    const uint32_t target = scrap_guest_va(output);
    const uint32_t source = scrap_guest_va(table);
    const uint32_t target_ram = target & 0x7fffffffu;
    const uint32_t source_ram = source & 0x7fffffffu;
    const uint32_t stack_ram = scrap_guest_va(table_pointer) & 0x7fffffffu;
    if (target_ram < 0x10000 || target_ram > RAM_BYTES - 64 ||
        source_ram < 0x10000 || source_ram > RAM_BYTES - 0x1010 ||
        (remap != 0x390310 && remap != 0x390320) ||
        (target_ram < source_ram + 0x1010 && source_ram < target_ram + 64) ||
        (target_ram < remap + 16 && remap < target_ram + 64) ||
        (target_ram < STRIDES + 12 * STREAMS && STRIDES < target_ram + 64) ||
        (target_ram < stack_ram + 4 && stack_ram < target_ram + 64))
        return false;

    uint32_t packet[16];
    const uint8_t *base = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    for (unsigned i = 0; i < 16; ++i) {
        const uint32_t entry = 16u * base[remap + i];
        uint32_t stream, format, stride;
        memcpy(&stream, base + source + entry + 0x14, sizeof stream);
        if (stream >= STREAMS) return false;
        memcpy(&format, base + source + entry + 0x1c, sizeof format);
        memcpy(&stride, base + STRIDES + 12 * stream, sizeof stride);
        last[0] = table + entry;
        last[1] = format;
        last[2] = packet[i] = (stride << 8) + format;
    }
    memcpy((uint8_t *)(uintptr_t)g_xbox_mem_offset + target, packet, sizeof packet);
    return true;
}
