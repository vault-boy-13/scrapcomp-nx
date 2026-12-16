set(skinning_source "${SCRAP_SWITCH_C}/recomp_0050.c")
if(NOT skinning_source IN_LIST SCRAP_SWITCH_GAME_SOURCES)
    return()
endif()

# Keep the emitted source and its manifest intact. Only the Switch target
# compiles this copy, and only for the verified version of the guest routine.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${skinning_source}")
file(READ "${skinning_source}" skinning_unit)
string(REPLACE "\r\n" "\n" skinning_unit "${skinning_unit}")
set(skinning_function "void sub_00242540(void)\n{")
string(FIND "${skinning_unit}" "${skinning_function}" skinning_start)
if(skinning_start EQUAL -1)
    return()
endif()
string(SUBSTRING "${skinning_unit}" ${skinning_start} -1 skinning_tail)
string(FIND "${skinning_tail}" "\n}\n" skinning_end)
math(EXPR skinning_length "${skinning_end} + 3")
string(SUBSTRING "${skinning_tail}" 0 ${skinning_length} skinning_body)
string(SHA256 skinning_hash "${skinning_body}")
if(NOT skinning_hash STREQUAL "42a19b98a5999ddd20d3b2799b13b1613d784ca690617f384241ed82dc83c274")
    message(STATUS "Using generated skinning for the changed guest routine")
    return()
endif()

set(skinning_entry "    ebp = ecx + 4;\n    /* nop */\n\nloc_00242790: ;")
string(REPLACE "${skinning_entry}" "#include \"skinning_guest.inc\"\n${skinning_entry}"
    skinning_specialized "${skinning_body}")
string(REPLACE "${skinning_function}" "${skinning_function}\n    uint32_t skin_draw_payload = 0;"
    skinning_specialized "${skinning_specialized}")
string(REPLACE "loc_002426E0: ;" "loc_002426E0: ;\n#include \"skinning_mesh.inc\""
    skinning_specialized "${skinning_specialized}")
string(REPLACE "    PUSH32(esp, 5);\n    PUSH32(esp, 0x00242AB0u)"
    "    PUSH32(esp, 5u | skin_draw_payload);\n    PUSH32(esp, 0x00242AB0u)"
    skinning_specialized "${skinning_specialized}")
set(skinning_copy "${CMAKE_CURRENT_BINARY_DIR}/recomp_0050_skinning.c")
string(REPLACE "${skinning_body}"
    "#include \"skinning.h\"\n#include \"skinning_gpu.h\"\nvolatile bool scrap_native_skinning = true;\n${skinning_specialized}"
    skinning_unit "${skinning_unit}")
include("${CMAKE_CURRENT_LIST_DIR}/SwitchVertexStreams.cmake")
file(CONFIGURE OUTPUT "${skinning_copy}" CONTENT "@skinning_unit@" @ONLY)
list(REMOVE_ITEM SCRAP_SWITCH_GAME_SOURCES "${skinning_source}")
list(APPEND SCRAP_SWITCH_GAME_SOURCES "${skinning_copy}")
set_property(SOURCE "${skinning_copy}" APPEND PROPERTY INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/switch")
