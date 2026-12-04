/* Native WMV2 for the XDK 5849 XMV frame decoder. The guest owns the
 * packet stream, timing, audio, surface conversion and presentation. */
#include "recomp_types.h"
#include "xbox_memory_layout.h"
#include <arm_neon.h>
#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    XMV_WIDTH = 720, XMV_HEIGHT = 540, XMV_LAYOUT = 0x6d, INTRO_DURATION_MS = 71433,
    XMV_FRAME_CURSOR = 0x08, XMV_PACKET_FRAMES = 0x3c, XMV_TRACKS = 0x48,
    XMV_ACTIVE_PACKET = 0x64,
    XMV_VIDEO_FLAGS = 0xa0, XMV_SLICE_COUNT = 0xa8,
    XMV_Y_PITCH = 0xcc, XMV_Y_ROWS = 0xd0, XMV_CHROMA_PITCH = 0xd4, XMV_CHROMA_ROWS = 0xd8,
    XMV_OUTPUT_Y = 0xec, XMV_OUTPUT_U = 0xf0, XMV_OUTPUT_V = 0xf4,
};

typedef struct {
    uint8_t *plane[3];
    unsigned pitch[3], rows[3];
} XmvOutput;

static struct {
    AVCodecContext *codec;
    AVPacket *packet;
    AVFrame *frame;
    uint32_t owner;
    unsigned decoded, held;
    bool use_original, recover_at_key, finished;
} movie;

static bool guest_range(uint32_t address, uint32_t size)
{
    uint64_t end = (uint64_t)address + size;
    if (!size || end > UINT32_MAX) return false;
    return (xbox_IsXboxAddress(address) && xbox_IsXboxAddress(end - 1)) ||
           (address >= 0x80000000u && end <= 0x84000000u &&
            xbox_ContiguousBlockSize(address) && xbox_ContiguousBlockSize((uint32_t)end - 1));
}

static bool packet_range(uint32_t player, uint32_t source, uint32_t size,
                         bool *story_intro, bool *last_frame)
{
    uint32_t packet = MEM32(player + XMV_ACTIVE_PACKET);
    unsigned tracks = MEM32(player + XMV_TRACKS);
    if ((source & 3) || (size & 3) || size < 4 || size > 0x80000 ||
        tracks > 16 || MEM32(player + XMV_FRAME_CURSOR) != source ||
        !guest_range(packet, 16))
        return false;

    /* XMV may have read the following packet while decoding this one.
     * Derive the header from the active buffer, including the first
     * packet's file header and audio track definitions. */
    unsigned prefix = MEM32(packet + 12) == 0x58626f78u ? 36 + tracks * 12 : 0;
    uint32_t header = packet + prefix + 4;
    if (!guest_range(header - 4, 12)) return false;
    uint32_t video = MEM32(header);
    uint64_t first = (uint64_t)header + 8 + (uint64_t)tracks * 4 + ((video >> 31) * 4);
    uint64_t end = (uint64_t)header + 8 + (video & 0x7fffff);
    if (source < first + 4 || (uint64_t)source + size > end ||
        !guest_range(source - 4, size + 4))
        return false;
    if (((MEM32(source - 4) & 0x1ffff) * 4 + 4) != size)
        return false;
    *story_intro = prefix && MEM32(packet + 28) == INTRO_DURATION_MS;
    *last_frame = !MEM32(header - 4) && MEM32(player + XMV_PACKET_FRAMES) == 1;
    return true;
}

static unsigned xmv_layout(uint32_t player)
{
    unsigned flags = 0;
    for (unsigned bit = 0; bit < 6; ++bit)
        flags |= (MEM8(player + XMV_VIDEO_FLAGS + bit) & 1u) << bit;
    return flags | (MEM32(player + XMV_SLICE_COUNT) << 6);
}

static bool output_layout(uint32_t player, XmvOutput *out)
{
    const unsigned y_pitch = MEM32(player + XMV_Y_PITCH);
    const unsigned y_rows = MEM32(player + XMV_Y_ROWS);
    const unsigned c_pitch = MEM32(player + XMV_CHROMA_PITCH);
    const unsigned c_rows = MEM32(player + XMV_CHROMA_ROWS);
    if (y_pitch != XMV_WIDTH || y_rows != 544 || c_pitch != XMV_WIDTH / 2 || c_rows != 272)
        return false;

    uint32_t y = MEM32(player + XMV_OUTPUT_Y);
    uint32_t u = MEM32(player + XMV_OUTPUT_U);
    uint32_t v = MEM32(player + XMV_OUTPUT_V);
    unsigned y_bytes = y_pitch * y_rows, c_bytes = c_pitch * c_rows;
    if ((uint64_t)y + y_bytes != u || (uint64_t)u + c_bytes != v ||
        !guest_range(y, y_bytes + 2 * c_bytes))
        return false;
    *out = (XmvOutput){
        .plane = {(uint8_t *)XBOX_PTR(y), (uint8_t *)XBOX_PTR(u), (uint8_t *)XBOX_PTR(v)},
        .pitch = {y_pitch, c_pitch, c_pitch}, .rows = {y_rows, c_rows, c_rows},
    };
    return true;
}

static void release_codec(void)
{
    av_frame_free(&movie.frame);
    av_packet_free(&movie.packet);
    avcodec_free_context(&movie.codec);
}

