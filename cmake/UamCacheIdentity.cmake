# Only runtime-shader compatibility inputs, not the game NRO or build path.
# The same inputs are used by the game and by the isolated resolver probe.
function(scrap_uam_cache_identity output repo dkp uam_object)
    set(files
        "${repo}/config/scrapland/image.json"
        "${repo}/src/runtime/nv2a_deko_shader.h"
        "${repo}/src/runtime/nv2a_deko_shader.c"
        "${repo}/src/runtime/nv2a_deko_glsl.h"
        "${repo}/src/runtime/nv2a_deko_glsl.c"
        "${repo}/runtime/xboxrecomp/src/nv2a_gl/gl_psh.c"
        "${repo}/runtime/xboxrecomp/src/nv2a_gl/gl_psh.h"
        "${repo}/runtime/xboxrecomp/src/nv2a_gl/gl_vsh.c"
        "${repo}/runtime/xboxrecomp/src/nv2a_gl/gl_vsh.h"
        "${repo}/runtime/xboxrecomp/src/nv2a/nv2a_regs.h"
        "${repo}/src/platform/switch/nv2a_deko_program.h"
        "${repo}/src/platform/switch/nv2a_deko_uam.h"
        "${repo}/src/platform/switch/nv2a_deko_uam.c"
        "${repo}/src/platform/switch/nv2a_deko_uam_disk.h"
        "${repo}/src/platform/switch/nv2a_deko_uam_disk.c"
        "${repo}/src/runtime/uam_bridge.h"
        "${repo}/src/runtime/uam_bridge.cpp"
        "${repo}/tools/uam/adapt.py"
        "${repo}/tools/uam/build.py"
        "${uam_object}"
        "${dkp}/libnx/include/deko3d.h"
        "${dkp}/libnx/lib/libdeko3dd.a")
    # Change this binding ABI string if changing runtime uniform/attribute
    # layouts outside the generator or the Program/resolve sources above.
    set(material "scrapcomp-uam-cache-v1|deko-std140-192-alpha|gm107-opt3|")
    foreach(source IN LISTS files)
        if(source MATCHES "/nv2a_deko_uam[.]c$")
            # This exact SD diagnostics guard does not change semantics or DUC1.
            # Exclude it to keep user caches from before opt-in diagnostics warm.
            file(READ "${source}" material_source)
            string(REPLACE [=[    extern bool scrap_diag_reserve_bulk(size_t bytes) __attribute__((weak));
    if (!dir || (scrap_diag_reserve_bulk && !scrap_diag_reserve_bulk(bytes))) return true;
]=] "" material_source "${material_source}")
            string(SHA256 digest "${material_source}")
        else()
            file(SHA256 "${source}" digest)
        endif()
        string(APPEND material "${digest}|")
    endforeach()
    string(SHA256 fingerprint "${material}")
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${files})
    endif()
    # file(GENERATE) preserves timestamp for identical results (configure mode).
    set(contents "#pragma once\n#define SCRAP_UAM_CACHE_BUILD \"${fingerprint}\"\n")
    if(CMAKE_SCRIPT_MODE_FILE)
        file(WRITE "${output}" "${contents}")
    else()
        file(GENERATE OUTPUT "${output}" CONTENT "${contents}")
    endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
    scrap_uam_cache_identity("${SCRAP_UAM_HEADER}" "${SCRAP_REPO}" "${SCRAP_DKP}" "${SCRAP_UAM_OBJECT}")
endif()
