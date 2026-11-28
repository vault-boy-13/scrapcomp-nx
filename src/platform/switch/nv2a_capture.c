#include "../../runtime/nv2a_draw_capture.h"
#include "nv2a_backend.h"
#include "gl_vsh.h"
#include "gl_psh.h"
#include "gl_lighting.h"
#include "xbox_memory_layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define CAPTURE_DIR "sdmc:/switch/scrapcomp-nx/diag"
#define CAPTURE_TRIGGER CAPTURE_DIR "/nv2a.trigger"
enum { MAX_CAPTURES = 8, CENSUS_DRAWS = 4096 };
static u64 capture_at;
static int wait_for_trigger;
static unsigned saved, examined;
static struct {
    unsigned vertex_program, fixed_lit, multitexture, stencil, depth_test, blend;
    unsigned simple_texture_and_stencil;
} census;
static void (*previous_hook)(Nv2aRawBatch *, float *);

static int capture_ready(void)
{
    u64 now = armGetSystemTick();
    if (now < capture_at) return 0;
    if (!wait_for_trigger) return 1;
    capture_at = now + armGetSystemTickFreq();
    FILE *trigger = fopen(CAPTURE_TRIGGER, "rb");
    if (!trigger) return 0;
    fclose(trigger);
    if (remove(CAPTURE_TRIGGER)) {
        fprintf(stderr, "[NV2A-CAPTURE] cannot consume trigger\n");
        return 0;
    }
    wait_for_trigger = 0;
    capture_at = now;
    fprintf(stderr, "[NV2A-CAPTURE] trigger received\n");
    return 1;
}

static int save_shader(unsigned serial, const char *extension, const char *data, size_t size)
{
    char path[96];
    snprintf(path, sizeof path, CAPTURE_DIR "/nv2a-draw-%02u.%s", serial, extension);
    FILE *file = fopen(path, "wb");
    if (!file) return 0;
    int written = fwrite(data, 1, size, file) == size;
    return fclose(file) == 0 && written;
}

static void unpack_argb(uint32_t color, float out[4])
{
    static const unsigned shift[4] = {16, 8, 0, 24};
    for (unsigned i = 0; i < 4; ++i)
        out[i] = ((color >> shift[i]) & 255u) / 255.0f;
}

static int capture_shaders(unsigned serial, const Nv2aRawBatch *batch, int lit)
{
    static char body[256 * 1024], vertex[272 * 1024], fragment[64 * 1024];
    const uint32_t *r = batch->regs;
    Nv2aPshKey key = {
        .control = r[0x1e60 / 4], .final0 = r[0x288 / 4], .final1 = r[0x28c / 4],
        .shader_program = r[0x1e70 / 4], .other_input = r[0x1e78 / 4],
    };
    memcpy(key.color_icw, r + 0xac0 / 4, sizeof key.color_icw);
    memcpy(key.color_ocw, r + 0x1e40 / 4, sizeof key.color_ocw);
    memcpy(key.alpha_icw, r + 0x260 / 4, sizeof key.alpha_icw);
    memcpy(key.alpha_ocw, r + 0xaa0 / 4, sizeof key.alpha_ocw);

    int previous = nv2a_shader_vk;
    nv2a_shader_vk = 1;
    int vertex_bytes = -1;
    if (batch->xform == 2) {
        if (nv2a_gl_vsh_program(batch->vp_program, batch->vp_slots, batch->vp_start,
                               body, sizeof body) >= 0)
            vertex_bytes = snprintf(vertex, sizeof vertex, "%s%s%s",
                nv2a_gl_vsh_prelude(), body, nv2a_gl_vsh_main_program());
    } else {
        vertex_bytes = snprintf(vertex, sizeof vertex, "%s%s%s",
                                nv2a_gl_vsh_prelude(), lit ? nv2a_gl_vsh_lighting() : "",
                                nv2a_gl_vsh_fixed());
    }
    int fragment_bytes = nv2a_gl_psh(&key, fragment, sizeof fragment);
    nv2a_shader_vk = previous;
    return vertex_bytes >= 0 && (size_t)vertex_bytes < sizeof vertex && fragment_bytes >= 0 &&
        save_shader(serial, "vert", vertex, (size_t)vertex_bytes) &&
        save_shader(serial, "frag", fragment, (size_t)fragment_bytes);
}