static int open_codec(unsigned config)
{
    const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_WMV2);
    if (!decoder) return AVERROR_DECODER_NOT_FOUND;
    movie.codec = avcodec_alloc_context3(decoder);
    movie.packet = av_packet_alloc();
    movie.frame = av_frame_alloc();
    if (!movie.codec || !movie.packet || !movie.frame) return AVERROR(ENOMEM);

    AVCodecContext *codec = movie.codec;
    codec->width = XMV_WIDTH;
    codec->height = XMV_HEIGHT;
    codec->thread_count = 1;
    codec->extradata = av_mallocz(4 + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!codec->extradata) return AVERROR(ENOMEM);
    codec->extradata_size = 4;
    /* XMV flags are bit 0..5 and a three-bit slice count. The WMV2
     * extradata uses bit 15..10 followed by the count at 9..7. */
    unsigned extra = ((config >> 6) & 7) << 7;
    for (unsigned i = 0; i < 6; ++i)
        extra |= ((config >> i) & 1u) << (15 - i);
    AV_WB32(codec->extradata, extra);
    return avcodec_open2(codec, decoder, NULL);
}

static void copy_words(uint8_t *out, const uint8_t *in, unsigned size)
{
    for (; size >= 16; size -= 16, in += 16, out += 16)
        vst1q_u8(out, vrev32q_u8(vld1q_u8(in)));
    for (; size; size -= 4, in += 4, out += 4)
        AV_WB32(out, AV_RL32(in));
}

static int decode_frame(uint32_t source, uint32_t size, bool key, const XmvOutput *out)
{
    int ret = av_new_packet(movie.packet, size);
    if (ret < 0) return ret;
    copy_words(movie.packet->data, (const uint8_t *)XBOX_PTR(source), size);
    if (key) movie.packet->flags |= AV_PKT_FLAG_KEY;
    ret = avcodec_send_packet(movie.codec, movie.packet);
    av_packet_unref(movie.packet);
    if (ret < 0) return ret;
    ret = avcodec_receive_frame(movie.codec, movie.frame);
    if (ret < 0) return ret;

    const AVFrame *frame = movie.frame;
    if (frame->width != XMV_WIDTH || frame->height != XMV_HEIGHT ||
        frame->format != AV_PIX_FMT_YUV420P)
        ret = AVERROR_INVALIDDATA;
    else {
        for (unsigned p = 0; p < 3; ++p) {
            unsigned visible_rows = p ? XMV_HEIGHT / 2 : XMV_HEIGHT;
            unsigned pitch = out->pitch[p];
            for (unsigned row = 0; row < visible_rows; ++row)
                memcpy(out->plane[p] + (size_t)row * pitch,
                       frame->data[p] + (ptrdiff_t)row * frame->linesize[p], pitch);
            /* The guest converter reads whole edge macroblocks. */
            for (unsigned row = visible_rows; row < out->rows[p]; ++row)
                memcpy(out->plane[p] + (size_t)row * pitch,
                       out->plane[p] + (size_t)(visible_rows - 1) * pitch, pitch);
        }
    }
    av_frame_unref(movie.frame);
    return ret;
}

static bool recover_decode(bool key, int error)
{
    fprintf(stderr, "[XMV-NATIVE] decode error=%d frames=%u key=%u\n",
            error, movie.decoded, (unsigned)key);
    release_codec();
    if (!movie.decoded || key) {
        movie.use_original = true;
        return false;
    }
    /* Guest reference planes have not followed native P-frames. Keep the
     * last output until the original decoder can start on a keyframe. */
    movie.recover_at_key = true;
    ++movie.held;
    return true;
}

bool scrap_xmv_native_decode(uint32_t player, uint32_t source, uint32_t size)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *setting = getenv("RECOMP_XMV_NATIVE");
        enabled = !setting || strcmp(setting, "0") != 0;
    }
    if (!enabled || !player || (movie.owner && movie.owner != player) ||
        movie.use_original || movie.finished ||
        MEM32(player + 0x40) != XMV_WIDTH || MEM32(player + 0x44) != XMV_HEIGHT)
        return false;

    bool story_intro = false, last_frame = false;
    bool valid_packet = packet_range(player, source, size, &story_intro, &last_frame);
    bool key = valid_packet && (MEM32(source) & 0x80000000u) == 0;
    if (movie.recover_at_key) {
        if (key) {
            fprintf(stderr, "[XMV-NATIVE] resumed guest codec at keyframe after %u held frames\n",
                    movie.held);
            movie.recover_at_key = false;
            movie.use_original = true;
            return false;
        }
        ++movie.held;
        return true;
    }

    XmvOutput out;
    unsigned config = xmv_layout(player);
    if (!valid_packet || config != XMV_LAYOUT || !output_layout(player, &out))
        return movie.owner ? recover_decode(key, AVERROR_INVALIDDATA) : false;

    /* The original startup videos already run at their intended pace.
     * Admit only the independently audited story Intro from its first
     * packet. Later packets keep the same decoder and reference frames. */
    if (!movie.owner) {
        if (!key || !story_intro) return false;
        movie.owner = player;
        int ret = open_codec(config);
        if (ret < 0) return recover_decode(true, ret);
    }
    RECOMP_PREEMPT();
    int ret = decode_frame(source, size, key, &out);
    if (ret < 0) return recover_decode(key, ret);
    if (++movie.decoded == 1)
        fprintf(stderr, "[XMV-NATIVE] playing WMV2 720x540, player=%08x\n", player);
    if (last_frame) {
        /* Dispose of codec-owned references on its worker after publishing
         * the final planes and before the guest thread is joined. */
        release_codec();
        movie.finished = true;
        fprintf(stderr, "[XMV-NATIVE] finished player=%08x frames=%u\n", player, movie.decoded);
    }
    return true;
}

void scrap_xmv_native_close(uint32_t player)
{
    if (!player || player != movie.owner) return;
    fprintf(stderr, "[XMV-NATIVE] closed player=%08x frames=%u held=%u fallback=%u\n",
            player, movie.decoded, movie.held, (unsigned)movie.use_original);
    release_codec();
    memset(&movie, 0, sizeof movie);
}
