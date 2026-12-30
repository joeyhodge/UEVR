include_guard(GLOBAL)

option(UEVR_ENABLE_TRACY "Build a separate on-demand Tracy diagnostic backend" OFF)

# UEVR owns the one static client, including the client used by embedded UESDK.
set(UESDK_FETCH_TRACY OFF CACHE BOOL "Use UEVR's TracyClient" FORCE)
set(TRACY_STATIC ON CACHE BOOL "" FORCE)
set(TRACY_ENABLE "${UEVR_ENABLE_TRACY}" CACHE BOOL "" FORCE)
set(TRACY_LTO OFF CACHE BOOL "" FORCE)
set(TRACY_CALLSTACK "" CACHE STRING "" FORCE)
set(TRACY_NO_EXIT OFF CACHE BOOL "" FORCE)
set(TRACY_FIBERS OFF CACHE BOOL "" FORCE)
set(TRACY_CLIENT_PYTHON OFF CACHE BOOL "" FORCE)
set(TRACY_Fortran OFF CACHE BOOL "" FORCE)

# No remote discovery, code transfer, crash-handler replacement or system-wide
# tracing in the injected client. Normal builds receive none of these defines.
foreach(option IN ITEMS
    TRACY_ON_DEMAND
    TRACY_MANUAL_LIFETIME
    TRACY_ONLY_LOCALHOST
    TRACY_ONLY_IPV4
    TRACY_NO_BROADCAST
    TRACY_NO_CODE_TRANSFER
    TRACY_NO_CRASH_HANDLER
    TRACY_NO_SYSTEM_TRACING
    TRACY_NO_CONTEXT_SWITCH
    TRACY_NO_SAMPLING
    TRACY_NO_VSYNC_CAPTURE
    TRACY_NO_FRAME_IMAGE
    TRACY_NO_CALLSTACK
    TRACY_TIMER_FALLBACK)
    set(${option} "${UEVR_ENABLE_TRACY}" CACHE BOOL "" FORCE)
endforeach()

function(uevr_configure_tracy_client)
    get_target_property(tracy_version TracyClient VERSION)
    if(NOT tracy_version STREQUAL "0.15.1")
        message(FATAL_ERROR "UEVR requires Tracy 0.15.1; refresh any FETCHCONTENT_SOURCE_DIR_TRACY override.")
    endif()
    if(UEVR_ENABLE_TRACY)
        # v0.15.1 still requires both macros for explicit lifetime management,
        # although TRACY_DELAYED_INIT is no longer a CMake option.
        target_compile_definitions(TracyClient PUBLIC TRACY_DELAYED_INIT NOMINMAX)
    endif()
endfunction()
