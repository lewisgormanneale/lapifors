# Direct3D 12 shaders for Windows.
#
# tools/build_shaders.py writes HLSL beside the SPIR-V and Metal shaders; here the
# Windows build compiles it to DXIL with dxc, which comes with the Windows SDK
# (Visual Studio installs it) together with dxil.dll, which signs the result.
# With DXIL, SDL_GPU uses Direct3D 12 and Vulkan becomes the fallback; without
# dxc the build still works and uses Vulkan only.
#
# Adds the DXIL headers to TARGET and defines LAPIFORS_HAVE_DXIL on it.

function(lapifors_add_dxil target)
    set(_hints "")
    if(DEFINED ENV{WindowsSdkVerBinPath})
        list(APPEND _hints "$ENV{WindowsSdkVerBinPath}/x64")
    endif()
    if(CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION)
        list(APPEND _hints "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
    endif()
    file(GLOB _sdk_bins LIST_DIRECTORIES true "C:/Program Files (x86)/Windows Kits/10/bin/10.*")
    list(SORT _sdk_bins COMPARE NATURAL ORDER DESCENDING)
    foreach(_b IN LISTS _sdk_bins)
        list(APPEND _hints "${_b}/x64")
    endforeach()
    find_program(LAPIFORS_DXC NAMES dxc HINTS ${_hints} DOC "dxc, the DirectX shader compiler (Windows SDK)")
    if(NOT LAPIFORS_DXC)
        message(WARNING "Direct3D 12: dxc not found (it comes with the Windows SDK); building with Vulkan only.")
        return()
    endif()

    set(_src ${PROJECT_SOURCE_DIR}/src/render/shaders/generated)
    set(_out ${CMAKE_CURRENT_BINARY_DIR}/generated/lapifors/dxil)
    file(MAKE_DIRECTORY ${_out})
    set(_headers "")
    foreach(_name world_vert world_frag ui_vert ui_frag)
        if(_name MATCHES "_vert$")
            set(_profile vs_6_0)
        else()
            set(_profile ps_6_0)
        endif()
        add_custom_command(
            OUTPUT ${_out}/${_name}.h
            COMMAND ${LAPIFORS_DXC} -nologo -T ${_profile} -E main -O3 -Vn ${_name}_dxil
                    -Fh ${_out}/${_name}.h ${_src}/${_name}.hlsl
            DEPENDS ${_src}/${_name}.hlsl
            COMMENT "dxc ${_name}.hlsl"
            VERBATIM)
        list(APPEND _headers ${_out}/${_name}.h)
    endforeach()
    target_sources(${target} PRIVATE ${_headers})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
    target_compile_definitions(${target} PRIVATE LAPIFORS_HAVE_DXIL)
    message(STATUS "Direct3D 12: shaders compiled with ${LAPIFORS_DXC}")
endfunction()
