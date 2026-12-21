# Generate from local inputs only. Never put disc data in the source tree.
set(profile_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/switch/profiles")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    tools/switch_profiles.py tools/scene_catalog.py tools/room_geometry.py tools/switch_identity.py
    config/scrapland/scene_overrides.json original/Default.xbe original/Data.packed
    original/UDATA/454c0001/TitleImage.xbx runtime/xboxrecomp/src/nv2a_gl/gl_vsh.c
    src/platform/switch/nv2a_depth.vert tools/prepare_deko_replay.py)
foreach(unit 42 43 44 46)
    if(unit EQUAL 42)
        set(input "${triangle_copy}")
    else()
        set(input "${SCRAP_SWITCH_C}/recomp_00${unit}.c")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    endif()
    list(FIND SCRAP_SWITCH_GAME_SOURCES "${input}" idx)
    if(idx LESS 0)
        message(FATAL_ERROR "Missing profile input for unit ${unit}")
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/profile_${unit}.c")
    list(REMOVE_AT SCRAP_SWITCH_GAME_SOURCES ${idx})
    list(INSERT SCRAP_SWITCH_GAME_SOURCES ${idx} "${output}")
    set_property(SOURCE "${output}" APPEND PROPERTY INCLUDE_DIRECTORIES
        "${CMAKE_CURRENT_BINARY_DIR}" "${profile_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/switch")
    if(unit EQUAL 42 OR unit EQUAL 44)
        set_property(SOURCE "${output}" APPEND PROPERTY COMPILE_OPTIONS
            -include "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/switch/guest_fast.h")
    endif()
endforeach()
file(RELATIVE_PATH build_rel "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
file(RELATIVE_PATH strict_rel "${CMAKE_CURRENT_SOURCE_DIR}" "${SCRAP_SWITCH_C}")
execute_process(COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/.venv/Scripts/python.exe" -B
    tools/switch_profiles.py "${build_rel}" "${strict_rel}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
