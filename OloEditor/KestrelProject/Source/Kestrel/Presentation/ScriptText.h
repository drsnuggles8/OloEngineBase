#pragma once

// Text for the C# scripts: a Mono string, and the escaping that lets one hold rows of
// tab-separated fields. OverlayDescription.Unescape reverses the escaping in C#.

#include "OloEngine/Core/Base.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <string>
#include <string_view>

namespace Kestrel::ScriptText
{
    [[nodiscard]] inline MonoString* ToMono(std::string_view text)
    {
        return OloEngine::ScriptEngine::CreateString(std::string(text).c_str());
    }

    // A tab, a line break or a backslash in a name would split its row.
    [[nodiscard]] inline std::string Escape(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (const char c : text)
        {
            switch (c)
            {
                case '\\':
                    out += "\\\\";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    break;
                default:
                    out += c;
            }
        }
        return out;
    }
} // namespace Kestrel::ScriptText
#endif
