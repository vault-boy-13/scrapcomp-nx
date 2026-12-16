#pragma once

static inline bool scrap_guest_triangle_range(uint32_t address, uint32_t size,
                                             uint32_t stack)
{
    const uint32_t ram = scrap_guest_va(address) & 0x7fffffffu;
    return ram >= 0x10000 && ram <= (64u << 20) - size &&
           (ram + size <= stack || ram >= stack + 0x120);
}

static inline bool scrap_guest_triangle_store(uint32_t stack_va, uint32_t start,
                                               uint32_t normal_x, uint32_t normal_y,
                                               uint32_t px, uint32_t py, uint32_t pz,
                                               uint32_t registers[6])
{
    const uint32_t stack = scrap_guest_va(stack_va) & 0x7fffffffu;
    if (stack < 0x10000 || stack > (64u << 20) - 0x120)
        return false;
    uint8_t *frame = (uint8_t *)XBOX_PTR(stack_va);
    uint32_t second, next, remaining, relative;
    memcpy(&second, frame + 0x6c, 4);
    memcpy(&next, frame + 0x64, 4);
    memcpy(&remaining, frame + 0x60, 4);
    memcpy(&relative, frame + 0x94, 4);
    const uint32_t final = second + relative;
    if (!scrap_guest_triangle_range(start - 24, 12, stack) ||
        !scrap_guest_triangle_range(second - 12, 24, stack) ||
        !scrap_guest_triangle_range(next, 24, stack) ||
        !scrap_guest_triangle_range(final, 12, stack))
        return false;

    uint32_t vertices[6] = {normal_x, normal_y, 0, px, py, pz};
    memcpy(vertices + 2, frame + 0x11c, 4);
    memcpy((void *)XBOX_PTR(start - 24), frame + 0x44, 12);
    memcpy((void *)XBOX_PTR(second - 12), vertices, sizeof vertices);
    memcpy((void *)XBOX_PTR(next), frame + 0x2c, 12);
    memcpy((void *)XBOX_PTR(next + 12), frame + 0x10, 12);
    memcpy((void *)XBOX_PTR(final), frame + 0x1c, 12);
    memcpy(registers + 3, frame + 0x24, 4);
    remaining--;
    const uint32_t next_output = next + 36, next_second = second + 36;
    memcpy(frame + 0x64, &next_output, 4);
    memcpy(frame + 0x6c, &next_second, 4);
    memcpy(frame + 0x60, &remaining, 4);
    registers[0] = remaining;
    registers[1] = second - 12;
    registers[2] = final;
    registers[4] = second;
    registers[5] = next_second;
    return true;
}
