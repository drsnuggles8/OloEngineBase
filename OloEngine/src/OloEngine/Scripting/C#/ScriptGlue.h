#pragma once

namespace OloEngine
{
    // TODO(olbu): Add tons of stuff from Hazel / Arc

    class ScriptGlue
    {
      public:
        static void RegisterComponents();
        static void RegisterFunctions();
        // Registers the ACTIVE native game module with the script runtime (issue
        // #1731): its generated read-only accessors, and its managed component
        // classes from the project assembly. Called after every project-assembly
        // load; a no-op when no module is active.
        static void RegisterGameModule();
    };

} // namespace OloEngine
