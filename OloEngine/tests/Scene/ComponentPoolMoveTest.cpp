// OLO_TEST_LAYER: unit
//
// ComponentPoolMoveTest — destroying one entity must not touch another entity's live
// playback.
//
// entt fills the hole a removed component leaves by moving the pool's last element into it.
// These components copy without their live player on purpose (Scene::Copy, prefabs), so one
// with no move of its own was "moved" by that copy: destroying any speaker or video screen
// cut the sound or video of whichever entity was last in the pool.

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Audio/SoundGraph/SoundGraphSound.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Video/VideoPlayer.h"

using namespace OloEngine;

namespace
{
    // `live` names the component's Ref member that holds the runtime object.
    template<typename ComponentT, typename PlayerT>
    void ExpectTheLastElementKeepsItsPlayer(Ref<PlayerT> ComponentT::* live)
    {
        Ref<Scene> scene = Scene::Create();
        Entity first = scene->CreateEntity("First");
        Entity last = scene->CreateEntity("Last");
        first.AddComponent<ComponentT>();
        last.AddComponent<ComponentT>();

        const Ref<PlayerT> player = Ref<PlayerT>::Create();
        last.GetComponent<ComponentT>().*live = player;

        scene->DestroyEntity(first);

        ASSERT_TRUE(last.HasComponent<ComponentT>());
        EXPECT_TRUE(last.GetComponent<ComponentT>().*live == player)
            << "the surviving entity lost its live player when another entity was destroyed";

        // A copy still starts without one: two entities must not drive the same player.
        const ComponentT copy = last.GetComponent<ComponentT>();
        EXPECT_FALSE(copy.*live);
    }
} // namespace

TEST(ComponentPoolMove, ASoundGraphKeepsPlayingWhenAnotherEntityIsDestroyed)
{
    ExpectTheLastElementKeepsItsPlayer(&AudioSoundGraphComponent::Sound);
}

TEST(ComponentPoolMove, AVideoOverlayKeepsPlayingWhenAnotherEntityIsDestroyed)
{
    ExpectTheLastElementKeepsItsPlayer(&VideoOverlayComponent::Player);
}

TEST(ComponentPoolMove, AVideoSurfaceKeepsPlayingWhenAnotherEntityIsDestroyed)
{
    ExpectTheLastElementKeepsItsPlayer(&VideoSurfaceComponent::Player);
}
