# Install rules and CPack settings: `cmake --build build --target package` (or
# `cpack --config build/CPackConfig.cmake`) makes an archive to download and run.
#
#   macOS:    lapifors-<version>-macos-arm64/Lapifors.app (double-click for the
#             launcher; the command line is Lapifors.app/Contents/MacOS/lapifors),
#             FFmpeg's libraries in Contents/Frameworks
#   Linux:    lapifors-<version>-linux-x64/bin/lapifors, FFmpeg's libraries in
#             lib/, the icon and a .desktop file in share/
#   Windows:  lapifors-<version>-windows-x64/lapifors.exe with FFmpeg's DLLs
#             beside it
#
# Each has README, LICENSE, NOTICE and the third-party licences in licenses/.
# No game files: players import their own copy (the launcher asks for it).

if(WIN32)
    set(_bin_dir .)
    set(_lib_dir .)
elseif(APPLE AND LAPIFORS_VIEWER)
    set(_bin_dir Lapifors.app/Contents/MacOS)
    set(_lib_dir Lapifors.app/Contents/Frameworks)
    set_target_properties(lapifors PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist DESTINATION Lapifors.app/Contents)
    install(FILES ${LAPIFORS_ICON_DIR}/lapifors.icns DESTINATION Lapifors.app/Contents/Resources)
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
    # still, no developer identity), libraries first, then the app around them.
    install(CODE "file(GLOB _signed \"\${CMAKE_INSTALL_PREFIX}/${_lib_dir}/*.dylib\" \"\${CMAKE_INSTALL_PREFIX}/${_bin_dir}/lapifors\")
                  foreach(_f IN LISTS _signed)
                      if(NOT IS_SYMLINK \"\${_f}\")
                          execute_process(COMMAND codesign --force --sign - \"\${_f}\")
                      endif()
                  endforeach()
                  if(EXISTS \"\${CMAKE_INSTALL_PREFIX}/Lapifors.app\")
                      execute_process(COMMAND codesign --force --sign - \"\${CMAKE_INSTALL_PREFIX}/Lapifors.app\")
                  endif()")
endif()
if(LAPIFORS_VIEWER AND NOT WIN32 AND NOT APPLE)
    install(FILES ${LAPIFORS_ICON_DIR}/lapifors.png DESTINATION share/icons/hicolor/512x512/apps)
    install(FILES ${PROJECT_SOURCE_DIR}/cmake/lapifors.desktop DESTINATION share/applications)
endif()
install(FILES README.md LICENSE NOTICE DESTINATION .)
if(LAPIFORS_VIEWER)
    install(FILES ${sdl3_SOURCE_DIR}/LICENSE.txt DESTINATION licenses RENAME SDL3-zlib.txt)
endif()
install(FILES ${miniz_SOURCE_DIR}/LICENSE DESTINATION licenses RENAME miniz-MIT.txt)
if(LAPIFORS_VIEWER)
    install(FILES ${font_garamond_license_SOURCE_DIR}/OFL.txt DESTINATION licenses RENAME EBGaramond-OFL.txt)
    install(FILES ${font_fira_license_SOURCE_DIR}/OFL.txt DESTINATION licenses RENAME FiraSans-OFL.txt)
endif()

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
