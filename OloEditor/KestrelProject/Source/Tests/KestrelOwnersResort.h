#pragma once

// The resort the owner saved in the playtest of 1 January 2027: five lifts in a real valley, two of them twins,
// with pistes that end at both of them, buildings and guests. Most faults of that playtest show in it and in none
// of the resorts tests build. It is of save version 27 and older content (KestrelModule.cpp), so it loads only as
// long as the module names both.

#include "KestrelTestSupport.h"

#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace Kestrel::Tests
{
    // Loads a copy: a load can write beside the file it reads.
    inline void LoadOwnersResort(OloEngine::Scene& scene)
    {
        const auto folder = FreshTempDir("OwnersResort");
        std::filesystem::create_directories(folder);
        const auto save = folder / "resort.olosave";
        std::filesystem::copy_file(ProjectDirectory() / "Source/Tests/Saves/resort-2027-01-01.olosave", save, std::filesystem::copy_options::overwrite_existing);
        const OloEngine::Ref<OloEngine::Scene> target(&scene);
        scene.SetRenderingEnabled(false);
        ASSERT_TRUE(OloEngine::SceneSerializer(target).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        scene.PinGameContent();
        ASSERT_EQ(OloEngine::SaveGameManager::LoadFile(scene, save), OloEngine::SaveLoadResult::Success) << OloEngine::SaveGameManager::GetLastLoadFailure().Message;
    }
} // namespace Kestrel::Tests
