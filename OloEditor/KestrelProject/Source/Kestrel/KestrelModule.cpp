#include "OloEnginePCH.h"

#include "Kestrel/KestrelModule.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"
#include "Kestrel/Simulation/KestrelFixture.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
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
        // Seed the opening book while the clock is still at the start instant.
        Kestrel::Construction::RegisterOpeningCapital(registry);
        Kestrel::RegisterClock(registry);
        Kestrel::RegisterProbe(registry);
        Kestrel::Content::RegisterContent(registry);
        Kestrel::Ledger::RegisterLedger(registry);
        Kestrel::Construction::Register(registry);
        Kestrel::PisteNetwork::RegisterNetwork(registry);
        Kestrel::GeoReference::Register(registry);
        Kestrel::Weather::Register(registry);
        registry.SetWorldStart([](Scene& scene)
                               {
                                   Kestrel::Construction::StartWorld(scene);
                                   Kestrel::GeoReference::PinAuthoredOrigin(scene); });
        registry.SetWorldRebase([](Scene& scene, const glm::vec3& shift)
                                {
                                    Kestrel::Construction::RebaseWorld(scene, shift);
                                    Kestrel::Weather::RefreshCloudDeck(scene); });

        // The digest of everything above that is authoritative state.
        Kestrel::StateDigest::RegisterStateDigest(registry);
        Kestrel::RegisterFixture(registry);

        // The playtest launcher OloRuntime runs around the shell scene. Windows
        // only, like the package that ships it.
#ifdef OLO_PLATFORM_WINDOWS
        Kestrel::RegisterPlaytestShell(registry);
#endif
    }
} // namespace OloEngine
