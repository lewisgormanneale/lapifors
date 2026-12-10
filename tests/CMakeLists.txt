add_test(NAME cli_version COMMAND lapifors --version)
set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "lapifors [0-9]+\\.[0-9]+\\.[0-9]+")

add_test(NAME cli_help COMMAND lapifors --help)
set_tests_properties(cli_help PROPERTIES PASS_REGULAR_EXPRESSION "import")

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME game_file_guard
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_game_file_guard.py
                ${PROJECT_SOURCE_DIR}/tools/check_no_game_files.py)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME import_end_to_end
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_import.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME pkg_inspector
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_pkg.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME tex_decoder
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_tex.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME static_meshes
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_mesh.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME sounds
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_sound.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME skeletal
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_skeletal.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME levels
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_level.py $<TARGET_FILE:lapifors>)
endif()

add_executable(test_fire_texture test_fire_texture.cpp)
target_link_libraries(test_fire_texture PRIVATE lapifors_core lapifors_warnings)
add_test(NAME fire_texture COMMAND test_fire_texture)
if(LAPIFORS_HAVE_FFMPEG AND NOT WIN32)
    set_property(TARGET test_fire_texture APPEND PROPERTY BUILD_RPATH ${LAPIFORS_FFMPEG_LIBRARY_DIR})
endif()

if(Python3_Interpreter_FOUND AND LAPIFORS_VIEWER)
    add_test(NAME renderer
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_render.py $<TARGET_FILE:lapifors>)
    set_tests_properties(renderer PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME scripts
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_script.py $<TARGET_FILE:lapifors>)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME vm
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_vm.py $<TARGET_FILE:lapifors>)
endif()

add_executable(test_audio_mix test_audio_mix.cpp)
target_link_libraries(test_audio_mix PRIVATE lapifors_core lapifors_warnings)
add_test(NAME audio_mix COMMAND test_audio_mix)
if(LAPIFORS_HAVE_FFMPEG AND NOT WIN32)
    # lapifors_core links FFmpeg's shared libraries; find them as lapifors does.
    set_property(TARGET test_audio_mix APPEND PROPERTY BUILD_RPATH ${LAPIFORS_FFMPEG_LIBRARY_DIR})
endif()

add_executable(test_ini_settings test_ini_settings.cpp)
target_link_libraries(test_ini_settings PRIVATE lapifors_core lapifors_warnings)
add_test(NAME ini_settings COMMAND test_ini_settings)
if(LAPIFORS_HAVE_FFMPEG AND NOT WIN32)
    set_property(TARGET test_ini_settings APPEND PROPERTY BUILD_RPATH ${LAPIFORS_FFMPEG_LIBRARY_DIR})
endif()

add_executable(test_particle_quads test_particle_quads.cpp)
target_link_libraries(test_particle_quads PRIVATE lapifors_core lapifors_warnings)
add_test(NAME particle_quads COMMAND test_particle_quads)
if(LAPIFORS_HAVE_FFMPEG AND NOT WIN32)
    set_property(TARGET test_particle_quads APPEND PROPERTY BUILD_RPATH ${LAPIFORS_FFMPEG_LIBRARY_DIR})
endif()

if(Python3_Interpreter_FOUND AND LAPIFORS_VIEWER)
    add_test(NAME launcher
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_launcher.py $<TARGET_FILE:lapifors> ${LAPIFORS_ICON_DIR})
endif()

if(Python3_Interpreter_FOUND)
    # The verification harness (docs/VERIFICATION.md) without game data.
    add_test(NAME verify_harness
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_verify.py)
endif()
