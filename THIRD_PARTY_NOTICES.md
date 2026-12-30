# Third-party notices

- [Dear ImGui](https://github.com/ocornut/imgui/tree/1ddd7ee13d12cf2663ca175141e38398fab39711),
  v1.93.1, pinned revision `1ddd7ee13d12cf2663ca175141e38398fab39711`.
  The unmodified core and built-in font are included under
  [the upstream MIT license](dependencies/vendor/imgui/LICENSE.txt). The standalone
  desktop launcher also uses the unmodified Win32 and DirectX 11 backends at the
  same revision. Neither backend is linked into the game layer.

Pinned dependencies are either source in `dependencies/vendor` or fetched
by CMake with the revisions and archive checksums in `cmake/Dependencies.cmake`
and `cmake/Renderer.cmake`. The build copies license texts to the local package.

- [FidelityFX Super Resolution 2.2.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/1680d1edd5c034f88ebbbb793d8b88f8842cf804),
  Copyright (c) 2022-2023 Advanced Micro Devices, Inc., MIT. Selected
  shader kernels, compiled into the experimental Native resolve. See
  `licenses/FidelityFX.txt` in the package.
- [OpenXR-SDK](https://github.com/KhronosGroup/OpenXR-SDK/tree/64f2b37c8c6da3d83c9b4d11865ba1fb752cb8ec),
  Khronos Group, Apache-2.0. Its dispatch loader is built from source using
  the SDK's bundled JsonCpp. No vendor runtime is bundled.
- [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), Copyright
  The Khronos Group Inc., Apache-2.0 or MIT.
- [OpenVR](https://github.com/ValveSoftware/openvr), Copyright Valve
  Corporation, BSD-3-Clause (header and license only).
- [GLM](https://github.com/g-truc/glm), pinned revision
  `8d1fd52e5ab5590e2c81768ace50c72bae28f2ed`, Happy Bunny License or MIT.
- [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator),
  pinned revision `3aa921224c154a0d2c43912bc88e1c42ce1f7607`, MIT.
- [SafetyHook](https://github.com/praydog/safetyhook), pinned revision
  `b62c7356f3e364209a2ae14489550156d7b58b8b` with the two documented UEVR
  allocator/unprotect safety patches, Boost Software License 1.0.
- [Zydis](https://github.com/zyantific/zydis) and
  [Zycore](https://github.com/zyantific/zycore-c), MIT.
- [Tracy](https://github.com/wolfpld/tracy), BSD-3-Clause. Optional, off by default.
- [SPIRV-Reflect](https://github.com/KhronosGroup/SPIRV-Reflect), vendored
  SDK 1.4.350.0 revision `c90b7b781cdcff63cf1b409ffc7ca0a714e0425e`, Apache-2.0.
  Source, license and bundled SPIR-V header are in
  `dependencies/vendor/spirv-reflect`. Used for read-only camera ABI reflection;
  it does not replace or rewrite game shaders.

The separate legacy OpenVR path loads an existing `openvr_api.dll` dynamically.
That DLL is not bundled and is not required for the OpenXR launchers.
