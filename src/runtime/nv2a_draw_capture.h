#ifndef SCRAP_NV2A_DRAW_CAPTURE_H
#define SCRAP_NV2A_DRAW_CAPTURE_H

#include <stdint.h>

enum {
    SCRAP_DRAW_MAGIC = 0x31444E53,
    SCRAP_DRAW_LIT_MAGIC = 0x32444E53,
    SCRAP_DRAW_ATTRS = 16,
    SCRAP_DRAW_LIGHT_ROWS = 84,
    SCRAP_DRAW_TEXTURE_COMPRESSED = 0x100,
    SCRAP_DRAW_MAX_VERTICES = 8192,
    SCRAP_DRAW_MAX_INDICES = 32768,
    SCRAP_DRAW_MAX_EXTENT = 1024,
};

enum { SCRAP_DRAW_FOG_ROWS = 5 };

/* Local little-endian replay input. After the header come 16 float4 attributes
 * per vertex, u32 indices and optionally a packed BGRA or DXT texture. A lit
 * capture appends the fixed-function lighting block after those payloads.
 * A fixed-function capture can then append the five fog uniform rows. */
typedef struct {
    uint32_t magic, width, height, vertex_count, index_count, primitive;
    uint32_t texture_width, texture_height, texture_format, texture_address, texture_filter;
    uint32_t color_va, zeta_va, surface_format, xform;
    uint32_t scissor[4], color_mask, depth_func, depth_write;
    uint32_t blend_enable, blend_src, blend_dst, blend_equation, blend_color;
    uint32_t cull, front_face;
    /* std140 blocks corresponding to the NV2A Vulkan shader dialect. */
    float surf[4], matrix[16], vp_offset[4], aa[2];
    int32_t fixed_transform;
    float snap_y;
    float tex_scale[4][4], c0[8][4], c1[8][4], fc0[4], fc1[4], fog[4];
    int32_t alpha_func;
    float alpha_ref, pad[2];
    float vp_constants[192][4];
} ScrapNv2aDraw;

static inline uint32_t scrap_draw_texture_bytes(const ScrapNv2aDraw *draw)
{
    if (!(draw->texture_format & SCRAP_DRAW_TEXTURE_COMPRESSED))
        return draw->texture_width * draw->texture_height * 4;
    uint32_t format = draw->texture_format & 0xff;
    uint32_t block_bytes = format == 0x0c ? 8 : format == 0x0e || format == 0x0f ? 16 : 0;
    return ((draw->texture_width + 3) / 4) * ((draw->texture_height + 3) / 4) * block_bytes;
}

int scrap_nv2a_draw_capture_install(void);

#endif
