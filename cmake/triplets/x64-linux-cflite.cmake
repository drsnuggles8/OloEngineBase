# Match the normal Linux ports. Assimp is itself the parser under test in
# FuzzAssimpMesh, so its static archive also needs coverage and sanitizer
# instrumentation for the ClusterFuzzLite build check and runtime.
include("${CMAKE_CURRENT_LIST_DIR}/x64-linux.cmake")
list(APPEND VCPKG_HASH_ADDITIONAL_FILES "${CMAKE_CURRENT_LIST_DIR}/x64-linux.cmake")

if(PORT STREQUAL "assimp")
    list(APPEND VCPKG_ENV_PASSTHROUGH OLO_CFLITE_SANITIZER)
    if(NOT "$ENV{OLO_CFLITE_SANITIZER}" MATCHES "^(address|undefined)$")
        message(FATAL_ERROR "Set OLO_CFLITE_SANITIZER to address or undefined for the Assimp port")
    endif()
    set(_olo_assimp_flags " -fsanitize=fuzzer-no-link,$ENV{OLO_CFLITE_SANITIZER} -fno-sanitize-recover=all -fno-omit-frame-pointer")
    string(APPEND VCPKG_C_FLAGS "${_olo_assimp_flags}")
    string(APPEND VCPKG_CXX_FLAGS "${_olo_assimp_flags}")
    set(VCPKG_BUILD_TYPE release)
endif()
