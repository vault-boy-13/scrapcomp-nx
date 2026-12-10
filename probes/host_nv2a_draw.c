/* Native OpenGL reference for the same local capture used by deko_nv2a_draw. */
#define SDL_MAIN_HANDLED
#include "../src/runtime/nv2a_draw_capture.h"
#include <SDL.h>
#include <SDL_opengl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#define GL_PROC(name, type) static type p_##name;
#define GL_PROCS \
    GL_PROC(glClipControl, PFNGLCLIPCONTROLPROC) \
    GL_PROC(glGenVertexArrays, PFNGLGENVERTEXARRAYSPROC) \
    GL_PROC(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC) \
    GL_PROC(glGenBuffers, PFNGLGENBUFFERSPROC) \
    GL_PROC(glBindBuffer, PFNGLBINDBUFFERPROC) \
    GL_PROC(glBufferData, PFNGLBUFFERDATAPROC) \
    GL_PROC(glBindBufferBase, PFNGLBINDBUFFERBASEPROC) \
    GL_PROC(glEnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC) \
    GL_PROC(glVertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC) \
    GL_PROC(glCreateShader, PFNGLCREATESHADERPROC) \
    GL_PROC(glShaderSource, PFNGLSHADERSOURCEPROC) \
    GL_PROC(glCompileShader, PFNGLCOMPILESHADERPROC) \
    GL_PROC(glGetShaderiv, PFNGLGETSHADERIVPROC) \
    GL_PROC(glGetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC) \
    GL_PROC(glCreateProgram, PFNGLCREATEPROGRAMPROC) \
    GL_PROC(glAttachShader, PFNGLATTACHSHADERPROC) \
    GL_PROC(glLinkProgram, PFNGLLINKPROGRAMPROC) \
    GL_PROC(glGetProgramiv, PFNGLGETPROGRAMIVPROC) \
    GL_PROC(glGetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC) \
    GL_PROC(glUseProgram, PFNGLUSEPROGRAMPROC) \
    GL_PROC(glDeleteShader, PFNGLDELETESHADERPROC) \
    GL_PROC(glDeleteProgram, PFNGLDELETEPROGRAMPROC) \
    GL_PROC(glActiveTexture, PFNGLACTIVETEXTUREPROC) \
    GL_PROC(glCompressedTexImage2D, PFNGLCOMPRESSEDTEXIMAGE2DPROC) \
    GL_PROC(glBlendEquation, PFNGLBLENDEQUATIONPROC) \
    GL_PROC(glBlendColor, PFNGLBLENDCOLORPROC)
GL_PROCS
#undef GL_PROC

