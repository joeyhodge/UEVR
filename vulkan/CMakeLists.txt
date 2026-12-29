if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The UEVR Vulkan probe currently supports Win64 only.")
endif()

# Headers only. Neither the probe nor the backend imports vulkan-1.dll.
find_path(UEVR_VULKAN_INCLUDE_DIR vulkan/vk_layer.h HINTS "$ENV{VULKAN_SDK}/Include" REQUIRED)
set(UEVR_VK_MATH "${CMAKE_CURRENT_SOURCE_DIR}/../dependencies/submodules/glm")
add_library(uevr-vulkan-layer SHARED Layer.cpp Layer.def Probe.hpp ImageNames.hpp Target.hpp Transfer.hpp Frame.hpp Readback.hpp SlateTrace.hpp LiveFrame.hpp VulkanHook.hpp)
target_compile_features(uevr-vulkan-layer PRIVATE cxx_std_20)
target_include_directories(uevr-vulkan-layer PRIVATE "${UEVR_VK_MATH}")
target_compile_definitions(uevr-vulkan-layer PRIVATE VK_NO_PROTOTYPES WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(uevr-vulkan-layer PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}" ../dependencies/submodules/UESDK/src)
set_target_properties(uevr-vulkan-layer PROPERTIES
    OUTPUT_NAME UEVRVulkanProbe
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/vulkan-probe/$<CONFIG>"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/vulkan-probe/$<CONFIG>")
configure_file("Start Satisfactory VR.cmd" "${CMAKE_BINARY_DIR}/Start Satisfactory VR.cmd" @ONLY NEWLINE_STYLE CRLF)
foreach(asset IN ITEMS UEVRVulkanProbe.json Start-UEVRVulkanProbe.ps1 Start-UEVRVulkanFactory.ps1 Start-UEVRSatisfactoryVR.ps1
        Test-UEVRVulkanSimulator.ps1 Test-UEVRVulkanLive.ps1 Test-UEVRVulkanCamera.ps1 Test-UEVRVulkanReceipts.ps1
        Get-UEVRVulkanInventory.ps1 Get-UEVRVulkanSlateReport.ps1 Confirm-UEVRVulkanCamera.ps1
        Start-UEVRVulkanOpenXR.ps1 README.md Compatibility.md)
    configure_file("${asset}" "${CMAKE_CURRENT_BINARY_DIR}/assets/${asset}" COPYONLY)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/vulkan-probe/$<CONFIG>/${asset}"
        INPUT "${CMAKE_CURRENT_BINARY_DIR}/assets/${asset}")
endforeach()

add_dependencies(uevr uevr-vulkan-layer)
target_compile_definitions(uevr PRIVATE UEVR_ENABLE_VULKAN=1)
target_sources(uevr PRIVATE Backend.cpp Layer.cpp Layer.def)
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/Backend.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/Layer.cpp" TARGET_DIRECTORY uevr
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON COMPILE_DEFINITIONS "VK_NO_PROTOTYPES;NOMINMAX;WIN32_LEAN_AND_MEAN"
    INCLUDE_DIRECTORIES "${UEVR_VULKAN_INCLUDE_DIR};${UEVR_VK_MATH}")

