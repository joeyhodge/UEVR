cmake_minimum_required(VERSION 3.18)

# This test must also run on elevated builders, where the runtime correctly
# refuses to load the layer. Compare files only; never load the vendor DLL.
file(SHA256 "${archive}" actual)
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Quad Views archive changed after configuration")
endif()

set(files LICENSE THIRD_PARTY XR_APILAYER_MBUCCHIA_quad_views_foveated.dll
    XR_APILAYER_MBUCCHIA_quad_views_foveated.json)
set(layer "${output}/quad-views-layer")
file(GLOB packaged RELATIVE "${layer}" "${layer}/*")
list(SORT files)
list(SORT packaged)
if(NOT packaged STREQUAL files)
    message(FATAL_ERROR "Incomplete or unexpected Quad Views package: ${packaged}")
endif()

function(check_copy source target)
    file(SHA256 "${source}" wanted)
    file(SHA256 "${target}" found)
    if(NOT found STREQUAL wanted)
        message(FATAL_ERROR "Packaged file differs from source: ${target}")
    endif()
endfunction()

set(reference "${CMAKE_CURRENT_BINARY_DIR}/package-reference")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${reference}" PATTERNS ${files})
foreach(name IN LISTS files)
    check_copy("${reference}/${name}" "${layer}/${name}")
endforeach()
check_copy("${CMAKE_CURRENT_LIST_DIR}/README.md" "${output}/Quad-Views.md")