static int load_api(void)
{
#define GL_PROC(name, type) \
    p_##name = (type)SDL_GL_GetProcAddress(#name); \
    if (!p_##name) { fprintf(stderr, "Missing %s\n", #name); return 0; }
    GL_PROCS
#undef GL_PROC
    return 1;
}

static GLuint compile_shader(const char *name, GLenum type)
{
    FILE *file = fopen(name, "rb");
    if (!file) return 0;
    if (fseek(file, 0, SEEK_END)) { fclose(file); return 0; }
    long size = ftell(file);
    rewind(file);
    if (size <= 0 || size > 512 * 1024) { fclose(file); return 0; }
    char *source = malloc((size_t)size);
    int ok = source && fread(source, 1, size, file) == (size_t)size;
    fclose(file);
    if (!ok) { free(source); return 0; }
    GLuint shader = p_glCreateShader(type);
    GLint length = size, compiled;
    const char *text = source;
    p_glShaderSource(shader, 1, &text, &length);
    p_glCompileShader(shader);
    free(source);
    p_glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[4096];
        p_glGetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "%s: %s\n", name, log);
        p_glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static GLuint upload(GLenum target, const void *data, size_t size)
{
    GLuint buffer;
    p_glGenBuffers(1, &buffer);
    p_glBindBuffer(target, buffer);
    p_glBufferData(target, (GLsizeiptr)size, data, GL_STATIC_DRAW);
    return buffer;
}

static GLint wrap_mode(uint32_t value)
{
    switch (value) {
    case 2: return GL_MIRRORED_REPEAT;
    case 3: case 5: return GL_CLAMP_TO_EDGE;
    case 4: return GL_CLAMP_TO_BORDER;
    default: return GL_REPEAT;
    }
}

static int draw_reference(const ScrapNv2aDraw *d, const void *vertices, const uint32_t *indices,
                          const void *texture, const void *lighting,
                          const float fog[SCRAP_DRAW_FOG_ROWS][4], uint32_t *pixels,
                          const char *vert, const char *frag)
{
    if (!load_api()) return 0;
    GLuint vs = compile_shader(vert, GL_VERTEX_SHADER), fs = compile_shader(frag, GL_FRAGMENT_SHADER);
    if (!vs || !fs) return 0;
    GLuint program = p_glCreateProgram();
    p_glAttachShader(program, vs);
    p_glAttachShader(program, fs);
    p_glLinkProgram(program);
    GLint linked;
    p_glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096];
        p_glGetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "%s\n", log);
        return 0;
    }
    p_glUseProgram(program);
    p_glDeleteShader(vs);
    p_glDeleteShader(fs);
    GLuint vao;
    p_glGenVertexArrays(1, &vao);
    p_glBindVertexArray(vao);
    const size_t stride = SCRAP_DRAW_ATTRS * 16;
    upload(GL_ARRAY_BUFFER, vertices, stride * d->vertex_count);
    upload(GL_ELEMENT_ARRAY_BUFFER, indices, sizeof *indices * d->index_count);
    for (unsigned i = 0; i < SCRAP_DRAW_ATTRS; ++i) {
        p_glEnableVertexAttribArray(i);
        p_glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, (GLsizei)stride,
                                (const void *)(uintptr_t)(16 * i));
    }
    const size_t vertex_bytes = offsetof(ScrapNv2aDraw, tex_scale) - offsetof(ScrapNv2aDraw, surf);
    uint8_t vertex[offsetof(ScrapNv2aDraw, tex_scale) - offsetof(ScrapNv2aDraw, surf) +
                   SCRAP_DRAW_FOG_ROWS * 4 * sizeof(float)];
    memcpy(vertex, d->surf, vertex_bytes);
    memcpy(vertex + vertex_bytes, fog, SCRAP_DRAW_FOG_ROWS * 4 * sizeof(float));
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 0, upload(GL_UNIFORM_BUFFER, vertex, sizeof vertex));
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 1,
        upload(GL_UNIFORM_BUFFER, d->tex_scale, offsetof(ScrapNv2aDraw, vp_constants) - offsetof(ScrapNv2aDraw, tex_scale)));
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 6, upload(GL_UNIFORM_BUFFER, d->vp_constants, sizeof d->vp_constants));
    if (d->magic == SCRAP_DRAW_LIT_MAGIC)
        p_glBindBufferBase(GL_UNIFORM_BUFFER, 7, upload(GL_UNIFORM_BUFFER, lighting, SCRAP_DRAW_LIGHT_ROWS * 16));
    if (d->texture_width) {
        GLuint image;
        p_glActiveTexture(GL_TEXTURE2);
        glGenTextures(1, &image);
        glBindTexture(GL_TEXTURE_2D, image);
        if (d->texture_format & SCRAP_DRAW_TEXTURE_COMPRESSED) {
            uint32_t format = d->texture_format & 0xff;
            GLenum storage = format == 0x0c ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT :
                format == 0x0e ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
            p_glCompressedTexImage2D(GL_TEXTURE_2D, 0, storage, d->texture_width, d->texture_height,
                                    0, scrap_draw_texture_bytes(d), texture);
        } else {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, d->texture_width, d->texture_height, 0,
                         GL_BGRA, GL_UNSIGNED_BYTE, texture);
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_mode(d->texture_address & 15));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_mode((d->texture_address >> 8) & 15));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        ((d->texture_filter >> 16) & 255) == 1 ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                        ((d->texture_filter >> 24) & 15) == 1 ? GL_NEAREST : GL_LINEAR);
    }
    p_glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glViewport(0, 0, d->width, d->height);
    glClearColor(48.0f/255, 32.0f/255, 16.0f/255, 1);
    glClearDepth(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(d->scissor[0], (int)d->height - (int)(d->scissor[1] + d->scissor[3]),
              d->scissor[2], d->scissor[3]);
    if (d->depth_func) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(d->depth_func);
        glDepthMask(d->depth_write != 0);
    }
    if (d->cull) {
        glEnable(GL_CULL_FACE);
        glCullFace(d->cull);
        glFrontFace(d->front_face);
    }
    if (d->blend_enable) {
        glEnable(GL_BLEND);
        glBlendFunc(d->blend_src, d->blend_dst);
        p_glBlendEquation(d->blend_equation);
        uint32_t c = d->blend_color;
        p_glBlendColor(((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f,
                       (c & 255) / 255.0f, (c >> 24) / 255.0f);
    }
    glColorMask((d->color_mask >> 16) & 1, (d->color_mask >> 8) & 1,
                d->color_mask & 1, (d->color_mask >> 24) & 1);
    GLenum mode = d->primitive == 5 ? GL_TRIANGLES :
        d->primitive == 6 ? GL_TRIANGLE_STRIP : GL_TRIANGLE_FAN;
    glDrawElements(mode, d->index_count, GL_UNSIGNED_INT, NULL);
    glReadPixels(0, 0, d->width, d->height, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
    GLenum error = glGetError();
    if (error != GL_NO_ERROR) fprintf(stderr, "OpenGL error 0x%x\n", error);
    p_glDeleteProgram(program);
    return error == GL_NO_ERROR;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "Usage: host_nv2a_draw draw.bin draw.vert draw.frag output.argb\n");
        return 1;
    }
    FILE *input = fopen(argv[1], "rb");
    ScrapNv2aDraw draw;
    if (!input || fread(&draw, sizeof draw, 1, input) != 1 ||
        (draw.magic != SCRAP_DRAW_MAGIC && draw.magic != SCRAP_DRAW_LIT_MAGIC) ||
        !draw.width || !draw.height || draw.width > SCRAP_DRAW_MAX_EXTENT || draw.height > SCRAP_DRAW_MAX_EXTENT ||
        !draw.vertex_count || draw.vertex_count > SCRAP_DRAW_MAX_VERTICES ||
        draw.index_count < 3 || draw.index_count > SCRAP_DRAW_MAX_INDICES ||
        draw.primitive < 5 || draw.primitive > 7 ||
        draw.texture_width > SCRAP_DRAW_MAX_EXTENT || draw.texture_height > SCRAP_DRAW_MAX_EXTENT ||
        !!draw.texture_width != !!draw.texture_height) return 2;
    size_t vbytes = draw.vertex_count * SCRAP_DRAW_ATTRS * 16;
    size_t ibytes = draw.index_count * 4;
    size_t tbytes = scrap_draw_texture_bytes(&draw);
    if (draw.texture_width && !tbytes) return 2;
    size_t lbytes = draw.magic == SCRAP_DRAW_LIT_MAGIC ? SCRAP_DRAW_LIGHT_ROWS * 16 : 0;
    size_t total = vbytes + ibytes + tbytes + lbytes;
    uint8_t *payload = malloc(total);
    uint32_t *pixels = malloc(draw.width * draw.height * 4);
    if (!payload || !pixels || fread(payload, 1, total, input) != total) return 2;
    float fog[SCRAP_DRAW_FOG_ROWS][4] = {0};
    size_t fog_bytes = fread(fog, 1, sizeof fog, input);
    if ((fog_bytes && fog_bytes != sizeof fog) || fgetc(input) != EOF || ferror(input)) return 2;
    fclose(input);
    const uint32_t *indices = (const uint32_t *)(payload + vbytes);
    for (uint32_t i = 0; i < draw.index_count; ++i)
        if (indices[i] >= draw.vertex_count) return 2;
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO)) return 3;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 6);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, ((draw.surface_format >> 4) & 15) == 1 ? 16 : 24);
    SDL_Window *window = SDL_CreateWindow("NV2A draw reference", 0, 0, draw.width, draw.height,
                                         SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
    if (!context) { fprintf(stderr, "%s\n", SDL_GetError()); return 3; }
    const void *texture = payload + vbytes + ibytes;
    int ok = draw_reference(&draw, payload, indices, texture, payload + vbytes + ibytes + tbytes,
                            fog, pixels, argv[2], argv[3]);
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    if (!ok) return 4;
    FILE *output = fopen(argv[4], "wb");
    if (!output) return 5;
    for (uint32_t y = draw.height; y > 0 && ok; --y)
        ok = fwrite(pixels + (y - 1) * draw.width, 4, draw.width, output) == draw.width;
    ok = fclose(output) == 0 && ok;
    free(payload);
    free(pixels);
    return ok ? 0 : 5;
}
