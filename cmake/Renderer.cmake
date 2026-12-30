# Exact SDK 1.4.350.0 source, also installed on the analysis machine. Only the
# read-only reflector is linked; no shader rewriting or SDK DLL dependency.
add_library(DetroitVRSpirvReflect STATIC dependencies/vendor/spirv-reflect/spirv_reflect.c)
target_include_directories(DetroitVRSpirvReflect PUBLIC dependencies/vendor/spirv-reflect)

# The stock path already has coherent staging for both eyes and the pause
# panel. Only link ImGui core, not a second Vulkan backend or window hook.
add_library(DetroitVRSettings STATIC
    src/runtime/StockSettingsMenu.cpp
    dependencies/vendor/imgui/imgui.cpp
    dependencies/vendor/imgui/imgui_draw.cpp
    dependencies/vendor/imgui/imgui_widgets.cpp
    dependencies/vendor/imgui/imgui_tables.cpp)
target_include_directories(DetroitVRSettings PRIVATE src dependencies/vendor/imgui ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVRSettings PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX VK_NO_PROTOTYPES
    IMGUI_DISABLE_WIN32_DEFAULT_CLIPBOARD_FUNCTIONS IMGUI_DISABLE_WIN32_DEFAULT_IME_FUNCTIONS
    IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)

set(DETROITVR_COMMON_SOURCES
    src/common/Config.cpp
    src/common/Log.cpp
    src/common/StereoCameraMath.cpp
    src/common/UiQuadLayout.cpp
    src/engine/QuanticVrMode.cpp
)

add_library(DetroitVRLayer SHARED
    src/common/StockAtlasFrame.cpp
    ${DETROITVR_COMMON_SOURCES}
    src/common/PrivateCameraFamily.cpp
    src/common/StereoCullingVolume.cpp
    src/common/QuanticCameraBlocks.cpp
    src/common/QuanticTemporalCamera.cpp
    src/common/QuanticCameraPacket.cpp
    src/common/QuanticUploadSlice.cpp
    src/common/QuanticShaderContract.cpp
    src/engine/PrivateCameraGpuBatch.cpp
    src/engine/PrivateCameraRecordingOwner.cpp
    src/engine/PrivateCameraSubmittedOutput.cpp
    src/engine/PrivateCameraTransaction.cpp
    src/engine/PrivateCameraSourceFrame.cpp
    src/engine/PrivateNativeCameraFrame.cpp
    src/engine/PrivateCameraResources.cpp
    src/engine/PrivateCameraCommands.cpp
    src/engine/PrivateCameraDescriptors.cpp
    src/engine/PrivateCameraConsumers.cpp
    src/engine/PrivateCameraLiveStream.cpp
    src/engine/NativeCameraOwnership.cpp
    src/engine/NativeCameraPreparation.cpp
    src/engine/NativeCullingScratch.cpp
    src/engine/NativeCameraCullingInput.cpp
    src/engine/NativeCameraCullingPlan.cpp
    src/engine/StockNativeEyeProbe.cpp
    src/engine/StockAfrCamera.cpp
    src/engine/NativeCameraQueue.cpp
    src/engine/PrivateCameraImageLineage.cpp
    src/engine/PrivateCameraImageGraph.cpp
    src/engine/PrivateCameraImageDependencies.cpp
    src/engine/StockTextureHandoff.cpp
    src/engine/PrivateCameraSceneZone.cpp
    src/engine/PrivateCameraPackedZone.cpp
    src/engine/PrivatePackedWriterCache.cpp
    src/engine/PrivateCameraDisplayRoute.cpp
    src/engine/PrivateCameraHistory.cpp
    src/engine/PrivateCameraTemporalPass.cpp
    src/engine/PrivateHbaoResources.cpp
    src/engine/PrivateNativeCameraObserver.cpp
    src/engine/PrivateNativeRecorder.cpp
    src/common/QuanticCullingFrustum.cpp
    src/runtime/CameraRenderIdentity.cpp
    src/runtime/PrivateCameraPresentBridge.cpp
    src/runtime/StereoFrameCoordinator.cpp
    src/layer/DetroitVRLayer.def
    src/engine/HeadTrackingMouseBridge.cpp
    src/engine/QuanticCameraProbe.cpp
    src/engine/QuanticCoherentStereoBridge.cpp
    src/engine/QuanticRendererBridgeProbe.cpp
    src/engine/QuanticSequentialStereoBridge.cpp
    src/engine/VulkanCameraBindingProbe.cpp
    src/engine/VulkanQuanticOutputProbe.cpp
    src/engine/VulkanSameFrameStereoBridge.cpp
    src/engine/VulkanUiOverlayProbe.cpp
    src/engine/VulkanDepthProbe.cpp
    src/layer/IatBridge.cpp
    src/layer/LayerExports.cpp
    src/layer/LayerState.cpp
    src/layer/FlatSkinningReadback.cpp
    src/layer/StockGeometryLab.cpp
    src/layer/StockAtlas.cpp
    src/layer/StockMultiview.cpp
    src/runtime/OpenVRRuntime.cpp
    src/runtime/OpenVRVulkanBridge.cpp
    src/runtime/OpenXRRuntime.cpp
    src/runtime/StockEyeResolve.cpp
)

target_include_directories(DetroitVRLayer PRIVATE
    src
    ${vulkan_headers_SOURCE_DIR}/include
    ${openvr_headers_SOURCE_DIR}/headers
    ${openxr_headers_SOURCE_DIR}/include
    ${glm_headers_SOURCE_DIR}
    ${vma_headers_SOURCE_DIR}/include
)
target_compile_definitions(DetroitVRLayer PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    VK_NO_PROTOTYPES
    VK_USE_PLATFORM_WIN32_KHR
    DETROITVR_LAYER_BUILD
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
)
target_compile_features(DetroitVRLayer PRIVATE cxx_std_23)
target_link_libraries(DetroitVRLayer PRIVATE advapi32 bcrypt safetyhook DetroitVRSpirvReflect DetroitVRSettings xinput)
option(DETROITVR_ENABLE_TRACY "Build the isolated layer with on-demand Tracy instrumentation" OFF)
if(DETROITVR_ENABLE_TRACY)
    foreach(flag STATIC ENABLE ON_DEMAND ONLY_LOCALHOST NO_BROADCAST NO_CODE_TRANSFER
            NO_CALLSTACK NO_SAMPLING NO_SYSTEM_TRACING NO_CONTEXT_SWITCH NO_VSYNC_CAPTURE
            NO_FRAME_IMAGE DELAYED_INIT MANUAL_LIFETIME NO_CRASH_HANDLER)
        set(TRACY_${flag} ON CACHE BOOL "DetroitVR diagnostic client" FORCE)
    endforeach()
    # Protocol matches the v0.13.1 Windows capture, CSV and viewer tools.
    FetchContent_Declare(tracy
        URL https://codeload.github.com/wolfpld/tracy/tar.gz/05cceee0df3b8d7c6fa87e9638af311dbabc63cb
        URL_HASH SHA256=9447edfc59838348e94f7057999b65612d6a9073020efa5a9bea75200377ee1d
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(tracy)
    target_sources(DetroitVRLayer PRIVATE src/common/StockRecordProfile.cpp)
    target_compile_definitions(DetroitVRLayer PRIVATE DETROITVR_PROFILE=1)
    target_link_libraries(DetroitVRLayer PRIVATE Tracy::TracyClient)
endif()
set_target_properties(DetroitVRLayer PROPERTIES
    OUTPUT_NAME "DetroitVRLayer"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/layers"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin/layers"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin/layers"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/bin/layers"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}/bin/layers"
)