# Vulkan can load and unload a layer before a game even creates a device.
# Stage the actual backend under a reserved name: its ordinary injection
# startup thread must never run during loader discovery. No registration.
set(layer_dir "${CMAKE_BINARY_DIR}/vulkan-backend/$<CONFIG>")
add_custom_target(uevr-vulkan-backend
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${layer_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:uevr>" "${layer_dir}/UEVRBackendVulkan.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/UEVRBackendVulkan.json" "${layer_dir}"
    DEPENDS uevr VERBATIM)

find_library(UEVR_VULKAN_LOADER vulkan-1 HINTS "${UEVR_VULKAN_INCLUDE_DIR}/../Lib")
find_program(UEVR_VULKAN_GLSLC glslc HINTS "${UEVR_VULKAN_INCLUDE_DIR}/../Bin")
if(UEVR_VULKAN_LOADER AND UEVR_VULKAN_GLSLC)
    # Separate process: no Vulkan imports on DirectX backend startup, no
    # nested loader calls in the game and no shared ImGui global state.
    set(display_shader "${CMAKE_CURRENT_BINARY_DIR}/DisplayShader.inc")
    add_custom_command(OUTPUT "${display_shader}"
        COMMAND "${UEVR_VULKAN_GLSLC}" --target-env=vulkan1.1 -O -mfmt=c -DUEVR_XR_DISPLAY=1
                "${CMAKE_CURRENT_SOURCE_DIR}/Preview.comp" -o "${display_shader}"
        DEPENDS Preview.comp VERBATIM)
    add_executable(uevr-vulkan-openxr EXCLUDE_FROM_ALL OpenXRHost.cpp "${display_shader}"
        ../dependencies/submodules/imgui/backends/imgui_impl_vulkan.cpp)
    target_compile_features(uevr-vulkan-openxr PRIVATE cxx_std_20)
    target_compile_definitions(uevr-vulkan-openxr PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
        XR_USE_GRAPHICS_API_VULKAN UEVR_VK_HEADSET=1 UEVR_VK_PREVIEW_SHADER=1)
    target_include_directories(uevr-vulkan-openxr PRIVATE "${UEVR_VK_MATH}"
        "${UEVR_VULKAN_INCLUDE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(uevr-vulkan-openxr PRIVATE "${UEVR_VULKAN_LOADER}" openxr_loader imgui)
endif()

if(UEVR_BUILD_COMPATIBILITY_TESTS)
    add_executable(uevr-vulkan-tests Tests.cpp)
    target_compile_features(uevr-vulkan-tests PRIVATE cxx_std_20)
    target_include_directories(uevr-vulkan-tests PRIVATE "${UEVR_VK_MATH}")
    target_compile_definitions(uevr-vulkan-tests PRIVATE VK_NO_PROTOTYPES WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(uevr-vulkan-tests PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}" ../dependencies/submodules/UESDK/src)
    add_test(NAME uevr-vulkan-tests COMMAND uevr-vulkan-tests)
    add_test(NAME uevr-vulkan-slate-report-tests COMMAND "${UEVR_SUPPORT_PWSH}"
        -NoProfile -NonInteractive -File "${CMAKE_CURRENT_SOURCE_DIR}/SlateReportTests.ps1")
    add_test(NAME uevr-vulkan-starter-tests COMMAND "${UEVR_SUPPORT_PWSH}"
        -NoProfile -NonInteractive -File "${CMAKE_CURRENT_SOURCE_DIR}/StarterTests.ps1"
        -PackageRoot "${CMAKE_BINARY_DIR}" -Config "$<CONFIG>")

    # Manual hardware exercise, never part of the backend, default build or offline CI.
    if(UEVR_VULKAN_LOADER)
        add_executable(uevr-vulkan-smoke EXCLUDE_FROM_ALL Smoke.cpp)
        target_compile_features(uevr-vulkan-smoke PRIVATE cxx_std_20)
        target_compile_definitions(uevr-vulkan-smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_include_directories(uevr-vulkan-smoke PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}"
            "${UEVR_VK_MATH}" ../dependencies/submodules/UESDK/src)
        target_link_libraries(uevr-vulkan-smoke PRIVATE "${UEVR_VULKAN_LOADER}")
        add_dependencies(uevr-vulkan-smoke uevr-vulkan-layer)
        add_executable(uevr-vulkan-simulator EXCLUDE_FROM_ALL Simulator.cpp LiveFrame.hpp VulkanComponent.hpp
            SimulatorOverlay.hpp GpuControl.hpp SharedTransfer.hpp TransferPlan.hpp
            ../dependencies/submodules/imgui/backends/imgui_impl_vulkan.cpp)
        target_compile_features(uevr-vulkan-simulator PRIVATE cxx_std_20)
        target_include_directories(uevr-vulkan-simulator PRIVATE "${UEVR_VK_MATH}")
        target_compile_definitions(uevr-vulkan-simulator PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX XR_USE_GRAPHICS_API_VULKAN)
        target_include_directories(uevr-vulkan-simulator PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}")
        target_link_libraries(uevr-vulkan-simulator PRIVATE "${UEVR_VULKAN_LOADER}" openxr_loader imgui)
        # Only the optional simulator control uses this shader. Compile at
        # build time, never from a game, and keep the SDK off the runtime path.
        if(UEVR_VULKAN_GLSLC)
            set(preview_shader "${CMAKE_CURRENT_BINARY_DIR}/PreviewShader.inc")
            add_custom_command(OUTPUT "${preview_shader}"
                COMMAND "${UEVR_VULKAN_GLSLC}" --target-env=vulkan1.1 -O -mfmt=c
                        "${CMAKE_CURRENT_SOURCE_DIR}/Preview.comp" -o "${preview_shader}"
                DEPENDS Preview.comp VERBATIM)
            target_sources(uevr-vulkan-simulator PRIVATE "${preview_shader}")
            target_include_directories(uevr-vulkan-simulator PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
            target_compile_definitions(uevr-vulkan-simulator PRIVATE UEVR_VK_PREVIEW_SHADER=1)
        endif()
    endif()
endif()
