#pragma once

#include "OloEngine/Feedback/FeedbackPanel.h"

#include <memory>

namespace Kestrel
{
    [[nodiscard]] std::unique_ptr<OloEngine::FeedbackPanel> CreatePlaytestFeedback();
} // namespace Kestrel
