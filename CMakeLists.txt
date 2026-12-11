cmake_minimum_required(VERSION 3.24)

project(Lapifors
    VERSION 0.1.0
    DESCRIPTION "Native cross-platform reimplementation of the Harry Potter and the Prisoner of Azkaban PC engine"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(lapifors_warnings INTERFACE)
if(MSVC)
    target_compile_options(lapifors_warnings INTERFACE /W4 /permissive- /utf-8)
else()
    target_compile_options(lapifors_warnings INTERFACE -Wall -Wextra -Wpedantic)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# miniz (MIT): inflate and CRC-32 for reading the game's ZIP archives.
FetchContent_Declare(miniz
    URL https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip
    URL_HASH SHA256=ada38db0b703a56d3dd6d57bf84a9c5d664921d870d8fea4db153979fb5332c5
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(miniz)  # no CMakeLists.txt in the archive: this only downloads it
add_library(lapifors_miniz STATIC ${miniz_SOURCE_DIR}/miniz.c)
target_include_directories(lapifors_miniz SYSTEM PUBLIC ${miniz_SOURCE_DIR})
target_compile_definitions(lapifors_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_TIME)

# stb_vorbis (public domain / MIT): decodes the game's Ogg Vorbis music.
FetchContent_Declare(stb_vorbis
    URL https://raw.githubusercontent.com/nothings/stb/6b5799bae8a1fe3792691ef4b72ae26434c3e799/stb_vorbis.c
    URL_HASH SHA256=97a8febc738e6a29fafc8d8bc557c7f17ad3db7ba6544485f59395cc6008b764
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_MakeAvailable(stb_vorbis)
add_library(lapifors_stb_vorbis STATIC ${stb_vorbis_SOURCE_DIR}/stb_vorbis.c)
set_source_files_properties(${stb_vorbis_SOURCE_DIR}/stb_vorbis.c PROPERTIES LANGUAGE C)
target_compile_definitions(lapifors_stb_vorbis PRIVATE STB_VORBIS_NO_STDIO)
target_include_directories(lapifors_stb_vorbis SYSTEM PUBLIC ${stb_vorbis_SOURCE_DIR})

option(LAPIFORS_VIEWER "Build the windowed tools (needs SDL3, downloaded and built automatically)" ON)
if(LAPIFORS_VIEWER)
    # SDL3 (zlib license): windows, input, rendering.
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.14/SDL3-3.4.14.tar.gz
        URL_HASH SHA256=30d4aa2b3037718142b32dffd4e72f917ebb6cc5227150e7bb9c45efb2153aeb
        DOWNLOAD_EXTRACT_TIMESTAMP ON
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(SDL3)
endif()

option(LAPIFORS_BINK "Decode Bink sounds and movies (builds a minimal FFmpeg)" ON)
set(LAPIFORS_HAVE_FFMPEG OFF)
if(LAPIFORS_BINK)
    include(cmake/FFmpegBink.cmake)
endif()

configure_file(src/app/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/lapifors/version.h @ONLY)

add_library(lapifors_core STATIC
    src/import/byte_source.cpp
    src/import/disc_image.cpp
    src/import/iso9660.cpp
    src/import/zip_reader.cpp
    src/import/importer.cpp
    src/media/bink.cpp
    src/media/mixer.cpp
    src/media/ogg.cpp
    src/media/wav.cpp
    src/platform/paths.cpp
    src/platform/png.cpp
    src/render/math.cpp
    src/scene/level_scene.cpp
    src/scene/actor_mesh.cpp
    src/scene/soft_raster.cpp
    src/scene/static_mesh_parts.cpp
    src/unreal/archive.cpp
    src/unreal/font.cpp
    src/unreal/ini.cpp
    src/unreal/fire_texture.cpp
    src/unreal/material.cpp
    src/unreal/model.cpp
    src/unreal/bsp_trace.cpp
    src/unreal/tri_collision.cpp
    src/unreal/package.cpp
    src/unreal/package_set.cpp
    src/unreal/properties.cpp
    src/unreal/pose.cpp
    src/unreal/script.cpp
    src/unreal/skeletal.cpp
    src/unreal/sound.cpp
    src/unreal/static_mesh.cpp
    src/unreal/terrain.cpp
    src/unreal/texture.cpp
    src/vm/canvas.cpp
    src/vm/decompile.cpp
    src/vm/game_engine.cpp
    src/vm/frame_blend.cpp
    src/vm/enhanced_options.cpp
    src/vm/captions.cpp
    src/vm/quick_save.cpp
    src/vm/dev_menu.cpp
    src/vm/gui.cpp
    src/vm/interpreter.cpp
    src/vm/names.cpp
    src/vm/raster.cpp
    src/vm/natives_core.cpp
    src/vm/navigation.cpp
    src/vm/particles.cpp
    src/vm/fluid.cpp
    src/vm/save_game.cpp
    src/vm/runtime.cpp
    src/vm/sound_system.cpp
    src/vm/world.cpp
    src/vm/mover.cpp
    src/vm/traces.cpp
    src/vm/volumes.cpp
    src/vm/bones.cpp)
target_include_directories(lapifors_core PUBLIC src)
target_link_libraries(lapifors_core PUBLIC lapifors_miniz PRIVATE lapifors_stb_vorbis lapifors_warnings)
if(LAPIFORS_HAVE_FFMPEG)
    target_compile_definitions(lapifors_core PRIVATE LAPIFORS_HAVE_FFMPEG)
    target_link_libraries(lapifors_core PUBLIC lapifors::ffmpeg)
endif()

add_executable(lapifors src/app/main.cpp src/app/import_command.cpp src/app/pkg_command.cpp src/app/tex_command.cpp src/app/mesh_command.cpp
    src/app/sound_command.cpp
    src/app/movie_command.cpp
    src/app/script_command.cpp
    src/app/vm_command.cpp
    src/app/level_command.cpp)
target_include_directories(lapifors PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated src)
target_link_libraries(lapifors PRIVATE lapifors_core lapifors_warnings)
if(LAPIFORS_VIEWER)
    add_library(lapifors_render STATIC src/render/renderer.cpp)
    target_include_directories(lapifors_render PUBLIC src)
    target_link_libraries(lapifors_render PUBLIC SDL3::SDL3-static PRIVATE lapifors_warnings)
    option(LAPIFORS_DXIL "Windows: Direct3D 12 shaders (compiled with the Windows SDK's dxc)" ON)
    if(WIN32 AND LAPIFORS_DXIL)
        include(cmake/Dxil.cmake)
        lapifors_add_dxil(lapifors_render)
    endif()
    target_sources(lapifors PRIVATE src/app/view_command.cpp src/app/fly_command.cpp src/app/run_command.cpp)
    target_link_libraries(lapifors PRIVATE lapifors_render)
    target_compile_definitions(lapifors PRIVATE LAPIFORS_HAVE_VIEWER)
    target_link_libraries(lapifors PRIVATE SDL3::SDL3-static)
    include(cmake/Launcher.cmake)
endif()

if(LAPIFORS_HAVE_FFMPEG AND NOT WIN32)
    set_property(TARGET lapifors APPEND PROPERTY BUILD_RPATH ${LAPIFORS_FFMPEG_LIBRARY_DIR})
endif()
if(WIN32 AND LAPIFORS_HAVE_FFMPEG)
    # Put FFmpeg's DLLs next to lapifors.exe.
    add_custom_command(TARGET lapifors POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:lapifors> $<TARGET_FILE_DIR:lapifors>
        COMMAND_EXPAND_LISTS)
endif()

include(cmake/Package.cmake)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
