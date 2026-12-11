# The launcher (`lapifors launcher`, and `lapifors` on its own) and the app
# icons. Its art is painted in code (src/launcher/art.cpp), so the repository
# holds no images; its fonts are downloaded here and built into the program.

set(_fonts_commit 1179807583d55291a13604e30b6affd988d08bb4)  # github.com/google/fonts
set(_fonts_url https://raw.githubusercontent.com/google/fonts/${_fonts_commit}/ofl)
set(_stb_url https://raw.githubusercontent.com/nothings/stb/6b5799bae8a1fe3792691ef4b72ae26434c3e799)

# EB Garamond (titles) and Fira Sans (text), both SIL Open Font License 1.1.
FetchContent_Declare(font_garamond
    URL ${_fonts_url}/ebgaramond/EBGaramond%5Bwght%5D.ttf
    URL_HASH SHA256=ef9512f92f6d579e5dc75af59a5a4b1b8b47d2eda89e00b954d44520e5369027
    DOWNLOAD_NAME EBGaramond.ttf
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_Declare(font_fira_regular
    URL ${_fonts_url}/firasans/FiraSans-Regular.ttf
    URL_HASH SHA256=c29556a2719bf613ef3d5e070e40d903a8965d9c081beca1375dc1e6e0f93c23
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_Declare(font_fira_medium
    URL ${_fonts_url}/firasans/FiraSans-Medium.ttf
    URL_HASH SHA256=cbc1842cbed8c1d1146ba7c9db97d8f28c9bedfd25f41c5b0e1259ca48622328
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_Declare(font_garamond_license
    URL ${_fonts_url}/ebgaramond/OFL.txt
    URL_HASH SHA256=0985066662eb755ed3683ae5482a81a9195b49ce3f7e165cc2388b3dbece7dd7
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_Declare(font_fira_license
    URL ${_fonts_url}/firasans/OFL.txt
    URL_HASH SHA256=8f24842e9174beda18a556c2ae7d54f5dc444340c19a3a9ef77e23bca366adbd
    DOWNLOAD_NO_EXTRACT ON)
# stb_truetype (public domain / MIT): rasterises the fonts.
FetchContent_Declare(stb_truetype
    URL ${_stb_url}/stb_truetype.h
    URL_HASH SHA256=428cfe93520f2aed5e413a220b0db5bba5b17e2ebe5a64e4a8efa9eeeb67ec5f
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_MakeAvailable(font_garamond font_fira_regular font_fira_medium font_garamond_license font_fira_license stb_truetype)

set(_fonts_cpp ${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_fonts.cpp)
set(_font_inputs
    "garamond=${font_garamond_SOURCE_DIR}/EBGaramond.ttf"
    "fira_regular=${font_fira_regular_SOURCE_DIR}/FiraSans-Regular.ttf"
    "fira_medium=${font_fira_medium_SOURCE_DIR}/FiraSans-Medium.ttf")
string(REPLACE ";" "|" _font_inputs_arg "${_font_inputs}")
add_custom_command(OUTPUT ${_fonts_cpp}
    COMMAND ${CMAKE_COMMAND} -DOUT=${_fonts_cpp} -DNAMESPACE=lapifors::launcher::fonts
            "-DINPUTS=${_font_inputs_arg}" -P ${PROJECT_SOURCE_DIR}/cmake/Embed.cmake
    DEPENDS ${PROJECT_SOURCE_DIR}/cmake/Embed.cmake
            ${font_garamond_SOURCE_DIR}/EBGaramond.ttf
            ${font_fira_regular_SOURCE_DIR}/FiraSans-Regular.ttf
            ${font_fira_medium_SOURCE_DIR}/FiraSans-Medium.ttf
    COMMENT "Building the launcher's fonts into the program"
    VERBATIM)

# The art, shared by the launcher, the game window's icon and the icon tool.
add_library(lapifors_art STATIC src/launcher/art.cpp)
target_include_directories(lapifors_art PUBLIC src)
target_link_libraries(lapifors_art PRIVATE lapifors_warnings)

target_sources(lapifors PRIVATE
    src/launcher/launcher.cpp
    src/launcher/font.cpp
    src/launcher/game_data.cpp
    src/launcher/updater.cpp
    src/launcher/window_icon.cpp
    ${_fonts_cpp})
set_source_files_properties(${_fonts_cpp} PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/bigobj>")
target_include_directories(lapifors SYSTEM PRIVATE ${stb_truetype_SOURCE_DIR})
target_link_libraries(lapifors PRIVATE lapifors_art)

# App icons: lapifors.png, .ico and .icns, painted by a small tool at build time.
add_executable(lapifors_icons src/launcher/icon_tool.cpp)
target_link_libraries(lapifors_icons PRIVATE lapifors_art lapifors_miniz lapifors_warnings)
set(LAPIFORS_ICON_DIR ${CMAKE_CURRENT_BINARY_DIR}/icons)
set(LAPIFORS_ICONS ${LAPIFORS_ICON_DIR}/lapifors.png ${LAPIFORS_ICON_DIR}/lapifors.ico ${LAPIFORS_ICON_DIR}/lapifors.icns)
add_custom_command(OUTPUT ${LAPIFORS_ICONS}
    COMMAND lapifors_icons ${LAPIFORS_ICON_DIR}
    DEPENDS lapifors_icons
    COMMENT "Painting the app icons"
    VERBATIM)
add_custom_target(lapifors_icon_files ALL DEPENDS ${LAPIFORS_ICONS})

if(WIN32)
    # The .exe's icon.
    set(_rc ${CMAKE_CURRENT_BINARY_DIR}/generated/lapifors.rc)
    file(WRITE ${_rc} "1 ICON \"${LAPIFORS_ICON_DIR}/lapifors.ico\"\n")
    target_sources(lapifors PRIVATE ${_rc})
    set_source_files_properties(${_rc} PROPERTIES OBJECT_DEPENDS ${LAPIFORS_ICON_DIR}/lapifors.ico)
    add_dependencies(lapifors lapifors_icon_files)
endif()

if(APPLE)
    # build/Lapifors.app: double-click to open the launcher. The program
    # inside is a copy of build/lapifors (FFmpeg is found through its run path).
    set(_app ${CMAKE_CURRENT_BINARY_DIR}/Lapifors.app)
    configure_file(${PROJECT_SOURCE_DIR}/cmake/Info.plist.in ${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist @ONLY)
    add_custom_target(lapifors_app ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_app}/Contents/MacOS ${_app}/Contents/Resources
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist ${_app}/Contents/Info.plist
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${LAPIFORS_ICON_DIR}/lapifors.icns ${_app}/Contents/Resources/lapifors.icns
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:lapifors> ${_app}/Contents/MacOS/lapifors
        COMMAND codesign --force --sign - ${_app}
        DEPENDS lapifors lapifors_icon_files
        COMMENT "Assembling Lapifors.app"
        VERBATIM)
endif()
