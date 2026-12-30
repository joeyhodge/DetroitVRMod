include(FetchContent)
# Zycore declares a compatibility version predating CMake 4.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(openvr_headers_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/dependencies/vendor/openvr")

# Only populate headers. Do not build upstream SDK examples or tools.
macro(detroit_sources name project revision digest)
    FetchContent_Declare(${name}
        URL "https://codeload.github.com/${project}/tar.gz/${revision}"
        URL_HASH "SHA256=${digest}"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR no_upstream_build)
    FetchContent_MakeAvailable(${name})
endmacro()

detroit_sources(vulkan_headers KhronosGroup/Vulkan-Headers b5c8f996196ba4aa6d8f97e52b5d3b6e70f7e4e2
    7937D8EC21785736436D9FF52564DB7D55992070B5AC98324472CCE6E425A7BA)
detroit_sources(glm_headers g-truc/glm 8d1fd52e5ab5590e2c81768ace50c72bae28f2ed
    36EEFBAE41503E6822E8D9E1B4CC85C6A6621F17676F6258AAF0A64C2DE0A09C)
detroit_sources(vma_headers GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator 3aa921224c154a0d2c43912bc88e1c42ce1f7607
    5935DC47D8659BB681F1B7218F903EC171D10C39509752FD64EB2C9DAF601CED)
detroit_sources(fidelityfx GPUOpen-Effects/FidelityFX-FSR2 1680d1edd5c034f88ebbbb793d8b88f8842cf804
    19DF8378EA882D437A6D61EEAA1C50B7E091FE409DD3029BE8F0D819C7A89D75)
detroit_sources(openxr_headers KhronosGroup/OpenXR-SDK 64f2b37c8c6da3d83c9b4d11865ba1fb752cb8ec
    7D4EB903E94C9F0E5AFB7EFCEB695B7C79EC3F5608F763B88081A07D12FC03D4)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_LOADER ON CACHE BOOL "" FORCE)
set(DYNAMIC_LOADER ON CACHE BOOL "" FORCE)
set(BUILD_WITH_SYSTEM_JSONCPP OFF CACHE BOOL "" FORCE)
add_subdirectory("${openxr_headers_SOURCE_DIR}" "${openxr_headers_BINARY_DIR}" EXCLUDE_FROM_ALL)

# Use the original patched SafetyHook source and pin its transitive dependency
# before SafetyHook's FetchContent declaration. Tarballs lack Git submodules.
detroit_sources(zycore_src zyantific/zycore-c 1401fb85ac313f6605ec795c52bf99ea3f292a69
    B28457C589C3F7EAAD6847E13384E6BD06C9BD22F38442ABF743ED3DB9C7E1C4)
set(ZYAN_ZYCORE_PATH "${zycore_src_SOURCE_DIR}" CACHE PATH "" FORCE)
FetchContent_Declare(zydis
    URL https://codeload.github.com/zyantific/zydis/tar.gz/1ba75aeefae37094c7be8eba07ff81d4fe0f1f20
    URL_HASH SHA256=2C868FAC656B8F44769CEE1BDEF573AA38B31EC9CF2969F86A642FFE50D41C93
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(SAFETYHOOK_FETCH_ZYDIS ON CACHE BOOL "" FORCE)
set(SAFETYHOOK_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(SAFETYHOOK_BUILD_TEST OFF CACHE BOOL "" FORCE)
set(SAFETYHOOK_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(dependencies/vendor/safetyhook EXCLUDE_FROM_ALL)
