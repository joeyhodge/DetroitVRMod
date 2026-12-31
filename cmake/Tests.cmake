add_executable(DetroitVRDesktopTests tests/LauncherModelTests.cpp)
target_include_directories(DetroitVRDesktopTests PRIVATE src)
add_test(NAME DetroitVRDesktopModel COMMAND DetroitVRDesktopTests)
add_executable(DetroitVRSessionFixture tests/SessionFixture.cpp)
target_compile_definitions(DetroitVRSessionFixture PRIVATE _CRT_SECURE_NO_WARNINGS)
add_executable(DetroitVRSessionTests tests/SessionTests.cpp)
target_link_libraries(DetroitVRSessionTests PRIVATE DetroitVRSessionCore)
add_dependencies(DetroitVRSessionTests DetroitVRSessionFixture DetroitVRSession)
add_test(NAME DetroitVRLauncherTests COMMAND DetroitVRSessionTests "$<TARGET_FILE:DetroitVRSessionFixture>")
add_test(NAME DetroitVRSessionUsage COMMAND DetroitVRSession --help)
add_test(NAME DetroitVRSessionInvalid COMMAND DetroitVRSession -FindGames -FlatOnly)
set_tests_properties(DetroitVRSessionInvalid PROPERTIES WILL_FAIL TRUE)
add_test(NAME DetroitVRNativeReplayTests COMMAND powershell.exe -NoLogo -NoProfile -NonInteractive -File
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/NativeReplayTests.ps1")
add_test(NAME DetroitVRPackageTests COMMAND powershell.exe -NoProfile -NonInteractive -File
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/PackageTests.ps1" "${bundle}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/Package.ps1"
    "$<TARGET_FILE:DetroitVRSessionFixture>")

add_executable(DetroitVRStockAtlasTests tests/StockAtlasTests.cpp src/common/StockAtlasFrame.cpp)
target_include_directories(DetroitVRStockAtlasTests PRIVATE src
    ${glm_headers_SOURCE_DIR} ${vulkan_headers_SOURCE_DIR}/include)
target_link_libraries(DetroitVRStockAtlasTests PRIVATE DetroitVRSpirvReflect)
add_test(NAME DetroitVRStockAtlas COMMAND DetroitVRStockAtlasTests)
add_executable(DetroitVRMultiviewCacheTests tests/StockMultiviewCacheTests.cpp)
target_include_directories(DetroitVRMultiviewCacheTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
add_test(NAME DetroitVRMultiviewCache COMMAND DetroitVRMultiviewCacheTests)
add_executable(DetroitVRPipelineCacheTests tests/StockPipelineCacheTests.cpp)
target_include_directories(DetroitVRPipelineCacheTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVRPipelineCacheTests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPipelineCache COMMAND DetroitVRPipelineCacheTests)
add_executable(DetroitVRPipelineWorkTests tests/StockPipelineWorkTests.cpp)
target_include_directories(DetroitVRPipelineWorkTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVRPipelineWorkTests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPipelineWork COMMAND DetroitVRPipelineWorkTests)
set_tests_properties(DetroitVRPipelineWork PROPERTIES TIMEOUT 15)
set(mv_fixture "${CMAKE_BINARY_DIR}/fixtures/StockMultiview")
add_test(NAME DetroitVRMultiviewShader COMMAND DetroitVRStockAtlasTests --multiview
    "${mv_fixture}.vert.spv" "${mv_fixture}.two.spv" "${mv_fixture}.one.spv")
set_tests_properties(DetroitVRMultiviewShader PROPERTIES FIXTURES_SETUP mv_program)
add_test(NAME DetroitVRMultiviewValidate COMMAND "${spirv-val_EXE}" --target-env vulkan1.1 "${mv_fixture}.two.spv")
set_tests_properties(DetroitVRMultiviewValidate PROPERTIES FIXTURES_REQUIRED mv_program)

find_library(DVR_TEST_VULKAN NAMES vulkan-1 HINTS "${DETROITVR_SDK_BIN}/../Lib" "$ENV{VULKAN_SDK}/Lib")
if(DVR_TEST_VULKAN)
    add_executable(DetroitVRStockGpuTransferTests tests/StockGpuTransferTests.cpp tests/StockMarkerGpu.cpp tests/StockMultiviewGpu.cpp
        src/common/StockAtlasFrame.cpp src/runtime/StockEyeResolve.cpp)
    target_include_directories(DetroitVRStockGpuTransferTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
    target_compile_definitions(DetroitVRStockGpuTransferTests PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(DetroitVRStockGpuTransferTests PRIVATE "${DVR_TEST_VULKAN}" DetroitVRSpirvReflect)
    add_test(NAME DetroitVRStockGpuTransfer COMMAND DetroitVRStockGpuTransferTests)
    add_test(NAME DetroitVRStockDepthGpu COMMAND DetroitVRStockGpuTransferTests --depth)
    set_tests_properties(DetroitVRStockDepthGpu PROPERTIES FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD-")
    add_test(NAME DetroitVRStockMarkerGpu COMMAND DetroitVRStockGpuTransferTests
        "${CMAKE_BINARY_DIR}/fixtures/StockMarker.vert.spv" "${CMAKE_BINARY_DIR}/fixtures/StockMarker.frag.spv")
    add_test(NAME DetroitVRMultiviewGpu COMMAND DetroitVRStockGpuTransferTests --multiview
        "${mv_fixture}.two.spv" "${mv_fixture}.frag.spv")
    add_test(NAME DetroitVRMultiviewQualityGpu COMMAND DetroitVRStockGpuTransferTests --multiview-quality
        "${mv_fixture}.two.spv" "${mv_fixture}.frag.spv" "${mv_fixture}.one.spv")
    set_tests_properties(DetroitVRMultiviewGpu DetroitVRMultiviewQualityGpu PROPERTIES FIXTURES_REQUIRED mv_program
        FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD-")
    foreach(layout IN ITEMS solid batch)
        add_test(NAME DetroitVRStockPromptGpu-${layout} COMMAND DetroitVRStockGpuTransferTests --${layout}
            "${CMAKE_BINARY_DIR}/fixtures/StockPrompt.${layout}.vert.spv"
            "${CMAKE_BINARY_DIR}/fixtures/StockPrompt.${layout}.frag.spv")
    endforeach()
    set_tests_properties(DetroitVRStockGpuTransfer DetroitVRStockMarkerGpu DetroitVRMultiviewGpu DetroitVRMultiviewQualityGpu
        DetroitVRStockPromptGpu-solid DetroitVRStockPromptGpu-batch DetroitVRStockDepthGpu PROPERTIES
        LABELS hardware SKIP_RETURN_CODE 77 TIMEOUT 40 RUN_SERIAL TRUE)
endif()
add_executable(DetroitVRStockLogTests tests/StockLogTests.cpp src/common/Log.cpp)
target_include_directories(DetroitVRStockLogTests PRIVATE src)
add_test(NAME DetroitVRStockLog COMMAND DetroitVRStockLogTests)
set_tests_properties(DetroitVRStockLog PROPERTIES TIMEOUT 10)
add_executable(DetroitVRStockMappedReadTests tests/StockMappedReadTests.cpp)
target_include_directories(DetroitVRStockMappedReadTests PRIVATE src)
add_test(NAME DetroitVRStockMappedRead COMMAND DetroitVRStockMappedReadTests)
add_executable(DetroitVRVulkanDeviceChainTests tests/VulkanDeviceChainTests.cpp)
target_include_directories(DetroitVRVulkanDeviceChainTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
add_test(NAME DetroitVRVulkanDeviceChain COMMAND DetroitVRVulkanDeviceChainTests)
add_executable(DetroitVRDeferredRuntimeStartupTests tests/DeferredRuntimeStartupTests.cpp)
target_include_directories(DetroitVRDeferredRuntimeStartupTests PRIVATE src)
add_test(NAME DetroitVRDeferredRuntimeStartup COMMAND DetroitVRDeferredRuntimeStartupTests)
set_tests_properties(DetroitVRDeferredRuntimeStartup PROPERTIES TIMEOUT 10)
add_executable(DetroitVRQuanticExecutableIdentityTests tests/QuanticExecutableIdentityTests.cpp)
target_include_directories(DetroitVRQuanticExecutableIdentityTests PRIVATE src)
add_test(NAME DetroitVRQuanticExecutableIdentity COMMAND DetroitVRQuanticExecutableIdentityTests)
add_executable(DetroitVRUiQuadLayoutTests tests/UiQuadLayoutTests.cpp src/common/UiQuadLayout.cpp)
target_include_directories(DetroitVRUiQuadLayoutTests PRIVATE src)
add_test(NAME DetroitVRUiQuadLayout COMMAND DetroitVRUiQuadLayoutTests)
add_executable(DetroitVRUiReadbackTests tests/VulkanUiReadbackTests.cpp src/engine/VulkanUiOverlayProbe.cpp)
target_include_directories(DetroitVRUiReadbackTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openvr_headers_SOURCE_DIR}/headers)
target_compile_definitions(DetroitVRUiReadbackTests PRIVATE DETROITVR_TESTING VK_NO_PROTOTYPES
    VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(DetroitVRUiReadbackTests PRIVATE bcrypt)
add_test(NAME DetroitVRUiReadback COMMAND DetroitVRUiReadbackTests)

add_executable(DetroitVRIatHookPlanTests tests/IatHookPlanTests.cpp)
target_include_directories(DetroitVRIatHookPlanTests PRIVATE src)
add_test(NAME DetroitVRIatHookPlan COMMAND DetroitVRIatHookPlanTests)
add_executable(DetroitVRPrivateCameraResourcesTests tests/PrivateCameraResourcesTests.cpp tests/PrivateClusterRecordingTests.cpp
    src/common/QuanticUploadSlice.cpp
    src/common/StereoCameraMath.cpp src/engine/PrivateCameraResources.cpp src/engine/PrivateCameraCommands.cpp src/engine/PrivateCameraDescriptors.cpp
    src/common/QuanticShaderContract.cpp src/engine/PrivateCameraGpuBatch.cpp)
target_link_libraries(DetroitVRPrivateCameraResourcesTests PRIVATE DetroitVRSpirvReflect)
target_include_directories(DetroitVRPrivateCameraResourcesTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraResourcesTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraResources COMMAND DetroitVRPrivateCameraResourcesTests
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticCameraContract.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticRuntimeArrays.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticImageAccess.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticOcclusionSample.frag.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticOcclusionSample.vert.spv")
add_test(NAME DetroitVRNativeClusterLayout COMMAND DetroitVRPrivateCameraResourcesTests --native-cluster-layout
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticClusterLayout.spv")

add_executable(DetroitVRCameraSwapchainIdentityTests tests/CameraSwapchainIdentityTests.cpp)
add_executable(DetroitVRPrivateCameraDescriptorUpdatesTests tests/PrivateCameraDescriptorUpdatesTests.cpp
    src/common/QuanticUploadSlice.cpp
    src/engine/PrivateCameraResources.cpp src/engine/PrivateCameraCommands.cpp src/engine/PrivateCameraDescriptors.cpp
    src/common/QuanticShaderContract.cpp src/engine/PrivateCameraGpuBatch.cpp)
target_link_libraries(DetroitVRPrivateCameraDescriptorUpdatesTests PRIVATE DetroitVRSpirvReflect)
target_include_directories(DetroitVRPrivateCameraDescriptorUpdatesTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraDescriptorUpdatesTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraDescriptorUpdates COMMAND DetroitVRPrivateCameraDescriptorUpdatesTests
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticCameraContract.spv")
add_executable(DetroitVRPrivateCameraConsumersTests tests/PrivateCameraConsumersTests.cpp
    src/common/QuanticUploadSlice.cpp
    src/engine/PrivateCameraConsumers.cpp src/engine/PrivateCameraResources.cpp
    src/engine/PrivateCameraCommands.cpp src/engine/PrivateCameraDescriptors.cpp
    src/engine/PrivateCameraGpuBatch.cpp src/engine/PrivateCameraRecordingOwner.cpp
    src/engine/PrivateCameraSubmittedOutput.cpp src/engine/PrivateCameraImageLineage.cpp
    src/common/QuanticShaderContract.cpp src/runtime/CameraRenderIdentity.cpp)
target_link_libraries(DetroitVRPrivateCameraConsumersTests PRIVATE DetroitVRSpirvReflect)
target_include_directories(DetroitVRPrivateCameraConsumersTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraConsumersTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraConsumers COMMAND DetroitVRPrivateCameraConsumersTests
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticCameraContract.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticGeneratedConsumer.spv")

target_include_directories(DetroitVRCameraSwapchainIdentityTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
add_test(NAME DetroitVRCameraSwapchainIdentity COMMAND DetroitVRCameraSwapchainIdentityTests)
add_executable(DetroitVRQuanticUploadSliceTests tests/QuanticUploadSliceTests.cpp src/common/QuanticUploadSlice.cpp)
target_include_directories(DetroitVRQuanticUploadSliceTests PRIVATE src)
add_test(NAME DetroitVRQuanticUploadSlice COMMAND DetroitVRQuanticUploadSliceTests)

add_executable(DetroitVRCameraRenderIdentityTests tests/CameraRenderIdentityTests.cpp src/runtime/CameraRenderIdentity.cpp)
target_include_directories(DetroitVRCameraRenderIdentityTests PRIVATE src ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRCameraRenderIdentity COMMAND DetroitVRCameraRenderIdentityTests)
add_executable(DetroitVRStockMonoTests tests/StockMonoTests.cpp src/runtime/CameraRenderIdentity.cpp)
target_include_directories(DetroitVRStockMonoTests PRIVATE src ${openxr_headers_SOURCE_DIR}/include
    ${vulkan_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRStockMono COMMAND DetroitVRStockMonoTests)
add_executable(DetroitVRPrivateCameraRecordingOwnerTests tests/PrivateCameraRecordingOwnerTests.cpp
    src/engine/PrivateCameraRecordingOwner.cpp src/engine/PrivateCameraGpuBatch.cpp src/runtime/CameraRenderIdentity.cpp
    src/engine/PrivateCameraTransaction.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRPrivateCameraRecordingOwnerTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraRecordingOwnerTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraRecordingOwner COMMAND DetroitVRPrivateCameraRecordingOwnerTests)
add_executable(DetroitVRPrivateCameraTransactionTests tests/PrivateCameraTransactionTests.cpp
    src/engine/PrivateCameraRecordingOwner.cpp src/engine/PrivateCameraGpuBatch.cpp src/runtime/CameraRenderIdentity.cpp
    src/engine/PrivateCameraTransaction.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRPrivateCameraTransactionTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraTransactionTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraTransaction COMMAND DetroitVRPrivateCameraTransactionTests)
add_executable(DetroitVRPrivateCameraSourceFrameTests tests/PrivateCameraSourceFrameTests.cpp
    src/engine/PrivateNativeCameraFrame.cpp src/engine/NativeCameraOwnership.cpp
    src/engine/NativeCullingScratch.cpp src/engine/NativeCameraCullingInput.cpp src/engine/NativeCameraCullingPlan.cpp
    src/common/QuanticCullingFrustum.cpp
    src/common/QuanticUploadSlice.cpp
    src/engine/PrivateCameraSourceFrame.cpp src/engine/PrivateCameraTransaction.cpp
    src/engine/PrivateCameraRecordingOwner.cpp src/engine/PrivateCameraGpuBatch.cpp
    src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp src/runtime/CameraRenderIdentity.cpp)
target_include_directories(DetroitVRPrivateCameraSourceFrameTests PRIVATE src
    ${vulkan_headers_SOURCE_DIR}/include ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraSourceFrameTests PRIVATE VK_NO_PROTOTYPES
    GLM_FORCE_RADIANS GLM_FORCE_DEPTH_ZERO_TO_ONE)
add_test(NAME DetroitVRPrivateCameraSourceFrame COMMAND DetroitVRPrivateCameraSourceFrameTests)
add_executable(DetroitVRNativeCameraOwnershipTests tests/NativeCameraOwnershipTests.cpp
    src/engine/NativeCameraOwnership.cpp src/common/QuanticCameraPacket.cpp
    src/common/QuanticCameraBlocks.cpp src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRNativeCameraOwnershipTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRNativeCameraOwnership COMMAND DetroitVRNativeCameraOwnershipTests)
add_executable(DetroitVRNativeCameraPreparationTests tests/NativeCameraPreparationTests.cpp
    src/engine/NativeCameraPreparation.cpp src/engine/NativeCameraOwnership.cpp src/engine/NativeCameraQueue.cpp
    src/engine/NativeCameraCullingInput.cpp
    src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp src/runtime/CameraRenderIdentity.cpp)
target_include_directories(DetroitVRNativeCameraPreparationTests PRIVATE src
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRNativeCameraPreparation COMMAND DetroitVRNativeCameraPreparationTests)
add_executable(DetroitVRNativeCameraQueueTests tests/NativeCameraQueueTests.cpp
    src/engine/NativeCameraQueue.cpp src/engine/NativeCameraOwnership.cpp
    src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRNativeCameraQueueTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRNativeCameraQueue COMMAND DetroitVRNativeCameraQueueTests)
add_executable(DetroitVRNativeViewportOwnershipTests tests/NativeViewportOwnershipTests.cpp
    src/engine/NativeCameraQueue.cpp src/engine/NativeCameraOwnership.cpp
    src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRNativeViewportOwnershipTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRNativeViewportOwnership COMMAND DetroitVRNativeViewportOwnershipTests)
add_executable(DetroitVRStereoCullingVolumeTests tests/StereoCullingVolumeTests.cpp
    src/common/StereoCullingVolume.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRStereoCullingVolumeTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRStereoCullingVolume COMMAND DetroitVRStereoCullingVolumeTests)
add_executable(DetroitVRQuanticCullingFrustumTests tests/QuanticCullingFrustumTests.cpp
    src/common/QuanticCullingFrustum.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRQuanticCullingFrustumTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRQuanticCullingFrustum COMMAND DetroitVRQuanticCullingFrustumTests)
add_executable(DetroitVRNativeCullingScratchTests tests/NativeCullingScratchTests.cpp
    src/engine/NativeCullingScratch.cpp src/common/QuanticCullingFrustum.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRNativeCullingScratchTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRNativeCullingScratch COMMAND DetroitVRNativeCullingScratchTests)
add_executable(DetroitVRNativeCameraMathEnvironmentTests tests/NativeCameraMathEnvironmentTests.cpp)
target_include_directories(DetroitVRNativeCameraMathEnvironmentTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRNativeCameraMathEnvironment COMMAND DetroitVRNativeCameraMathEnvironmentTests)
add_executable(DetroitVRNativeCameraCullingPlanTests tests/NativeCameraCullingPlanTests.cpp
    src/engine/NativeCameraCullingInput.cpp src/engine/NativeCameraCullingPlan.cpp src/engine/NativeCullingScratch.cpp
    src/common/QuanticCullingFrustum.cpp src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp src/runtime/CameraRenderIdentity.cpp)
target_include_directories(DetroitVRNativeCameraCullingPlanTests PRIVATE src
    ${glm_headers_SOURCE_DIR} ${openxr_headers_SOURCE_DIR}/include)
add_test(NAME DetroitVRNativeCameraCullingPlan COMMAND DetroitVRNativeCameraCullingPlanTests)
add_executable(DetroitVRStockNativeEyeProbeTests tests/StockNativeEyeProbeTests.cpp
    src/engine/StockNativeEyeProbe.cpp src/engine/NativeCameraOwnership.cpp src/engine/NativeCameraCullingInput.cpp
    src/engine/NativeCameraCullingPlan.cpp src/engine/NativeCullingScratch.cpp
    src/common/QuanticCullingFrustum.cpp src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp src/runtime/CameraRenderIdentity.cpp)
target_include_directories(DetroitVRStockNativeEyeProbeTests PRIVATE src
    ${glm_headers_SOURCE_DIR} ${openxr_headers_SOURCE_DIR}/include)
add_test(NAME DetroitVRStockNativeEyeProbe COMMAND DetroitVRStockNativeEyeProbeTests)
add_executable(DetroitVRPrivateCameraImageLineageTests tests/PrivateCameraImageLineageTests.cpp
    src/engine/PrivateCameraImageLineage.cpp)
target_include_directories(DetroitVRPrivateCameraImageLineageTests PRIVATE src)
add_test(NAME DetroitVRPrivateCameraImageLineage COMMAND DetroitVRPrivateCameraImageLineageTests)
add_executable(DetroitVRPrivateCameraImageDependenciesTests tests/PrivateCameraImageDependenciesTests.cpp
    src/engine/PrivateCameraImageDependencies.cpp src/engine/PrivateCameraGpuBatch.cpp src/engine/StockTextureHandoff.cpp)
target_include_directories(DetroitVRPrivateCameraImageDependenciesTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraImageDependenciesTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraImageDependencies COMMAND DetroitVRPrivateCameraImageDependenciesTests)

add_executable(DetroitVRPrivateCameraImageGraphTests tests/PrivateCameraImageGraphTests.cpp
    src/engine/PrivateCameraImageGraph.cpp src/engine/PrivateCameraImageLineage.cpp
    src/engine/PrivateCameraDisplayRoute.cpp src/engine/PrivateCameraGpuBatch.cpp)
target_include_directories(DetroitVRPrivateCameraImageGraphTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRPrivateCameraImageGraphTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraImageGraph COMMAND DetroitVRPrivateCameraImageGraphTests)

add_executable(DetroitVRPrivateDisplayRasterTests tests/PrivateDisplayRasterTests.cpp)
target_include_directories(DetroitVRPrivateDisplayRasterTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVRPrivateDisplayRasterTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateDisplayRaster COMMAND DetroitVRPrivateDisplayRasterTests)

add_executable(DetroitVRPrivateCameraHistoryTests tests/PrivateCameraHistoryTests.cpp
    src/engine/PrivateCameraHistory.cpp src/common/StereoCameraMath.cpp src/common/QuanticTemporalCamera.cpp)
target_include_directories(DetroitVRPrivateCameraHistoryTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRPrivateCameraHistory COMMAND DetroitVRPrivateCameraHistoryTests)
add_executable(DetroitVRQuanticTemporalCameraTests tests/QuanticTemporalCameraTests.cpp
    src/common/QuanticTemporalCamera.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRQuanticTemporalCameraTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRQuanticTemporalCamera COMMAND DetroitVRQuanticTemporalCameraTests)
add_executable(DetroitVRPrivateCameraHistoryGpuTests tests/PrivateCameraHistoryGpuTests.cpp
    src/engine/PrivateCameraGpuBatch.cpp)
target_include_directories(DetroitVRPrivateCameraHistoryGpuTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVRPrivateCameraHistoryGpuTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRPrivateCameraHistoryGpu COMMAND DetroitVRPrivateCameraHistoryGpuTests)

add_executable(DetroitVRLiveControlsTests tests/LiveControlsTests.cpp)
target_include_directories(DetroitVRLiveControlsTests PRIVATE src)
add_test(NAME DetroitVRLiveControls COMMAND DetroitVRLiveControlsTests)
add_executable(DetroitVRMotionTests tests/StockMotionTests.cpp)
target_include_directories(DetroitVRMotionTests PRIVATE src ${openxr_headers_SOURCE_DIR}/include ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVRMotionTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_test(NAME DetroitVRMotion COMMAND DetroitVRMotionTests)
add_executable(DetroitVRSettingsMenuTests tests/StockSettingsMenuTests.cpp)
target_include_directories(DetroitVRSettingsMenuTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
target_link_libraries(DetroitVRSettingsMenuTests PRIVATE DetroitVRSettings)
add_test(NAME DetroitVRSettingsMenu COMMAND DetroitVRSettingsMenuTests)
add_executable(DetroitVROpenXRCompatibilityTests tests/OpenXRCompatibilityTests.cpp)
target_include_directories(DetroitVROpenXRCompatibilityTests PRIVATE src
    ${vulkan_headers_SOURCE_DIR}/include ${openxr_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVROpenXRCompatibilityTests PRIVATE VK_NO_PROTOTYPES NOMINMAX)
add_test(NAME DetroitVROpenXRCompatibility COMMAND DetroitVROpenXRCompatibilityTests)

add_executable(DetroitVROpenXRPrivateFrameTests tests/OpenXRPrivateFrameTests.cpp
    src/common/StockAtlasFrame.cpp
    src/engine/StockAfrCamera.cpp src/engine/NativeCameraOwnership.cpp src/engine/NativeCameraPreparation.cpp
    src/runtime/OpenXRRuntime.cpp src/runtime/StockEyeResolve.cpp src/runtime/CameraRenderIdentity.cpp src/common/UiQuadLayout.cpp
    src/runtime/PrivateCameraPresentBridge.cpp src/runtime/StereoFrameCoordinator.cpp
    src/engine/PrivateNativeRecorder.cpp src/engine/PrivateCameraHistory.cpp src/common/QuanticTemporalCamera.cpp
    src/engine/NativeCameraCullingInput.cpp src/engine/NativeCameraCullingPlan.cpp src/engine/NativeCullingScratch.cpp
    src/common/QuanticCullingFrustum.cpp src/common/QuanticCameraPacket.cpp src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp src/common/StereoCameraMath.cpp src/common/QuanticShaderContract.cpp)
target_include_directories(DetroitVROpenXRPrivateFrameTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${openvr_headers_SOURCE_DIR}/headers ${glm_headers_SOURCE_DIR})
target_link_libraries(DetroitVROpenXRPrivateFrameTests PRIVATE DetroitVRSpirvReflect DetroitVRSettings)
target_compile_definitions(DetroitVROpenXRPrivateFrameTests PRIVATE DETROITVR_TESTING VK_NO_PROTOTYPES
    VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
add_test(NAME DetroitVROpenXRPrivateFrame COMMAND DetroitVROpenXRPrivateFrameTests)
add_executable(DetroitVROpenXRTransportSmoke EXCLUDE_FROM_ALL tests/OpenXRRuntimeTransportSmoke.cpp
    src/common/StockAtlasFrame.cpp
    src/runtime/OpenXRRuntime.cpp src/runtime/StockEyeResolve.cpp src/runtime/CameraRenderIdentity.cpp src/common/UiQuadLayout.cpp)
target_link_libraries(DetroitVROpenXRTransportSmoke PRIVATE DetroitVRSettings)
target_include_directories(DetroitVROpenXRTransportSmoke PRIVATE src ${vulkan_headers_SOURCE_DIR}/include
    ${openxr_headers_SOURCE_DIR}/include ${openvr_headers_SOURCE_DIR}/headers ${glm_headers_SOURCE_DIR})
target_compile_definitions(DetroitVROpenXRTransportSmoke PRIVATE DETROITVR_TESTING VK_NO_PROTOTYPES
    VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
add_executable(DetroitVRQuanticShaderContractTests tests/QuanticShaderContractTests.cpp src/common/QuanticShaderContract.cpp)
target_include_directories(DetroitVRQuanticShaderContractTests PRIVATE src)
target_link_libraries(DetroitVRQuanticShaderContractTests PRIVATE DetroitVRSpirvReflect)
add_test(NAME DetroitVRQuanticShaderContract COMMAND DetroitVRQuanticShaderContractTests
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticCameraContract.spv")
add_test(NAME DetroitVRQuanticRasterWriteFootprint COMMAND DetroitVRQuanticShaderContractTests --raster-write-footprint
    "${CMAKE_CURRENT_BINARY_DIR}/fixtures/QuanticOcclusionSample.vert.spv")

add_executable(DetroitVRQuanticCameraBlocksTests
    tests/QuanticCameraBlocksTests.cpp
    src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp
    src/common/StereoCameraMath.cpp
)
add_executable(DetroitVRQuanticCameraPacketTests
    tests/QuanticCameraPacketTests.cpp
    src/common/QuanticCameraPacket.cpp
    src/common/QuanticCameraBlocks.cpp
    src/common/PrivateCameraFamily.cpp
    src/common/StereoCameraMath.cpp
)
foreach(target DetroitVRQuanticCameraBlocksTests DetroitVRQuanticCameraPacketTests)
    target_include_directories(${target} PRIVATE src ${glm_headers_SOURCE_DIR})
    target_compile_definitions(${target} PRIVATE GLM_FORCE_RADIANS GLM_FORCE_DEPTH_ZERO_TO_ONE)
endforeach()
add_executable(DetroitVRPrivateCameraGpuBatchTests
    tests/PrivateCameraGpuBatchTests.cpp
    src/engine/PrivateCameraGpuBatch.cpp
)
target_include_directories(DetroitVRPrivateCameraGpuBatchTests PRIVATE src ${vulkan_headers_SOURCE_DIR}/include)
target_compile_definitions(DetroitVRPrivateCameraGpuBatchTests PRIVATE VK_NO_PROTOTYPES)
add_test(NAME DetroitVRQuanticCameraBlocks COMMAND DetroitVRQuanticCameraBlocksTests)
add_test(NAME DetroitVRQuanticCameraPacket COMMAND DetroitVRQuanticCameraPacketTests)
add_test(NAME DetroitVRPrivateCameraGpuBatch COMMAND DetroitVRPrivateCameraGpuBatchTests)

add_executable(DetroitVRPrivateCameraFamilyTests
    tests/PrivateCameraFamilyTests.cpp
    src/common/PrivateCameraFamily.cpp
    src/common/StereoCameraMath.cpp
)
target_include_directories(DetroitVRPrivateCameraFamilyTests PRIVATE
    src ${glm_headers_SOURCE_DIR}
)
target_compile_definitions(DetroitVRPrivateCameraFamilyTests PRIVATE
    GLM_FORCE_RADIANS GLM_FORCE_DEPTH_ZERO_TO_ONE
)
add_test(NAME DetroitVRPrivateCameraFamily COMMAND DetroitVRPrivateCameraFamilyTests)
find_package(Python3 QUIET COMPONENTS Interpreter)
add_executable(DetroitVRPrivateTemporalResetConstantsTests tests/PrivateTemporalResetConstantsTests.cpp)
target_include_directories(DetroitVRPrivateTemporalResetConstantsTests PRIVATE src)
add_test(NAME DetroitVRPrivateTemporalResetConstants COMMAND DetroitVRPrivateTemporalResetConstantsTests)
add_executable(DetroitVRPrivateSsrRayConstantsTests tests/PrivateSsrRayConstantsTests.cpp)
target_include_directories(DetroitVRPrivateSsrRayConstantsTests PRIVATE src)
add_test(NAME DetroitVRPrivateSsrRayConstants COMMAND DetroitVRPrivateSsrRayConstantsTests)

add_executable(DetroitVRStereoCameraMathTests
    tests/StereoCameraMathTests.cpp
    src/common/Config.cpp
    src/common/StereoCameraMath.cpp
    src/common/UiQuadLayout.cpp
)
target_include_directories(DetroitVRStereoCameraMathTests PRIVATE
    src
    ${glm_headers_SOURCE_DIR}
)
target_compile_definitions(DetroitVRStereoCameraMathTests PRIVATE
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
)
add_test(
    NAME DetroitVRStereoCameraMath
    COMMAND DetroitVRStereoCameraMathTests
)
add_executable(DetroitVRPrivateReflectionOpticsTests
    tests/PrivateReflectionOpticsTests.cpp src/common/StereoCameraMath.cpp)
target_include_directories(DetroitVRPrivateReflectionOpticsTests PRIVATE src ${glm_headers_SOURCE_DIR})
add_test(NAME DetroitVRPrivateReflectionOptics COMMAND DetroitVRPrivateReflectionOpticsTests)

add_executable(DetroitVRQuanticNativeQuarantineTests
    tests/QuanticNativeQuarantineTests.cpp
    src/engine/QuanticCoherentStereoBridge.cpp
)
target_include_directories(DetroitVRQuanticNativeQuarantineTests PRIVATE src)
add_test(
    NAME DetroitVRQuanticNativeQuarantine
    COMMAND DetroitVRQuanticNativeQuarantineTests
)