static void *capture_texture(const Nv2aRawBatch *batch, ScrapNv2aDraw *draw)
{
    const uint32_t *r = batch->regs;
    uint32_t format = r[0x1b04 / 4], color = (format >> 8) & 255u;
    int linear = color == 0x12 || color == 0x1e;
    if (!linear && color != 0x06 && color != 0x07 &&
        color != 0x0c && color != 0x0e && color != 0x0f) return NULL;
    uint32_t rect = r[0x1b1c / 4];
    Nv2aTexture texture = {
        .offset = batch->tex_va[0], .color = color,
        .width = linear ? rect >> 16 : 1u << ((format >> 20) & 15),
        .height = linear ? rect & 0xffffu : 1u << ((format >> 24) & 15),
        .pitch = linear ? r[0x1b10 / 4] >> 16 : 0,
    };
    if (!(r[0x1b0c / 4] & 0x40000000u) || (format & 4) ||
        texture.offset == batch->color_va || texture.offset == batch->zeta_va ||
        texture.offset < 0x80000000u || texture.offset >= 0x84000000u ||
        !texture.width || !texture.height ||
        texture.width > SCRAP_DRAW_MAX_EXTENT || texture.height > SCRAP_DRAW_MAX_EXTENT ||
        (linear && texture.pitch < texture.width * 4)) return NULL;
    int compressed = color == 0x0c || color == 0x0e || color == 0x0f;
    draw->texture_width = texture.width;
    draw->texture_height = texture.height;
    draw->texture_format = color | (compressed ? SCRAP_DRAW_TEXTURE_COMPRESSED : 0);
    draw->texture_address = r[0x1b08 / 4];
    draw->texture_filter = r[0x1b14 / 4];
    size_t bytes = scrap_draw_texture_bytes(draw);
    size_t source_bytes = linear ? (size_t)texture.pitch * texture.height : bytes;
    if (source_bytes > 0x84000000u - texture.offset) return NULL;
    void *data = malloc(bytes);
    if (!data) return NULL;
    if (compressed) {
        memcpy(data, (const uint8_t *)xbox_GetMemoryOffset() + texture.offset, bytes);
    } else if (!nv2a_backend_decode_texture(&texture, data)) {
        free(data);
        return NULL;
    }
    if (linear) {
        draw->tex_scale[0][0] = 1.0f / texture.width;
        draw->tex_scale[0][1] = 1.0f / texture.height;
    }
    return data;
}

static void copy_attribute(const Nv2aRawBatch *batch, unsigned a, unsigned v, float out[4])
{
    if (!(batch->attr_present & (1u << a))) {
        memcpy(out, batch->attr_const[a], 4 * sizeof(float));
        return;
    }
    if (!(batch->attr_direct & (1u << a))) {
        memcpy(out, batch->attrs + ((size_t)v * NV2A_RAW_ATTRS + a) * 4, 4 * sizeof(float));
        return;
    }
    const uint8_t *bytes = batch->direct[a].ptr + (size_t)v * batch->direct[a].stride;
    unsigned type = batch->direct[a].type, size = batch->direct[a].size;
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (type == 0) {
        static const unsigned order[4] = {2, 1, 0, 3};
        for (unsigned i = 0; i < 4; ++i) out[i] = bytes[order[i]] / 255.0f;
    } else if (type == 2) {
        memcpy(out, bytes, size * sizeof(float));
    } else if (type == 4) {
        for (unsigned i = 0; i < size; ++i) out[i] = bytes[i] / 255.0f;
    } else {
        for (unsigned i = 0; i < size; ++i) {
            int16_t value;
            memcpy(&value, bytes + i * sizeof value, sizeof value);
            out[i] = type == 1 ? (value == INT16_MIN ? -1.0f : value / 32767.0f) : value;
        }
    }
}

