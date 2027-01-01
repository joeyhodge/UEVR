set(UEVR_QV_EMBED_ZIP "" CACHE FILEPATH "Official Quad-Views-Foveated v2.0.1 Embed archive (optional)")
set(UEVR_QV_PREVIEW_ROOT "" CACHE PATH "Developer-only: reviewed Quad-Views-Foveated ReleaseEmbed checkout")
set(UEVR_QV_PREVIEW_DLL_SHA256 "" CACHE STRING "Expected SHA256 of the locally built preview DLL")
add_library(quad-protocol STATIC QuadLayer.cpp QuadProtocol.cpp QuadTemporal.cpp)
target_compile_features(quad-protocol PUBLIC cxx_std_23)
target_include_directories(quad-protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quad-protocol PUBLIC openxr_loader PRIVATE bcrypt)
target_compile_definitions(quad-protocol PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(uevr PRIVATE UEVR_ENABLE_QUAD_VIEWS=1)
# Pilot builds only. Ordinary UEVR still builds the unmodified hook paths.
target_compile_definitions(safetyhook PRIVATE UEVR_SERIALIZE_PAGE_WRITERS=1)
target_link_libraries(uevr PRIVATE quad-protocol)
target_sources(uevr PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/QuadEngine.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/QuadPlanar.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/QuadLink52.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/QuadLink57.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/QuadShadow52.cpp")

# Never download or install a layer, write registry keys or modify a user's settings.
if(UEVR_QV_PREVIEW_ROOT)
    if(UEVR_QV_EMBED_ZIP)
        message(FATAL_ERROR "Use a separate build tree for the preview, not the official archive")
    endif()
    include(PreviewLayer.cmake)
elseif(UEVR_QV_EMBED_ZIP)
    if(EXISTS "${CMAKE_BINARY_DIR}/bin/uevr/quad-views-layer/settings-quadviews.cfg")
        message(FATAL_ERROR "Unexpected IPC config in the stock layer package; use a fresh build tree")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${UEVR_QV_EMBED_ZIP}")
    file(SHA256 "${UEVR_QV_EMBED_ZIP}" archive_sha)
    if(NOT archive_sha STREQUAL "8c66601a3e403605690d74461c08187da9770443ac2f06660205032921e4ae69")
        message(FATAL_ERROR "Expected the unmodified Quad-Views-Foveated v2.0.1 Embed archive")
    endif()
    configure_file(README.md "${CMAKE_BINARY_DIR}/bin/uevr/Quad-Views.md" COPYONLY)
    file(ARCHIVE_EXTRACT INPUT "${UEVR_QV_EMBED_ZIP}"
        DESTINATION "${CMAKE_BINARY_DIR}/bin/uevr/quad-views-layer"
        PATTERNS LICENSE THIRD_PARTY XR_APILAYER_MBUCCHIA_quad_views_foveated.dll
            XR_APILAYER_MBUCCHIA_quad_views_foveated.json)
endif()

if(UEVR_BUILD_COMPATIBILITY_TESTS)
    add_executable(quad-preflight EXCLUDE_FROM_ALL QuadPreflight.cpp)
    target_compile_features(quad-preflight PRIVATE cxx_std_23)
    target_link_libraries(quad-preflight PRIVATE version)
    add_executable(quad-startup-tests StartupTests.cpp)
    target_link_libraries(quad-startup-tests PRIVATE safetyhook)
    add_test(NAME quad-startup-tests COMMAND quad-startup-tests)
    set_tests_properties(quad-startup-tests PROPERTIES TIMEOUT 20)
    add_executable(quad-contract-tests QuadTests.cpp)
    add_dependencies(quad-contract-tests quad-startup-tests)
    target_link_libraries(quad-contract-tests PRIVATE quad-protocol)
    if(UEVR_QV_PREVIEW_ROOT)
        target_include_directories(quad-contract-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/client")
    endif()
    add_test(NAME quad-contract-tests COMMAND quad-contract-tests)
    if(UEVR_QV_EMBED_ZIP OR UEVR_QV_PREVIEW_ROOT)
        add_test(NAME quad-layer-tests COMMAND quad-contract-tests
            "${CMAKE_BINARY_DIR}/bin/uevr/quad-views-layer")
        add_test(NAME quad-package-tests COMMAND "${CMAKE_COMMAND}"
            "-Darchive=${UEVR_QV_EMBED_ZIP}" "-Dexpected=${archive_sha}"
            "-Dpreview=${UEVR_QV_PREVIEW_ROOT}" "-Dpreview_hash=${preview_hash}"
            "-Doutput=${CMAKE_BINARY_DIR}/bin/uevr" -P "${CMAKE_CURRENT_SOURCE_DIR}/VerifyPackage.cmake")
    endif()
endif()
