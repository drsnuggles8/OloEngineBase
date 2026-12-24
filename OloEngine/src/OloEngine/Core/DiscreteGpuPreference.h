#pragma once

// Ask a hybrid-graphics laptop's drivers to run this process on the discrete GPU.
//
// Include this header from exactly ONE translation unit of each EXECUTABLE that
// renders: the one that defines main() (EntryPoint.h for OloEditor, OloRuntime and
// OloServer; OloEngineTest.cpp for OloEngine-Tests, KestrelTestMain.cpp for
// Kestrel-Tests). The NVIDIA Optimus and AMD
// PowerXpress drivers only look for these symbols in the export table of the .exe:
// - an export from a static library is dropped, because nothing references the
//   object file that holds it, so it never reaches the linker's output;
// - a second definition in the same executable is a duplicate-symbol error.
//
// Without them, Windows starts the process on the power-saving iGPU unless the
// user has set a per-app preference. An iGPU's "VRAM" is system memory, so every
// texture and mesh counts toward the process's working set. On an RTX 5070
// Laptop + Radeon 610M machine, AssetSceneLoad.AllSandboxScenesDeserialiseThroughEditorAssetManager
// peaked at 6.0-6.3 GB on the iGPU (over the suite's 6144 MB RSS ceiling) and
// 3.65 GB on the dGPU. The GPU tests were also exercising the wrong adapter.
//
// The values are documented by the vendors:
// - NVIDIA, "Enabling High Performance Graphics Rendering on Optimus Systems"
// - AMD, "Device Selection: AmdPowerXpressRequestHighPerformance"
// A user's own choice in Windows Settings > System > Display > Graphics still wins.

#if defined(_WIN32)
extern "C"
{
    __declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif
