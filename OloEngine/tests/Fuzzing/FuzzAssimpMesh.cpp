// =============================================================================
// FuzzAssimpMesh.cpp
//
// libFuzzer harness for Assimp's in-memory importer. Mesh assets (FBX, glTF
// binary + JSON, VRM, OBJ, COLLADA, PLY) are routinely downloaded,
// redistributed, and opened by the editor — a malformed file must never crash
// the engine or leak memory. Assimp is built with only those importers
// (cmake/triplets/shared/assimp-importers.cmake), so this harness covers
// exactly the parsers the engine can reach; the rest of Assimp's CVE-heavy
// importer list (MDL, MD2, LWO, IFC, X, BVH, ...) is not compiled in. We drive
// `ReadFileFromMemory` with arbitrary bytes so ASan / UBSan observe the full
// import pipeline.
//
// The harness tries the same byte buffer with the extension hints of the
// formats the engine opens, plus "" for Assimp's signature probe, which a
// .gltf or .glb reaches when both glTF importers decline it. All standard
// post-processing flags are disabled — we want to fuzz the
// importers, not the triangulator.
// =============================================================================

#include "OloEnginePCH.h"
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <cstddef>
#include <cstdint>

namespace
{
    // Format hints passed as the `pHint` parameter. Empty string lets Assimp
    // sniff the content; explicit hints force specific parsers. glb and vrm
    // reach the same glTF importers as gltf.
    const char* const kHints[] = { "", "obj", "gltf", "fbx", "dae", "ply" };

    constexpr unsigned int kFlags = 0; // No post-processing — fuzz the parser.
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    // Keep the buffer small enough that the driver does not OOM under ASan
    // (which inflates working-set ~3x). A fresh Assimp::Importer is created
    // per hint so one hint's parser state cannot contaminate the next.
    if (size == 0 || size > static_cast<size_t>(4 * 1024 * 1024))
        return 0;

    for (const char* hint : kHints)
    {
        Assimp::Importer importer;
        // Return value is owned by the importer; we intentionally ignore it.
        (void)importer.ReadFileFromMemory(data, size, kFlags, hint);
    }
    return 0;
}
