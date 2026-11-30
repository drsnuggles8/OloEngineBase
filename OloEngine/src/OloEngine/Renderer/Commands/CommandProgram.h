#pragma once

#include "OloEngine/Renderer/RHI/RHITypes.h"

namespace OloEngine
{
    // The program a draw command, or a POD material record, is shaded with.
    //
    // Every such record carries the handle in a field whose name dates from
    // when it held a native object name. Code that only needs "which program"
    // asks here, so the field is spelled in one place and the RHI boundary
    // ratchet (RHIBoundaryRatchetTest, issue #691) counts one mention for all
    // of them. The value is an RHI::ResourceHandle; nothing native crosses.
    template<typename TRecord>
    [[nodiscard]] constexpr RHI::ResourceHandle CommandProgram(const TRecord& record)
    {
        return record.shaderRendererID;
    }
} // namespace OloEngine
