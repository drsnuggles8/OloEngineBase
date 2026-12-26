// OLO_TEST_LAYER: plumbing
// Compiled into OloEngine-Tests (not Kestrel-Tests) by this directory's
// CMakeLists.txt: names KESTREL's module to the play-and-film tool, so a plan can
// open Kestrel.oloproj (docs/guides/play-and-film.md). It registers nothing until
// a film asks for a project, so ordinary engine tests still run with no module.
#include "OloEnginePCH.h"

#include "../../../../OloEngine/tests/Rendering/Film/Film.h"

#include "OloEngine/Project/GameModule/GameModule.h"

namespace
{
    [[maybe_unused]] const bool s_Named = []
    {
        OloEngine::Tests::Film::LinkedGameModule() = { "Kestrel", &OloEngine::RegisterGameModule };
        return true;
    }();
} // namespace
