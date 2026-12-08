# A minimal FFmpeg build for the game's Bink files (sounds, dialogue and movies).
#
# Only the Bink demuxer and the Bink video and Bink audio decoders are enabled.
# FFmpeg is built as shared libraries under the LGPL (no --enable-gpl and no
# nonfree parts), so it can be swapped for another build of the same version.
#
# FFmpeg uses its own configure script, so this needs a POSIX shell and make:
# present on macOS and Linux; on Windows, MSYS2 (see README.md). When they are
# missing, Lapifors builds without Bink support and says so.
#
# Defines the target lapifors::ffmpeg and sets LAPIFORS_HAVE_FFMPEG.

include(ExternalProject)

set(LAPIFORS_FFMPEG_TAG "n9.0.3" CACHE STRING "FFmpeg release tag to build")
set(LAPIFORS_FFMPEG_SOURCE_DIR "" CACHE PATH "Use this FFmpeg source tree instead of downloading one")
# Library major versions of that tag (they name the shared library files).
set(_ff_avutil_major 61)
set(_ff_avcodec_major 63)
set(_ff_avformat_major 63)

set(LAPIFORS_HAVE_FFMPEG OFF)

if(WIN32)
    if(NOT MSVC)
        message(WARNING "Bink support: only MSVC builds are set up on Windows; building without it.")
        return()
    endif()
    find_program(LAPIFORS_FFMPEG_SH NAMES bash.exe PATHS C:/msys64/usr/bin NO_DEFAULT_PATH)
    find_program(LAPIFORS_FFMPEG_MAKE NAMES make.exe PATHS C:/msys64/usr/bin NO_DEFAULT_PATH)
else()
    find_program(LAPIFORS_FFMPEG_SH NAMES sh bash)
    find_program(LAPIFORS_FFMPEG_MAKE NAMES gmake make)
endif()
if(NOT LAPIFORS_FFMPEG_SH OR NOT LAPIFORS_FFMPEG_MAKE)
    message(WARNING "Bink support: FFmpeg needs a POSIX shell and make to build (on Windows: "
                    "MSYS2 in C:/msys64 with 'pacman -S make diffutils'). Building without Bink support.")
    return()
endif()

set(_ff_prefix ${CMAKE_BINARY_DIR}/ffmpeg)
set(_ff_install ${_ff_prefix}/install)

set(_ff_args
    --prefix=${_ff_install}
    --disable-everything
    --disable-programs --disable-doc
    --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample
    --disable-network --disable-autodetect --disable-iconv
    --disable-x86asm
    --enable-shared --disable-static
    --enable-demuxer=bink
    --enable-decoder=bink,binkaudio_rdft,binkaudio_dct)

if(WIN32)
    list(APPEND _ff_args --toolchain=msvc --target-os=win64 --arch=x86_64)
else()
    list(APPEND _ff_args --enable-pic --cc=${CMAKE_C_COMPILER})
