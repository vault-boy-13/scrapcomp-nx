#pragma once

#include <arm_neon.h>

static inline bool scrap_d3d_matrix_ram(uint32_t address)
{
    const uint32_t ram = scrap_guest_va(address) & 0x7fffffffu;
    return ram >= 0x10000 && ram <= (64u << 20) - 64;
}

static bool scrap_d3d_matrix(uint32_t out, uint32_t left, uint32_t right, RecompXmm result[6])
{
    if (!scrap_d3d_matrix_ram(out) || !scrap_d3d_matrix_ram(left) || !scrap_d3d_matrix_ram(right))
        return false;
    const float *a = (const float *)XBOX_PTR(left);
    const float *b = (const float *)XBOX_PTR(right);
    float32x4_t rows[4], columns[4];
    uint32x4_t invalid = vdupq_n_u32(0);
    const uint32x4_t sign = vdupq_n_u32(0x7fffffffu), bound = vdupq_n_u32(0x4f000000u);
    for (unsigned i = 0; i < 4; ++i) {
        rows[i] = vld1q_f32(a + 4 * i);
        columns[i] = vld1q_f32(b + 4 * i);
        invalid = vorrq_u32(invalid, vcgtq_u32(vandq_u32(vreinterpretq_u32_f32(rows[i]), sign), bound));
        invalid = vorrq_u32(invalid, vcgtq_u32(vandq_u32(vreinterpretq_u32_f32(columns[i]), sign), bound));
    }
    if (vmaxvq_u32(invalid)) return false;

    float32x4_t z, w;
    for (unsigned i = 0; i < 4; ++i) {
        const float32x4_t x = vmulq_laneq_f32(columns[0], rows[i], 0);
        const float32x4_t y = vmulq_laneq_f32(columns[1], rows[i], 1);
        z = vmulq_laneq_f32(columns[2], rows[i], 2);
        w = vmulq_laneq_f32(columns[3], rows[i], 3);
        vst1q_f32(result[i + 2].f, vaddq_f32(vaddq_f32(vaddq_f32(x, y), z), w));
    }
    vst1q_f32(result[0].f, z);
    vst1q_f32(result[1].f, w);
    memcpy((void *)XBOX_PTR(out), result + 2, 64);
    return true;
}
