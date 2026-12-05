# Build Assimp with only the importers for the formats the engine opens:
# fbx, gltf, glb, vrm (glTF2), obj, dae (COLLADA) and ply. This list matches
# kAssimpExtensions in OloEngine/src/OloEngine/Asset/Interchange/MeshImporterRegistry.cpp.
#
# A file's extension does not bound which importer runs. When more than one
# importer claims an extension (glTF1 and glTF2 both claim .gltf and .glb) and
# none accepts the file, or no importer claims it (the registry's Assimp
# fallback takes any extension), Assimp probes every compiled-in importer by
# signature. A malformed .glb starting "quick3ds" therefore reached the Quick3D
# importer, which tried to allocate 3 TB (#1917's first batch fuzz run), and a
# CSM-looking file hung the CSM importer. Formats the engine never opens are
# not compiled in.
#
# Included from the triplets inside `if(PORT STREQUAL "assimp")`. Exporters are
# untouched: AssimpMeshExporter writes engine data, not untrusted input.
list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS
    -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF
    -DASSIMP_BUILD_FBX_IMPORTER=ON
    -DASSIMP_BUILD_GLTF_IMPORTER=ON
    -DASSIMP_BUILD_OBJ_IMPORTER=ON
    -DASSIMP_BUILD_COLLADA_IMPORTER=ON
    -DASSIMP_BUILD_PLY_IMPORTER=ON)
list(APPEND VCPKG_HASH_ADDITIONAL_FILES "${CMAKE_CURRENT_LIST_FILE}")
