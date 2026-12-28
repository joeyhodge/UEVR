if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The UEVR Vulkan probe currently supports Win64 only.")
endif()

# Headers only. Neither the probe nor the backend imports vulkan-1.dll.
find_path(UEVR_VULKAN_INCLUDE_DIR vulkan/vk_layer.h HINTS "$ENV{VULKAN_SDK}/Include" REQUIRED)
add_library(uevr-vulkan-layer SHARED Layer.cpp Layer.def Probe.hpp ImageNames.hpp Target.hpp Transfer.hpp Frame.hpp Readback.hpp SlateTrace.hpp)
target_compile_features(uevr-vulkan-layer PRIVATE cxx_std_20)
target_compile_definitions(uevr-vulkan-layer PRIVATE VK_NO_PROTOTYPES WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(uevr-vulkan-layer PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}" ../dependencies/submodules/UESDK/src)
set_target_properties(uevr-vulkan-layer PROPERTIES
    OUTPUT_NAME UEVRVulkanProbe
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/vulkan-probe/$<CONFIG>"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/vulkan-probe/$<CONFIG>")
foreach(asset IN ITEMS UEVRVulkanProbe.json Start-UEVRVulkanProbe.ps1 Test-UEVRVulkanSimulator.ps1 README.md)
    configure_file("${asset}" "${CMAKE_CURRENT_BINARY_DIR}/assets/${asset}" COPYONLY)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/vulkan-probe/$<CONFIG>/${asset}"
        INPUT "${CMAKE_CURRENT_BINARY_DIR}/assets/${asset}")
endforeach()

add_dependencies(uevr uevr-vulkan-layer)
target_compile_definitions(uevr PRIVATE UEVR_ENABLE_VULKAN=1)

if(UEVR_BUILD_COMPATIBILITY_TESTS)
    add_executable(uevr-vulkan-tests Tests.cpp)
    target_compile_features(uevr-vulkan-tests PRIVATE cxx_std_20)
    target_compile_definitions(uevr-vulkan-tests PRIVATE VK_NO_PROTOTYPES WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(uevr-vulkan-tests PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}" ../dependencies/submodules/UESDK/src)
    add_test(NAME uevr-vulkan-tests COMMAND uevr-vulkan-tests)

    # Manual hardware exercise, never part of the backend, default build or offline CI.
    find_library(UEVR_VULKAN_LOADER vulkan-1 HINTS "${UEVR_VULKAN_INCLUDE_DIR}/../Lib")
    if(UEVR_VULKAN_LOADER)
        add_executable(uevr-vulkan-smoke EXCLUDE_FROM_ALL Smoke.cpp)
        target_compile_features(uevr-vulkan-smoke PRIVATE cxx_std_20)
        target_compile_definitions(uevr-vulkan-smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_include_directories(uevr-vulkan-smoke PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}")
        target_link_libraries(uevr-vulkan-smoke PRIVATE "${UEVR_VULKAN_LOADER}")
        add_dependencies(uevr-vulkan-smoke uevr-vulkan-layer)
        add_executable(uevr-vulkan-simulator EXCLUDE_FROM_ALL Simulator.cpp)
        target_compile_features(uevr-vulkan-simulator PRIVATE cxx_std_20)
        target_compile_definitions(uevr-vulkan-simulator PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX XR_USE_GRAPHICS_API_VULKAN)
        target_include_directories(uevr-vulkan-simulator PRIVATE "${UEVR_VULKAN_INCLUDE_DIR}")
        target_link_libraries(uevr-vulkan-simulator PRIVATE "${UEVR_VULKAN_LOADER}" openxr_loader)
    endif()
endif()
