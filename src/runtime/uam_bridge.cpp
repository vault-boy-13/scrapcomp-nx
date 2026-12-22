#include "uam_bridge.h"
#include "compiler_iface.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {
std::atomic_flag active = ATOMIC_FLAG_INIT;
struct CompileScope {
    ~CompileScope() { active.clear(std::memory_order_release); }
};

uint32_t le32(const unsigned char* b) {
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 |
           uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}
}

extern "C" int scrap_uam_compile(int stage, const char* source, size_t size, ScrapUamDksh* out) {
    if (!out || out->bytes || out->size || !source || !size || size > SCRAP_UAM_GLSL_LIMIT ||
        (stage != SCRAP_UAM_VERTEX && stage != SCRAP_UAM_FRAGMENT) || std::memchr(source, 0, size))
        return SCRAP_UAM_BAD_ARGUMENT;
    if (active.test_and_set(std::memory_order_acquire))
        return SCRAP_UAM_BUSY;
    CompileScope release;
    try {
        std::unique_ptr<char[]> input(new char[size + 1]);
        std::memcpy(input.get(), source, size);
        input[size] = '\0';
        DekoCompiler compiler(stage == SCRAP_UAM_VERTEX ? pipeline_stage_vertex : pipeline_stage_fragment, 3);
        if (!compiler.CompileGlsl(input.get()))
            return SCRAP_UAM_COMPILE_ERROR;
        if (!compiler.OutputDkshToMemory(&out->bytes, &out->size))
            return SCRAP_UAM_SERIALIZE_ERROR;
        if (!scrap_uam_validate(stage, out)) {
            scrap_uam_free(out);
            return SCRAP_UAM_SERIALIZE_ERROR;
        }
        return SCRAP_UAM_OK;
    } catch (...) {
        scrap_uam_free(out);
        return SCRAP_UAM_EXCEPTION;
    }
}

extern "C" void scrap_uam_free(ScrapUamDksh* out) {
    if (!out)
        return;
    std::free(out->bytes);
    out->bytes = nullptr;
    out->size = 0;
}

extern "C" int scrap_uam_validate(int stage, const ScrapUamDksh* blob) {
    if ((stage != SCRAP_UAM_VERTEX && stage != SCRAP_UAM_FRAGMENT) || !blob || !blob->bytes ||
        blob->size < 512 || blob->size > SCRAP_UAM_DKSH_LIMIT)
        return 0;
    const auto* s = static_cast<const unsigned char*>(blob->bytes);
    const uint32_t control = le32(s + 8), code = le32(s + 12), program = le32(s + 16);
    if (le32(s) != DKSH_MAGIC || le32(s + 4) != sizeof(DkshHeader) || le32(s + 20) != 1 ||
        program != sizeof(DkshHeader) || control < 256 || control > blob->size ||
        !code || (control & 255) || (code & 255) || code != blob->size - control ||
        sizeof(DkshProgramHeader) > control - program)
        return 0;

    const auto* p = s + program;
    const uint32_t entry = le32(p + 4), gprs = le32(p + 8);
    const uint32_t cbuf = le32(p + 12), cbufsize = le32(p + 16);
    if (le32(p) != unsigned(stage) || entry != 128 - sizeof(NvShaderHeader) ||
        code <= 128 || gprs < 4 || gprs > 255)
        return 0;
    if (cbufsize ? ((cbuf & 255) || cbuf < 256 || cbuf >= code || cbufsize > code - cbuf)
                 : (cbuf != 0))
        return 0;
    if (stage == SCRAP_UAM_VERTEX) {
        const uint32_t alt = le32(p + 24), altgprs = le32(p + 28);
        if ((alt == 0) != (altgprs == 0) ||
            (alt && ((alt & 7) || alt < entry || alt >= (cbufsize ? cbuf : code) || altgprs > 255)))
            return 0;
    }
    return 1;
}
