#include "OloEnginePCH.h"

#include "Kestrel/KestrelModule.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Goals/KestrelGoals.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Playtest/KestrelStress.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/GroomingVisuals.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Presentation/PeopleAt.h"
#include "Kestrel/Presentation/PisteReport.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Presentation/ResortSound.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/SeasonEnd/KestrelSeasonEnd.h"
#include "Kestrel/Signs/PisteSigns.h"
#include "Kestrel/Simulation/KestrelFixture.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Project/GameModule/GameModule.h"

namespace OloEngine
{
    // Everything KESTREL adds to the engine, in one list. Components first: the
    // generated registration adds every `struct *Component` under Source/, and the
    // feature registrations after it attach save-game behaviour to them.
    void RegisterGameModule(GameModuleRegistry& registry)
    {
        RegisterGeneratedGameComponents(registry);

        Kestrel::RegisterSimulation(registry);
        // The authored site's ground, ahead of the clock's first instant.
        Kestrel::Construction::RegisterSiteSetup(registry);
        Kestrel::RegisterClock(registry);
        // Before the probe: the guest view publishes ahead of "Scripts" for the
        // HUD, as the goals are followed and the season's end is published ahead of it, and the scheduler breaks ties by
        // registration order, so a later registration would let every module system
        // registered before it run ahead of the scripts too.
        Kestrel::Guests::Register(registry);
        Kestrel::Goals::Register(registry);
        Kestrel::SeasonEnd::Register(registry);
        Kestrel::RegisterProbe(registry);
        Kestrel::Content::RegisterContent(registry);
        Kestrel::Ledger::RegisterLedger(registry);
        Kestrel::Construction::Register(registry);
        Kestrel::Names::Register(registry);
        Kestrel::Research::Register(registry);
        Kestrel::Economy::Register(registry);
        Kestrel::Reputation::Register(registry);
        Kestrel::SkiSchool::Register(registry);
        Kestrel::Lifts::Register(registry);
        Kestrel::LiftTool::Register(registry);
        Kestrel::PisteNetwork::RegisterNetwork(registry);
        Kestrel::Patrol::Register(registry);
        Kestrel::GeoReference::Register(registry);
        Kestrel::Weather::Register(registry);
        Kestrel::Snow::Register(registry);
        // Map overlays: presentation that reads the state above (#1754).
        Kestrel::Overlays::Register(registry);
        // What does not work, why and what helps (#2177): the same, for the HUD.
        Kestrel::Problems::Register(registry);
        Kestrel::PisteReport::Register(registry);
        Kestrel::GuestCrowd::Register(registry);
        Kestrel::GroomingVisuals::Register(registry);
        Kestrel::PeopleAt::Register(registry);
        Kestrel::LiftVisuals::Register(registry);
        Kestrel::BuildPreview::Register(registry);
        Kestrel::Signs::Register(registry);
        Kestrel::ResortSound::Register(registry);
        // Whether the player hid the interface (#2347), for the HUD's scripts.
        Kestrel::HiddenInterface::Register(registry);
        registry.SetFramePresentation([](Scene& scene, f32 frameSeconds)
                                      {
                                          Kestrel::BuildPreview::PresentFrame(scene);
                                          Kestrel::GuestCrowd::PresentFrame(scene, frameSeconds);
                                          Kestrel::ResortSound::PresentFrame(scene, frameSeconds); });
        Kestrel::Stress::RegisterAssets(registry);
        registry.SetWorldStart([](Scene& scene)
                               {
                                   Kestrel::Construction::StartWorld(scene);
                                   Kestrel::GeoReference::PinAuthoredOrigin(scene);
                                   // While the scene loads, not in the player's first frame.
                                   (void)Kestrel::Snow::SimulateAutumn(scene);
                                   (void)Kestrel::BuildPreview::PreloadModels(scene); });
        registry.SetWorldRebase([](Scene& scene, const glm::vec3& shift)
                                {
                                    Kestrel::Construction::RebaseWorld(scene, shift);
                                    Kestrel::Weather::RefreshCloudDeck(scene); });

        // The digest of everything above that is authoritative state, and the
        // version of the save blocks above; a save carries both (#1755).
        Kestrel::StateDigest::RegisterStateDigest(registry);
        registry.SetSaveVersion(Kestrel::kSaveVersion, Kestrel::kOldestSaveVersion);
        // The content of the owner's resorts of 1 January 2027, which the tests load. Only limits and texts
        // have changed since; every ID is still there.
        registry.AddLoadedContent("kestrel-content-v1:bdd829b2bb85f793");
        // How a world begins (the one starting-state path) and what trace
        // recording and replay read from it (issue #1849).
        Kestrel::World::Register(registry);
        Kestrel::RegisterFixture(registry);

        // The playtest launcher OloRuntime runs around the shell scene. Windows
        // only, like the package that ships it.
#ifdef OLO_PLATFORM_WINDOWS
        Kestrel::RegisterPlaytestShell(registry);
#endif
    }
} // namespace OloEngine
