include("${CMAKE_CURRENT_LIST_DIR}/RealDsp.cmake")

set(SCRAP_GENERATED_DIR "" CACHE STRING "Generated image directory with c/ and switch-strict/")
cmake_path(ABSOLUTE_PATH SCRAP_GENERATED_DIR BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
if(NOT EXISTS "${SCRAP_GENERATED_DIR}/switch-strict/manifest.json")
    message(FATAL_ERROR "Run tools/workspace.ps1 build-game-switch")
endif()
set(SCRAP_SWITCH_C "${SCRAP_GENERATED_DIR}/switch-strict/c")
file(READ "${SCRAP_GENERATED_DIR}/codegen-manifest.json" SCRAP_CODEGEN_MANIFEST)
string(JSON SCRAP_FILE_COUNT LENGTH "${SCRAP_CODEGEN_MANIFEST}" files)
math(EXPR SCRAP_LAST_FILE "${SCRAP_FILE_COUNT} - 1")
foreach(index RANGE ${SCRAP_LAST_FILE})
    string(JSON source MEMBER "${SCRAP_CODEGEN_MANIFEST}" files ${index})
    if(source MATCHES "^recomp_.*[.]c$" AND NOT source STREQUAL "recomp_stubs_unresolved.c")
        list(APPEND SCRAP_SWITCH_GAME_SOURCES "${SCRAP_SWITCH_C}/${source}")
    endif()
endforeach()
if(NOT SCRAP_SWITCH_GAME_SOURCES)
    message(FATAL_ERROR "No generated Scrapland sources")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/SwitchSkinning.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/SwitchGuestFast.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/SwitchProfiles.cmake")

function(scrap_switch_embed_shader name source stage)
    set(shader "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/switch/${source}")
    set(object "${CMAKE_CURRENT_BINARY_DIR}/${name}.o")
    set(compiler "${_dkp_posix}/tools/bin/uam.exe")
    add_custom_command(OUTPUT "${object}"
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/${name}.dksh"
        COMMAND "${compiler}" -s "${stage}" -o "${name}.dksh" "${shader}"
        COMMAND "${CMAKE_OBJCOPY}" -I binary -O elf64-littleaarch64 -B aarch64
            --rename-section .data=.rodata,alloc,load,readonly,data,contents
            "${name}.dksh" "${object}"
        DEPENDS "${shader}" "${compiler}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        VERBATIM)
    set_source_files_properties("${object}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
    set("${name}_object" "${object}" PARENT_SCOPE)
endfunction()
scrap_switch_embed_shader(nv2a_depth_vert nv2a_depth.vert vert)
scrap_switch_embed_shader(skinning_comp skinning.comp comp)

add_executable(scrapcomp_switch
    src/platform/switch/main.c
    src/platform/switch/profiles/panel.c
    src/platform/switch/profiles/adaptive.c
    src/platform/switch/matrix.c
    src/platform/switch/diagnostics.c
    src/platform/switch/sd_diagnostics.c
    src/platform/switch/fps_overlay.c
    src/platform/switch/hitch_trace.c
    src/platform/switch/nv2a_capture.c
    src/platform/switch/nv2a_deko.c
    src/platform/switch/skinning_gpu.c
    src/runtime/nv2a_deko_shader.c
    src/runtime/io_ports.c
    src/runtime/cache.c
    src/runtime/cpu_identity.c
    src/runtime/d3d_hooks.c
    src/runtime/pvideo.c
    "${nv2a_depth_vert_object}"
    "${skinning_comp_object}"
    "${SCRAP_GENERATED_DIR}/switch-strict/unresolved.c"
    ${SCRAP_SWITCH_GAME_SOURCES})
set_property(SOURCE ${SCRAP_SWITCH_GAME_SOURCES} APPEND PROPERTY
    COMPILE_OPTIONS -fno-strict-aliasing -fwrapv -ffp-contract=off)
set_property(SOURCE src/platform/switch/matrix.c src/platform/switch/skinning_gpu.c
    APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=off)
set(SCRAP_XMV_MMX_SOURCE_COUNT 0)
foreach(source IN LISTS SCRAP_SWITCH_GAME_SOURCES)
    file(STRINGS "${source}" SCRAP_XMV_TRANSFORM
        LIMIT_COUNT 1 REGEX "^void sub_00311A81\\(void\\)")
    if(SCRAP_XMV_TRANSFORM)
        set_property(SOURCE "${source}" APPEND PROPERTY COMPILE_DEFINITIONS RECOMP_XMV_NEON)
        math(EXPR SCRAP_XMV_MMX_SOURCE_COUNT "${SCRAP_XMV_MMX_SOURCE_COUNT} + 1")
    endif()
endforeach()
if(NOT SCRAP_XMV_MMX_SOURCE_COUNT EQUAL 1)
    message(FATAL_ERROR "Expected exactly one generated XMV MMX transform translation unit")
endif()
option(SCRAP_SWITCH_TRACE_XPP "Trace the Scrapland USB completion and error paths" OFF)
if(SCRAP_SWITCH_TRACE_XPP)
    set_property(SOURCE "${SCRAP_SWITCH_C}/recomp_0083.c" "${SCRAP_SWITCH_C}/recomp_0084.c"
        APPEND PROPERTY COMPILE_OPTIONS -finstrument-functions
            -finstrument-functions-exclude-file-list=recomp_types.h,recomp_funcs.h)
    set_property(SOURCE src/platform/switch/diagnostics.c APPEND PROPERTY
        COMPILE_DEFINITIONS SCRAP_SWITCH_TRACE_XPP)
endif()
target_include_directories(scrapcomp_switch PRIVATE
    "${SCRAP_GENERATED_DIR}/switch-strict" "${SCRAP_SWITCH_C}" "${XR}/src/nv2a_gl")
set_property(SOURCE src/platform/switch/main.c APPEND PROPERTY INCLUDE_DIRECTORIES "${XR}/src/apu")
target_link_options(scrapcomp_switch PRIVATE "-Wl,-Map,${CMAKE_BINARY_DIR}/scrapcomp_switch.map"
    "-Wl,--wrap=exit" "-Wl,--wrap=xbox_NtReadFile" "-Wl,--wrap=nv2a_pb_scan"
    "-Wl,--wrap=nv2a_pb_flip_retired"
    "-Wl,--wrap=sub_002D2342" "-Wl,--wrap=sub_002A6100"
    "-Wl,--wrap=WaitForSingleObject" "-Wl,--wrap=WaitForMultipleObjects"
    "-Wl,--wrap=SleepConditionVariableCS" "-Wl,--wrap=sub_002AAFA0")
target_link_libraries(scrapcomp_switch PRIVATE xboxrecomp EGL glapi drm_nouveau deko3dd nx m)
option(SCRAP_SWITCH_RUNTIME_UAM "Link the synchronous deko3d UAM resolver" ON)
if(SCRAP_SWITCH_RUNTIME_UAM)
    # The pinned CPU compiler and bridge are prelinked into one object with
    # local Mesa symbols. Existing SDL2/Mesa stays isolated for the legacy
    # diagnostic renderer and audio linkage; UAM does not resolve into it.
    set(SCRAP_UAM_RUNTIME_OBJECT "" CACHE STRING "Path to verified uam-runtime.o")
    # RTK is a native Windows process, so MSYS may convert the argument
    # to drive form before the POSIX CMake sees it.
    if(SCRAP_UAM_RUNTIME_OBJECT)
        execute_process(COMMAND cygpath -u "${SCRAP_UAM_RUNTIME_OBJECT}"
            OUTPUT_VARIABLE scrap_uam_object OUTPUT_STRIP_TRAILING_WHITESPACE
            COMMAND_ERROR_IS_FATAL ANY)
    endif()
    if(NOT IS_ABSOLUTE "${scrap_uam_object}" OR NOT EXISTS "${scrap_uam_object}")
        message(FATAL_ERROR "Prepare UAM with tools/uam/build.py and pass SCRAP_UAM_RUNTIME_OBJECT")
    endif()
    set_source_files_properties("${scrap_uam_object}" PROPERTIES EXTERNAL_OBJECT TRUE)
    include("${CMAKE_CURRENT_LIST_DIR}/UamCacheIdentity.cmake")
    execute_process(COMMAND cygpath -u "$ENV{DEVKITPRO}"
        OUTPUT_VARIABLE scrap_uam_dkp OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    scrap_uam_cache_identity("${CMAKE_CURRENT_BINARY_DIR}/scrap_uam_cache_identity.h"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${scrap_uam_dkp}" "${scrap_uam_object}")
    set_property(SOURCE src/platform/switch/nv2a_deko_uam.c APPEND PROPERTY
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_options(scrapcomp_switch PRIVATE "-Wl,--wrap=deko_uam_disk_write")
    target_sources(scrapcomp_switch PRIVATE src/platform/switch/sd_cache_policy.c src/runtime/nv2a_deko_glsl.c
        src/platform/switch/nv2a_deko_uam.c src/platform/switch/nv2a_deko_uam_disk.c
        src/platform/switch/uam_compile_notice.c
        "${scrap_uam_object}")
    set_property(SOURCE src/platform/switch/main.c src/platform/switch/nv2a_deko.c
        APPEND PROPERTY COMPILE_DEFINITIONS SCRAP_SWITCH_RUNTIME_UAM=1)
    option(SCRAP_SWITCH_UAM_ABC "Build an isolated legacy/cold/warm benchmark candidate" OFF)
    if(SCRAP_SWITCH_UAM_ABC)
        set_property(SOURCE src/platform/switch/main.c src/platform/switch/nv2a_deko.c
            APPEND PROPERTY COMPILE_DEFINITIONS SCRAP_UAM_ABC=1)
    endif()
    set_property(TARGET scrapcomp_switch PROPERTY LINKER_LANGUAGE CXX)
endif()

option(SCRAP_SWITCH_NATIVE_XMV "Use the native WMV2 codec for Scrapland XMV playback" OFF)
if(SCRAP_SWITCH_NATIVE_XMV)
    execute_process(COMMAND cygpath -u "$ENV{DEVKITPRO}"
        OUTPUT_VARIABLE SCRAP_XMV_DKP OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    target_sources(scrapcomp_switch PRIVATE src/platform/switch/xmv_native.c)
    set_property(SOURCE src/runtime/d3d_hooks.c APPEND PROPERTY
        COMPILE_DEFINITIONS SCRAP_SWITCH_NATIVE_XMV=1)
    set_property(SOURCE src/platform/switch/xmv_native.c APPEND PROPERTY
        INCLUDE_DIRECTORIES "${SCRAP_XMV_DKP}/portlibs/switch/include")
    target_link_libraries(scrapcomp_switch PRIVATE avcodec swresample avutil dav1d bz2 z nx m)
endif()
set_property(SOURCE src/platform/switch/nv2a_deko.c APPEND PROPERTY INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/switch/profiles" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_options(scrapcomp_switch PRIVATE
    "-Wl,--wrap=xbox_nx_pad_read,--wrap=padUpdate,--wrap=nv2a_host_frame_presented")
nx_create_nro(scrapcomp_switch NACP "${CMAKE_BINARY_DIR}/scrapcomp_switch.nacp"
    ICON "${CMAKE_BINARY_DIR}/scrapcomp_switch.jpg")