endif()
if(APPLE)
    list(APPEND _ff_args --install-name-dir=@rpath)
    if(CMAKE_OSX_ARCHITECTURES)
        list(LENGTH CMAKE_OSX_ARCHITECTURES _ff_arch_count)
        if(_ff_arch_count GREATER 1)
            message(FATAL_ERROR "Bink support: build one architecture at a time (CMAKE_OSX_ARCHITECTURES)")
        endif()
        list(APPEND _ff_args --enable-cross-compile --arch=${CMAKE_OSX_ARCHITECTURES}
             "--extra-cflags=-arch ${CMAKE_OSX_ARCHITECTURES}" "--extra-ldflags=-arch ${CMAKE_OSX_ARCHITECTURES}")
    endif()
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        list(APPEND _ff_args "--extra-cflags=-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}"
             "--extra-ldflags=-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
endif()

# The library files each platform's build produces.
set(_ff_libs avutil avcodec avformat)
set(_ff_byproducts "")
foreach(_lib IN LISTS _ff_libs)
    set(_major ${_ff_${_lib}_major})
    if(WIN32)
        set(_ff_${_lib}_location ${_ff_install}/bin/${_lib}-${_major}.dll)
        set(_ff_${_lib}_implib ${_ff_install}/bin/${_lib}.lib)  # FFmpeg installs it beside the DLL
        list(APPEND _ff_byproducts ${_ff_${_lib}_implib})
    elseif(APPLE)
        set(_ff_${_lib}_location ${_ff_install}/lib/lib${_lib}.${_major}.dylib)
        list(APPEND _ff_byproducts ${_ff_${_lib}_location})
    else()
        set(_ff_${_lib}_location ${_ff_install}/lib/lib${_lib}.so.${_major})
        list(APPEND _ff_byproducts ${_ff_${_lib}_location})
    endif()
endforeach()

# configure and make run in a shell; quote every argument for it.
set(_ff_configure_line "")
foreach(_a IN LISTS _ff_args)
    string(APPEND _ff_configure_line " '${_a}'")
endforeach()

include(ProcessorCount)
ProcessorCount(_ff_jobs)
if(_ff_jobs EQUAL 0)
    set(_ff_jobs 4)
endif()

if(LAPIFORS_FFMPEG_SOURCE_DIR)
    set(_ff_source_args SOURCE_DIR ${LAPIFORS_FFMPEG_SOURCE_DIR} DOWNLOAD_COMMAND "")
else()
    # A shallow clone of the release tag (the same sources as the ffmpeg.org tarball).
    set(_ff_source_args
        GIT_REPOSITORY https://github.com/FFmpeg/FFmpeg.git
        GIT_TAG ${LAPIFORS_FFMPEG_TAG}
        GIT_SHALLOW TRUE
        GIT_PROGRESS FALSE
        UPDATE_DISCONNECTED TRUE)
endif()

if(WIN32)
    # MSYS2's bash, keeping the MSVC environment (cl, link, lib) on PATH.
    set(_ff_shell ${CMAKE_COMMAND} -E env MSYS2_PATH_TYPE=inherit CHERE_INVOKING=1 ${LAPIFORS_FFMPEG_SH} -lc)
else()
    set(_ff_shell ${LAPIFORS_FFMPEG_SH} -c)
endif()

ExternalProject_Add(ffmpeg_bink
    ${_ff_source_args}
    PREFIX ${_ff_prefix}
    INSTALL_DIR ${_ff_install}
    CONFIGURE_COMMAND ${_ff_shell} "cd '<BINARY_DIR>' && '<SOURCE_DIR>/configure'${_ff_configure_line}"
    BUILD_COMMAND ${_ff_shell} "cd '<BINARY_DIR>' && '${LAPIFORS_FFMPEG_MAKE}' -j${_ff_jobs}"
    INSTALL_COMMAND ${_ff_shell} "cd '<BINARY_DIR>' && '${LAPIFORS_FFMPEG_MAKE}' install"
    BUILD_BYPRODUCTS ${_ff_byproducts}
    LOG_CONFIGURE TRUE LOG_BUILD TRUE LOG_INSTALL TRUE LOG_OUTPUT_ON_FAILURE TRUE)

file(MAKE_DIRECTORY ${_ff_install}/include)
add_library(lapifors_ffmpeg INTERFACE)
add_library(lapifors::ffmpeg ALIAS lapifors_ffmpeg)
target_include_directories(lapifors_ffmpeg SYSTEM INTERFACE ${_ff_install}/include)
foreach(_lib IN LISTS _ff_libs)
    add_library(lapifors_ff_${_lib} SHARED IMPORTED GLOBAL)
    set_target_properties(lapifors_ff_${_lib} PROPERTIES IMPORTED_LOCATION ${_ff_${_lib}_location})
    if(WIN32)
        set_target_properties(lapifors_ff_${_lib} PROPERTIES IMPORTED_IMPLIB ${_ff_${_lib}_implib})
    endif()
    add_dependencies(lapifors_ff_${_lib} ffmpeg_bink)
    target_link_libraries(lapifors_ffmpeg INTERFACE lapifors_ff_${_lib})
endforeach()

# Where the shared libraries are, for the build tree's run path (macOS needs it set:
# FFmpeg's install names are @rpath/...).
set(LAPIFORS_FFMPEG_LIBRARY_DIR ${_ff_install}/lib)

# For packages (cmake/Package.cmake): the shared libraries and the source tree's licence.
set(LAPIFORS_FFMPEG_RUNTIME_FILES "")
foreach(_lib IN LISTS _ff_libs)
    list(APPEND LAPIFORS_FFMPEG_RUNTIME_FILES ${_ff_${_lib}_location})
endforeach()
ExternalProject_Get_Property(ffmpeg_bink SOURCE_DIR)
set(LAPIFORS_FFMPEG_LICENSE ${SOURCE_DIR}/COPYING.LGPLv2.1)

set(LAPIFORS_HAVE_FFMPEG ON)
message(STATUS "Bink support: FFmpeg ${LAPIFORS_FFMPEG_TAG} (Bink parts only, LGPL, shared)")
