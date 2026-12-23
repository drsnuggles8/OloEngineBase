#include "OloEnginePCH.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"

// FoliageComponent's special members. They destroy or release the Ref<FoliageRenderer>, so they
// need the complete type, and FoliageRenderer.h is kept out of Components.h.

namespace OloEngine
{
    FoliageComponent::FoliageComponent() = default;
    FoliageComponent::~FoliageComponent() = default;

    FoliageComponent::FoliageComponent(const FoliageComponent& other)
        : m_Layers(other.m_Layers), m_Enabled(other.m_Enabled)
    {
        // Runtime state intentionally NOT copied — force rebuild
    }

    FoliageComponent& FoliageComponent::operator=(const FoliageComponent& other)
    {
        if (this != &other)
        {
            m_Layers = other.m_Layers;
            m_Enabled = other.m_Enabled;
            m_Renderer = nullptr;
            m_NeedsRebuild = true;
        }
        return *this;
    }

    FoliageComponent::FoliageComponent(FoliageComponent&&) noexcept = default;
    FoliageComponent& FoliageComponent::operator=(FoliageComponent&&) noexcept = default;
} // namespace OloEngine
