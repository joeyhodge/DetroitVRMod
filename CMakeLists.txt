cmake_minimum_required(VERSION 3.24)
project(DetroitVRMod VERSION 0.1.0 LANGUAGES C CXX)
if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "DetroitVR requires a Windows x64 MSVC build (-A x64).")
endif()
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_CURRENT_BINARY_DIR)
    message(FATAL_ERROR "Use a separate build directory.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(BUILD_TESTING "Build the standalone DetroitVR tests" OFF)
set(DETROITVR_SDK_BIN "" CACHE PATH "Path to the x64 Vulkan SDK Bin directory")
if(DETROITVR_SDK_BIN)
    get_filename_component(sdk "${DETROITVR_SDK_BIN}" DIRECTORY)
    set(ENV{VULKAN_SDK} "${sdk}")
endif()
find_package(Vulkan REQUIRED)
include(cmake/Dependencies.cmake)
include(cmake/Shaders.cmake)
include(cmake/Renderer.cmake)

set(bundle "${CMAKE_BINARY_DIR}/bin")
set(DETROITVR_SERIES 199)
file(GENERATE OUTPUT "${bundle}/Series.txt" CONTENT "r${DETROITVR_SERIES}\n")
set(DETROITVR_LAYER_NAME "VK_LAYER_DETROIT_VR")
# The Windows Vulkan loader needs a backslash to resolve a relative DLL
# against its manifest, not Detroit's working directory. Escape it for JSON.
set(DETROITVR_LAYER_LIBRARY_PATH [[.\\DetroitVRLayer.dll]])
configure_file(src/layer/DetroitVRLayer.json.in "${bundle}/layers/DetroitVRLayer.json" @ONLY)
configure_file(config/detroitvr.toml "${bundle}/detroitvr.toml" COPYONLY)
file(SHA256 "${bundle}/detroitvr.toml" DETROITVR_PROFILE_SHA256)
configure_file(dependencies/vendor/imgui/LICENSE.txt "${bundle}/layers/ImGui-LICENSE.txt" COPYONLY)
configure_file("${openxr_headers_SOURCE_DIR}/LICENSE" "${bundle}/layers/OpenXR-LICENSE.txt" COPYONLY)
function(bundle_license project file)
    configure_file("${file}" "${bundle}/licenses/${project}.txt" COPYONLY)
endfunction()
bundle_license(DetroitVR LICENSE)
bundle_license(OpenVR dependencies/vendor/openvr/LICENSE)
bundle_license(SafetyHook dependencies/vendor/safetyhook/LICENSE)
bundle_license(SPIRV-Reflect dependencies/vendor/spirv-reflect/LICENSE)
bundle_license(Vulkan-Headers "${vulkan_headers_SOURCE_DIR}/LICENSE.md")
bundle_license(GLM "${glm_headers_SOURCE_DIR}/copying.txt")
bundle_license(VMA "${vma_headers_SOURCE_DIR}/LICENSE.txt")
bundle_license(FidelityFX "${fidelityfx_SOURCE_DIR}/LICENSE.txt")
bundle_license(Zycore "${zycore_src_SOURCE_DIR}/LICENSE")
bundle_license(Zydis "${Zydis_SOURCE_DIR}/LICENSE")
bundle_license(JsonCpp "${openxr_headers_SOURCE_DIR}/src/external/jsoncpp/LICENSE")
if(DETROITVR_ENABLE_TRACY)
    bundle_license(Tracy "${tracy_SOURCE_DIR}/LICENSE")
endif()
configure_file(docs/DetroitVRStockProfiles.md "${bundle}/Controls.md" COPYONLY)
configure_file(THIRD_PARTY_NOTICES.md "${bundle}/THIRD_PARTY_NOTICES.md" COPYONLY)
foreach(script IN ITEMS Start-OpenXR.cmd Start-SteamVR.cmd Start-Native.cmd Start-Synced.cmd
                        Start-AFR.cmd Start-Mono.cmd Start-WMR.cmd Start-Simulator.cmd)
    configure_file("launcher/${script}" "${bundle}/${script}" COPYONLY)
endforeach()

# Use our own build of the Khronos dispatch loader, not the runtime DLL.
add_custom_target(DetroitVRLoader
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:openxr_loader>" "${bundle}/layers/openxr_loader.dll"
    DEPENDS openxr_loader VERBATIM)
add_executable(DetroitVRHeadset src/launcher/HeadsetProbe.cpp)
target_include_directories(DetroitVRHeadset PRIVATE src "${openxr_headers_SOURCE_DIR}/include" "${vulkan_headers_SOURCE_DIR}/include")
target_link_libraries(DetroitVRHeadset PRIVATE openxr_loader)
set_target_properties(DetroitVRHeadset PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${bundle}/layers>")
add_dependencies(DetroitVRHeadset DetroitVRLoader)

# Standalone session owner. Do not link the launcher to the OpenXR loader:
# installation checks must also work when no headset runtime is installed.
set(launcher_json "${openxr_headers_SOURCE_DIR}/src/external/jsoncpp")
add_library(DetroitVRSessionCore STATIC
    src/launcher/SessionOptions.cpp src/launcher/SessionFiles.cpp
    src/launcher/SessionGraphics.cpp src/launcher/SessionProcess.cpp src/launcher/SessionMonitor.cpp
    "${launcher_json}/src/lib_json/json_reader.cpp"
    "${launcher_json}/src/lib_json/json_value.cpp"
    "${launcher_json}/src/lib_json/json_writer.cpp")
target_include_directories(DetroitVRSessionCore PUBLIC src "${launcher_json}/include")
target_compile_definitions(DetroitVRSessionCore PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    PRIVATE DETROITVR_PROFILE_SHA256="${DETROITVR_PROFILE_SHA256}")
target_link_libraries(DetroitVRSessionCore PUBLIC advapi32 bcrypt shell32 ole32)
add_executable(DetroitVRSession src/launcher/SessionMain.cpp)
target_compile_definitions(DetroitVRSession PRIVATE DETROITVR_SERIES="r${DETROITVR_SERIES}")
target_link_libraries(DetroitVRSession PRIVATE DetroitVRSessionCore)
set_target_properties(DetroitVRSession PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${bundle}>")
# Only this standalone executable uses a Win32/D3D11 backend. The in-game
# settings overlay stays on the existing CPU/ImGui path.
add_executable(DetroitVRLauncher WIN32 src/launcher/Desktop.cpp
    dependencies/vendor/imgui/backends/imgui_impl_win32.cpp
    dependencies/vendor/imgui/backends/imgui_impl_dx11.cpp)
target_include_directories(DetroitVRLauncher PRIVATE src dependencies/vendor/imgui)
target_compile_definitions(DetroitVRLauncher PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    DETROITVR_SERIES="R${DETROITVR_SERIES}"
    IMGUI_DISABLE_WIN32_DEFAULT_CLIPBOARD_FUNCTIONS IMGUI_DISABLE_WIN32_DEFAULT_IME_FUNCTIONS
    IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
target_link_libraries(DetroitVRLauncher PRIVATE DetroitVRSettings d3d11 d3dcompiler dxgi dwmapi comdlg32 shell32)
set_target_properties(DetroitVRLauncher PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${bundle}>")
function(launcher_metadata launcher_target launcher_description)
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/${launcher_target}Version.rc")
    configure_file(src/launcher/LauncherVersion.rc.in "${rc}" @ONLY)
    target_sources(${launcher_target} PRIVATE "${rc}")
endfunction()
launcher_metadata(DetroitVRLauncher "DetroitVR Desktop Launcher")
launcher_metadata(DetroitVRSession "DetroitVR Session Manager")
launcher_metadata(DetroitVRHeadset "DetroitVR Headset Check")
add_dependencies(DetroitVRLauncher DetroitVRSession DetroitVRHeadset)
add_dependencies(DetroitVRLayer DetroitVRLauncher)
if(BUILD_TESTING)
    enable_testing()
    add_test(NAME DetroitVRPackagedLayer
        COMMAND "${CMAKE_COMMAND}" "-DLAYER_DIR=${bundle}/layers" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/PackagedLayer.cmake")
    include(cmake/Tests.cmake)
    add_dependencies(DetroitVROpenXRTransportSmoke openxr_loader)
    add_custom_command(TARGET DetroitVROpenXRTransportSmoke POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:openxr_loader>"
            "$<TARGET_FILE_DIR:DetroitVROpenXRTransportSmoke>/openxr_loader.dll" VERBATIM)
endif()