static int save_vertices(FILE *file, const Nv2aRawBatch *batch)
{
    for (uint32_t i = 0; i < batch->vertex_count; ++i) {
        float vertex[NV2A_RAW_ATTRS][4];
        for (unsigned a = 0; a < NV2A_RAW_ATTRS; ++a)
            copy_attribute(batch, a, i, vertex[a]);
        if (fwrite(vertex, sizeof vertex, 1, file) != 1) return 0;
    }
    return 1;
}

static void capture_batch(Nv2aRawBatch *batch, float *attrs)
{
    static uint32_t seen[MAX_CAPTURES][7];
    if (previous_hook) previous_hook(batch, attrs);
    if (examined == CENSUS_DRAWS || !capture_ready()) return;
    const uint32_t *r = batch->regs;
    uint32_t mode = r[0x1e70 / 4];
    int lit = batch->xform == 1 && r[0x314 / 4] && (batch->attr_present & 4);
    int stencil = r[0x32c / 4] != 0;
    census.vertex_program += batch->xform == 2;
    census.fixed_lit += lit;
    census.multitexture += (mode >> 5) != 0;
    census.stencil += stencil;
    census.depth_test += r[0x30c / 4] != 0;
    census.blend += r[0x304 / 4] != 0;
    census.simple_texture_and_stencil += mode <= 1 && !stencil;
    if (++examined <= 6)
        fprintf(stderr, "[NV2A-CAPTURE] examined=%u saved=%u xform=%u mode=%x tex=%02x "
                "surf=%ux%u attrs=%04x direct=%04x prim=%u vp=%u\n", examined, saved,
                batch->xform, mode, (r[0x1b04 / 4] >> 8) & 255, batch->surface.width,
                batch->surface.height, batch->attr_present, batch->attr_direct,
                batch->prim, batch->vp_prog_gen);
    if (examined == CENSUS_DRAWS)
        fprintf(stderr, "[NV2A-CENSUS] draws=%u vertex_program=%u fixed_lit=%u multitexture=%u "
                "stencil=%u depth_test=%u blend=%u untextured_or_stage0_2d_without_stencil=%u\n",
                examined, census.vertex_program, census.fixed_lit, census.multitexture,
                census.stencil, census.depth_test, census.blend, census.simple_texture_and_stencil);
    if (saved == MAX_CAPTURES) return;
    if (batch->prim < 5 || batch->prim > 7 ||
        !batch->vertex_count || batch->vertex_count > SCRAP_DRAW_MAX_VERTICES ||
        batch->index_count < 3 || batch->index_count > SCRAP_DRAW_MAX_INDICES ||
        !batch->surface.width || !batch->surface.height || batch->surface.bytes_per_pixel != 4 ||
        batch->surface.width > SCRAP_DRAW_MAX_EXTENT || batch->surface.height > SCRAP_DRAW_MAX_EXTENT ||
        batch->vp_const_count > 192 || mode > 1 || stencil) return;
    uint32_t key[7] = {batch->xform, mode, batch->vp_prog_gen,
                       r[0x1e60 / 4], r[0x304 / 4], r[0x30c / 4], lit};
    for (unsigned i = 0; i < saved; ++i)
        if (memcmp(seen[i], key, sizeof key) == 0) return;

    ScrapNv2aDraw draw = {
        .magic = lit ? SCRAP_DRAW_LIT_MAGIC : SCRAP_DRAW_MAGIC,
        .width = batch->surface.width, .height = batch->surface.height,
        .vertex_count = batch->vertex_count, .index_count = batch->index_count,
        .primitive = batch->prim, .color_va = batch->color_va, .zeta_va = batch->zeta_va,
        .surface_format = r[0x208 / 4], .xform = batch->xform,
        .scissor = {batch->surface.clip_x, batch->surface.clip_y, batch->surface.width, batch->surface.height},
        .color_mask = r[0x358 / 4], .depth_func = r[0x30c / 4] && batch->zeta_va ? r[0x354 / 4] : 0,
        .depth_write = r[0x35c / 4], .blend_enable = r[0x304 / 4],
        .blend_src = r[0x344 / 4], .blend_dst = r[0x348 / 4],
        .blend_equation = r[0x350 / 4], .blend_color = r[0x34c / 4],
        .cull = r[0x308 / 4] ? r[0x39c / 4] : 0, .front_face = r[0x3a0 / 4],
        .surf = {2.0f / batch->surface.width, 2.0f / batch->surface.height,
                 1.0f / (((r[0x208 / 4] >> 4) & 15) == 1 ? 65535.0f : 16777215.0f), 0},
        .aa = {batch->aa_sx, batch->aa_sy}, .fixed_transform = batch->xform == 1,
        .alpha_func = r[0x300 / 4] ? (int32_t)r[0x33c / 4] : 0x207,
        .alpha_ref = (float)(r[0x340 / 4] & 255u),
    };
    memcpy(draw.matrix, batch->composite, sizeof draw.matrix);
    memcpy(draw.vp_offset, batch->vp_offset, sizeof draw.vp_offset);
    memcpy(draw.vp_constants, batch->vp_consts, batch->vp_const_count * sizeof draw.vp_constants[0]);
    for (unsigned i = 0; i < 4; ++i) {
        draw.tex_scale[i][0] = draw.tex_scale[i][1] = 1;
        draw.fog[i] = ((r[0x2a8 / 4] >> (8 * i)) & 255u) / 255.0f;
    }
    for (unsigned i = 0; i < 8; ++i) {
        unpack_argb(r[0xa60 / 4 + i], draw.c0[i]);
        unpack_argb(r[0xa80 / 4 + i], draw.c1[i]);
    }
    unpack_argb(r[0x1e20 / 4], draw.fc0);
    unpack_argb(r[0x1e24 / 4], draw.fc1);
    void *texture = mode == 1 ? capture_texture(batch, &draw) : NULL;
    if (mode == 1 && !texture) return;

    char path[96];
    snprintf(path, sizeof path, CAPTURE_DIR "/nv2a-draw-%02u.bin", saved);
    FILE *file = fopen(path, "wb");
    if (!file) {
        free(texture);
        fprintf(stderr, "[NV2A-CAPTURE] cannot open %s\n", path);
        return;
    }
    int ok = fwrite(&draw, sizeof draw, 1, file) == 1
        && save_vertices(file, batch)
        && fwrite(batch->indices, sizeof(uint32_t), draw.index_count, file) == draw.index_count;
    if (ok && texture) {
        size_t bytes = scrap_draw_texture_bytes(&draw);
        ok = fwrite(texture, 1, bytes, file) == bytes;
    }
    free(texture);
    if (ok && lit) {
        _Static_assert(SCRAP_DRAW_LIGHT_ROWS == NV2A_FFP_ROWS, "lighting block layout");
        float lighting[NV2A_FFP_ROWS][4];
        nv2a_gl_ffp_uniforms(r, lit, lighting);
        ok = fwrite(lighting, sizeof lighting, 1, file) == 1;
    }
    if (fclose(file) != 0 || !ok || !capture_shaders(saved, batch, lit)) {
        fprintf(stderr, "[NV2A-CAPTURE] could not write draw %u\n", saved);
        return;
    }
    fprintf(stderr, "[NV2A-CAPTURE] saved=%u xform=%u lit=%u mode=%x v=%u i=%u fmt=%02x tex=%ux%u "
            "surface=%08x depth=%x blend=%u alpha=%x cull=%x\n",
            saved, draw.xform, lit, mode, draw.vertex_count, draw.index_count, draw.texture_format,
            draw.texture_width, draw.texture_height, draw.color_va, draw.depth_func,
            draw.blend_enable, (unsigned)draw.alpha_func, draw.cull);
    memcpy(seen[saved++], key, sizeof key);
}

int scrap_nv2a_draw_capture_install(void)
{
    const char *value = getenv("RECOMP_NV2A_CAPTURE_AT");
    if (!value) return 1;
    wait_for_trigger = strcmp(value, "trigger") == 0;
    if (!wait_for_trigger) {
        char *end;
        unsigned long seconds = strtoul(value, &end, 10);
        if (end == value || *end || seconds > 3600) return 0;
        capture_at = armGetSystemTick() + seconds * armGetSystemTickFreq();
    }
    previous_hook = nv2a_raw_batch_hook;
    nv2a_raw_batch_hook = capture_batch;
    return 1;
}
