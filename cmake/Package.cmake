# Install rules and CPack settings: `cmake --build build --target package` (or
# `cpack --config build/CPackConfig.cmake`) makes an archive to download and run.
#
#   macOS, Linux:  lapifors-<version>-<system>-<arch>/bin/lapifors, FFmpeg's
#                  libraries in lib/ (found through the run path)
#   Windows:       lapifors-<version>-windows-x64/lapifors.exe with FFmpeg's DLLs
#                  beside it
#
# Each has README, LICENSE, NOTICE and the third-party licences in licenses/.
# No game files: players import their own copy with `lapifors import`.

if(WIN32)
    set(_bin_dir .)
    set(_lib_dir .)
else()
    set(_bin_dir bin)
    set(_lib_dir lib)
    if(APPLE)
        set_target_properties(lapifors PROPERTIES INSTALL_RPATH "@executable_path/../lib")
    else()
        set_target_properties(lapifors PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    endif()
endif()

install(TARGETS lapifors RUNTIME DESTINATION ${_bin_dir})
if(LAPIFORS_HAVE_FFMPEG)
    # FOLLOW_SYMLINK_CHAIN keeps libavutil.so.61 -> libavutil.so.61.x.y as on the build machine.
    install(CODE "file(INSTALL DESTINATION \"\${CMAKE_INSTALL_PREFIX}/${_lib_dir}\" TYPE SHARED_LIBRARY
                       FOLLOW_SYMLINK_CHAIN FILES ${LAPIFORS_FFMPEG_RUNTIME_FILES})")
    install(FILES ${LAPIFORS_FFMPEG_LICENSE} DESTINATION licenses RENAME FFmpeg-LGPL-2.1.txt)
endif()
if(APPLE)
    # CPack strips the binary as it installs it, which breaks the linker's ad-hoc
    # signature that Apple Silicon needs to run anything: sign it again (ad hoc
    # still, no developer identity).
    install(CODE "file(GLOB _signed \"\${CMAKE_INSTALL_PREFIX}/${_bin_dir}/lapifors\" \"\${CMAKE_INSTALL_PREFIX}/${_lib_dir}/*.dylib\")
                  foreach(_f IN LISTS _signed)
                      if(NOT IS_SYMLINK \"\${_f}\")
                          execute_process(COMMAND codesign --force --sign - \"\${_f}\")
                      endif()
                  endforeach()")
endif()
install(FILES README.md LICENSE NOTICE DESTINATION .)
if(LAPIFORS_VIEWER)
    install(FILES ${sdl3_SOURCE_DIR}/LICENSE.txt DESTINATION licenses RENAME SDL3-zlib.txt)
endif()
install(FILES ${miniz_SOURCE_DIR}/LICENSE DESTINATION licenses RENAME miniz-MIT.txt)

string(TOLOWER "${CMAKE_SYSTEM_NAME}" _system)
if(_system STREQUAL "darwin")
    set(_system macos)
endif()
set(_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(_arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
string(TOLOWER "${_arch}" _arch)
if(_arch MATCHES "^(amd64|x86_64)$")
    set(_arch x64)
elseif(_arch MATCHES "^(aarch64|arm64)$")
    set(_arch arm64)
endif()

set(CPACK_PACKAGE_NAME lapifors)
set(CPACK_PACKAGE_VENDOR "Lapifors contributors")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "lapifors-${PROJECT_VERSION}-${_system}-${_arch}")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_STRIP_FILES ON)  # drops the debug info a RelWithDebInfo build carries
if(WIN32)
    set(CPACK_GENERATOR ZIP)
else()
    set(CPACK_GENERATOR TGZ)
endif()
include(CPack)
