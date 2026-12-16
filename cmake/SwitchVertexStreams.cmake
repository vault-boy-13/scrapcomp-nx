# The 32-byte dynamic VB is shared by the CPU and GPU paths. Keep the
# per-mesh bound and original blocking Lock on wrap. Only the append
# window grows. Optional second XDK resource has its own busy token and Lock.
file(SHA256 "${skinning_source}" stream_sha)
if(stream_sha STREQUAL "7a96d108790546b86c5a91ba83cf05e722be93af5dd6bca6125133c677f3db8e")
    string(REPLACE "void sub_00241E80(void)"
        "extern volatile _Bool scrap_vb_trace;
extern void scrap_vb_begin(unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned);
extern void scrap_vb_end(unsigned);
volatile _Bool scrap_streaming = 1;
volatile _Bool scrap_vb_rotate = 0;
volatile unsigned scrap_vb_rotations;
static unsigned spare_vb;
static unsigned scrap_stream_capacity = 4096, scrap_fx_capacity = 2048;
enum { STREAM_SMALL = 4096, STREAM_LARGE = 32768, STREAM_STRIDE = 32 };
void sub_00241E80(void)" skinning_unit "${skinning_unit}")
    string(REPLACE "void sub_002440C0(void)\n{" "void sub_002440C0(void)\n{
    unsigned primary_vb = 0;" skinning_unit "${skinning_unit}")
    string(REPLACE "loc_00244128: ;\n    PUSH32(esp, 0x20000);"
        "loc_00244128: ;\n    scrap_stream_capacity = STREAM_LARGE;
stream_retry: ;
    PUSH32(esp, scrap_stream_capacity * STREAM_STRIDE);" skinning_unit "${skinning_unit}")
    string(REPLACE "loc_0024413C: ;"
        "loc_0024413C: ;
    if (primary_vb) {
        spare_vb = eax;
        eax = primary_vb;
        primary_vb = 0;
    } else if (eax && scrap_vb_rotate && scrap_stream_capacity == STREAM_LARGE) {
        primary_vb = eax;
        goto stream_retry;
    } else if (!eax && scrap_stream_capacity == STREAM_LARGE) {
        scrap_stream_capacity = STREAM_SMALL;
        goto stream_retry;
    }" skinning_unit "${skinning_unit}")
    # Release both guest resources through the existing XDK call on shutdown and reset.
    string(REPLACE "loc_002440A4: ;" "loc_002440A4: ;
    if (spare_vb) { eax = spare_vb; spare_vb = 0; goto loc_0024409E; }" skinning_unit "${skinning_unit}")
    string(REPLACE "loc_0024411E: ;" "loc_0024411E: ;
    if (spare_vb) { eax = spare_vb; spare_vb = 0; goto loc_00244118; }" skinning_unit "${skinning_unit}")
    string(REPLACE "    if (CMP_LE(_fas, _fbs)) goto loc_00241ED0;"
        "    if (scrap_streaming) _fbs = (int32_t)scrap_stream_capacity;
    if (!CMP_LE(_fas,_fbs) && scrap_streaming && scrap_vb_rotate && spare_vb &&
        edx && edx != spare_vb && scrap_stream_capacity == STREAM_LARGE) {
        MEM32(0x438FEC) = spare_vb;
        spare_vb = edx;
        edx = MEM32(0x438FEC);
        ++scrap_vb_rotations;
    }
    if (scrap_vb_trace) {
        unsigned dev = MEM32(0x2B5AD8), sem = MEM32(dev+0x30);
        scrap_vb_begin(edx, MEM32(edx+4), CMP_LE(_fas,_fbs) ? eax : 0, ecx-eax,
            CMP_LE(_fas,_fbs) ? 0 : (MEM32(edx)&0x780000 ? MEM32(dev+0x2c) : MEM32(edx+8)),
            sem, !CMP_LE(_fas,_fbs));
    }
    if (CMP_LE(_fas, _fbs)) goto loc_00241ED0;" skinning_unit "${skinning_unit}")
    foreach(addr IN ITEMS 00241EC7 00241EDE)
        string(REPLACE "loc_${addr}: ;" "loc_${addr}: ;
    if (scrap_vb_trace) scrap_vb_end(eax);" skinning_unit "${skinning_unit}")
    endforeach()
    # 28-byte sequential stream. Preserve the forced-reset branch at 242D79.
    string(REPLACE "loc_00242E70: ;\n    PUSH32(esp, 0xE000);"
        "loc_00242E70: ;
    scrap_fx_capacity = 16384;
fx_retry: ;
    PUSH32(esp, scrap_fx_capacity * 28);" skinning_unit "${skinning_unit}")
    string(REPLACE "loc_00242E7A: ;"
        "loc_00242E7A: ;
    if (!eax && scrap_fx_capacity > 2048) {
        scrap_fx_capacity = 2048;
        goto fx_retry;
    }" skinning_unit "${skinning_unit}")
    string(REPLACE "    if (CMP_LE(_fas, _fbs)) goto loc_00242DB0;"
        "    if (scrap_streaming) _fbs = (int32_t)scrap_fx_capacity;
    if (CMP_LE(_fas, _fbs)) goto loc_00242DB0;" skinning_unit "${skinning_unit}")
    # The other 28-byte producer uses indices local to a single 4096-vertex
    # page. Rotate pages per pass, changing the write pointer and BaseVertex
    # together. Only the first lock of a fresh nonzero page may append.
    set(paged_src "${SCRAP_SWITCH_C}/recomp_0048.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${paged_src}")
    file(SHA256 "${paged_src}" paged_sha)
    if(paged_sha STREQUAL "40572a7c2aab6f7cb2498407b2b3023ab8ee45bc9e66b63aa056cc35f2001d89")
        file(READ "${paged_src}" paged)
        string(REPLACE "void sub_002286D0(void)"
            "extern volatile _Bool scrap_streaming;
static unsigned scrap_pages = 1, next_page;
void sub_002286D0(void)" paged "${paged}")
        string(REPLACE "    PUSH32(esp, 0x1C000);\n    PUSH32(esp, 0x002286E1u);"
            "    scrap_pages = 4;
    next_page = 0;
page_retry: ;
    PUSH32(esp, 0x1C000 * scrap_pages);
    PUSH32(esp, 0x002286E1u);" paged "${paged}")
        string(REPLACE "loc_002286E1: ;" "loc_002286E1: ;
    if (!eax && scrap_pages > 1) { scrap_pages = 1; goto page_retry; }" paged "${paged}")
        string(REPLACE "void sub_0022C4C0(void)\n{"
            "void sub_0022C4C0(void)\n{
    unsigned page = 0, first_lock = 1;
    const _Bool rotate = scrap_streaming && scrap_pages == 4;" paged "${paged}")
        string(REPLACE "loc_0022C50B: ;\n    ecx = MEM32(0x42CC8C);\n    PUSH32(esp, esi);"
            "loc_0022C50B: ;
    if (rotate) page = next_page;
    else next_page = 0;
    ecx = MEM32(0x42CC8C);
    PUSH32(esp, esi + page * 4096);" paged "${paged}")
        string(REPLACE "loc_0022C73A: ;\n    edx = MEM32(0x42CBFC);\n    PUSH32(esp, eax);"
            "loc_0022C73A: ;
    edx = MEM32(0x42CBFC);
    PUSH32(esp, (page && first_lock) ? 0x20 : eax);
    if (first_lock && rotate)
        next_page = (page + 1) & 3;
    first_lock = 0;" paged "${paged}")
        foreach(addr IN ITEMS 0022C62D 0022C75E)
            string(REPLACE "loc_${addr}: ;" "loc_${addr}: ;\n    eax += page * 0x1C000;" paged "${paged}")
        endforeach()
        # Restore the original SetIndices base (esi == 0) on the normal exit.
        string(REPLACE "loc_0022C922: ;" "loc_0022C922: ;
    if (page) MEM32(MEM32(0x2B5AD8) + 0x1C) = 0;" paged "${paged}")
        set(paged_copy "${CMAKE_CURRENT_BINARY_DIR}/recomp_0048_pages.c")
        file(CONFIGURE OUTPUT "${paged_copy}" CONTENT "@paged@" @ONLY)
        list(FIND SCRAP_SWITCH_GAME_SOURCES "${paged_src}" page_pos)
        list(REMOVE_AT SCRAP_SWITCH_GAME_SOURCES ${page_pos})
        list(INSERT SCRAP_SWITCH_GAME_SOURCES ${page_pos} "${paged_copy}")
    endif()
endif()
