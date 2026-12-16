#ifndef SCRAP_SWITCH_SKINNING_H
#define SCRAP_SWITCH_SKINNING_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __aarch64__
#include <arm_neon.h>
#endif

typedef float ScrapSkinVec __attribute__((vector_size(16)));
typedef uint32_t ScrapSkinMask __attribute__((vector_size(16)));

typedef struct {
    ScrapSkinVec position, normal;
    float weight, xmm6, xmm7;
} ScrapSkinResult;

enum { SKIN_RAM_START = 0x10000, SKIN_RAM_END = 64 * 1024 * 1024 };

static inline ScrapSkinVec skin_load3(const uint8_t *source)
{
    ScrapSkinVec vector = {0};
    __builtin_memcpy(&vector, source, 3 * sizeof(float));
    return vector;
}

static inline bool skin_overlaps_output(uint32_t address, uint32_t bytes, uint32_t stack)
{
    return address < stack + 0x40 && stack + 0x34 < address + bytes;
}

/* The bound excludes NaNs and infinities and guarantees that the weighted
 * sums cannot overflow. The lifted loop handles all other operands. */
static inline ScrapSkinMask skin_unbounded(ScrapSkinVec value)
{
    return (ScrapSkinMask)(((ScrapSkinMask)value & 0x7fffffffu) > 0x4f000000u);
}

static inline bool skin_any(ScrapSkinMask mask)
{
#ifdef __aarch64__
    return vmaxvq_u32((uint32x4_t)mask) != 0;
#else
    return (mask[0] | mask[1] | mask[2] | mask[3]) != 0;
#endif
}

static inline ScrapSkinVec skin_position(ScrapSkinVec a, ScrapSkinVec b, ScrapSkinVec c,
                                         ScrapSkinVec translation, ScrapSkinVec input,
                                         float weight, ScrapSkinVec previous, float *last_px)
{
    const ScrapSkinVec px = a * input[0], py = b * input[1], pz = c * input[2];
    ScrapSkinVec pair = px + pz, third = py;
    pair[2] = pz[2] + py[2];
    third[2] = px[2];
    *last_px = px[2];
    return ((pair + third) + translation) * weight + previous;
}

static inline ScrapSkinVec skin_normal(ScrapSkinVec a, ScrapSkinVec b, ScrapSkinVec c,
                                       ScrapSkinVec direction, float weight, ScrapSkinVec previous,
                                       float *last_ny, float *last_nx)
{
    const ScrapSkinVec nx = a * direction[0], ny = b * direction[1], nz = c * direction[2];
    ScrapSkinVec pair = nz + ny, third = nx;
    pair[2] = nx[2] + nz[2];
    third[2] = ny[2];
    *last_ny = ny[2];
    *last_nx = nx[1];
    return (pair + third) * weight + previous;
}

static inline uint32_t scrap_skin_vertex(const uint8_t *ram, uint32_t stack, uint32_t group,
                                         uint32_t matrices, bool with_normal, ScrapSkinResult *out)
{
    if (stack < SKIN_RAM_START || stack > SKIN_RAM_END - 0x58 ||
        group < SKIN_RAM_START || group > SKIN_RAM_END - 16 ||
        matrices < SKIN_RAM_START || matrices >= SKIN_RAM_END ||
        skin_overlaps_output(group, 16, stack))
        return 0;

    const uint8_t *influences = ram + group;
    const uint32_t count = influences[0];
    if (count < 1 || count > 3)
        return 0;

    const ScrapSkinVec input = skin_load3(ram + stack + 0x4c);
    const ScrapSkinVec direction = with_normal ? skin_load3(ram + stack + 0x40) : (ScrapSkinVec){0};
    if (skin_any(skin_unbounded(input) | skin_unbounded(direction)))
        return 0;

    ScrapSkinVec position = {0}, normal = {0};
    float weight = 0, scratch6 = 0, scratch7 = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t matrix = matrices + influences[i + 1] * 0xa8u + 0x50u;
        if (matrix > SKIN_RAM_END - 0x3c || skin_overlaps_output(matrix, 0x3c, stack))
            return 0;

        __builtin_memcpy(&weight, influences + 4 + i * sizeof(float), sizeof weight);
        const ScrapSkinVec a = skin_load3(ram + matrix);
        const ScrapSkinVec b = skin_load3(ram + matrix + 0x10);
        const ScrapSkinVec c = skin_load3(ram + matrix + 0x20);
        const ScrapSkinVec translation = skin_load3(ram + matrix + 0x30);
        if (!(__builtin_fabsf(weight) <= 0x1p31f) ||
            skin_any(skin_unbounded(a) | skin_unbounded(b) | skin_unbounded(c) | skin_unbounded(translation)))
            return 0;

        position = skin_position(a, b, c, translation, input, weight, position, &scratch7);

        if (with_normal) {
            normal = skin_normal(a, b, c, direction, weight, normal, &scratch6, &scratch7);
        } else {
            scratch6 = position[2];
        }
    }
    *out = (ScrapSkinResult){position, normal, weight, scratch6, scratch7};
    return count;
}

#endif
