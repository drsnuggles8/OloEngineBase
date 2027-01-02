#include "OloEnginePCH.h"

#include "Kestrel/Presentation/PisteReport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Network/KestrelPisteGrade.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/ScriptText.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Scene.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <cmath>
#include <vector>

namespace Kestrel::PisteReport
{
    using namespace OloEngine;

    namespace
    {
        const Construction::Record* FindPiste(const Scene& scene, u64 record)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
                return nullptr;
            const auto found = std::ranges::find(site->Records, record, &Construction::Record::Id);
            return found != site->Records.end() && found->Present && found->Trail.Piste ? &*found : nullptr;
        }

        const PisteNetwork::NamedPiste* FindNamed(const PisteNetwork::Network* network, const Construction::Record& record)
        {
            if (!network)
                return nullptr;
            const auto found = network->GetPistes().find(record.Trail.Piste);
            return found != network->GetPistes().end() ? &found->second : nullptr;
        }

        void Count(Surface& surface, Snow::Quality quality)
        {
            switch (quality)
            {
                case Snow::Quality::Powder:
                case Snow::Quality::Packed:
                    ++surface.Smooth;
                    break;
                case Snow::Quality::Crud:
                    ++surface.Bumpy;
                    break;
                case Snow::Quality::Ice:
                    ++surface.Icy;
                    break;
                case Snow::Quality::Slush:
                case Snow::Quality::Wet:
                    ++surface.Wet;
                    break;
                case Snow::Quality::Bare:
                    ++surface.Bare;
                    break;
            }
        }
    } // namespace

    std::optional<Surface> SurfaceOf(const Scene& scene, u64 record)
    {
        const auto* piste = FindPiste(scene, record);
        if (!piste)
            return std::nullopt;
        Surface surface;
        if (const auto* guests = Guests::Find(scene))
        {
            if (const auto* named = FindNamed(PisteNetwork::Find(scene), *piste))
            {
                for (const PisteNetwork::Id segment : named->Segments)
                {
                    if (const auto skiing = guests->Occupancy.find(segment); skiing != guests->Occupancy.end())
                        surface.Guests += skiing->second;
                }
            }
        }
        const auto* mountain = Snow::Find(scene);
        if (!mountain)
            return surface;
        if (const auto shift = Snow::OperationOf(*mountain, *piste))
            surface.Groomed = Snow::WasGroomed(*shift);
        // The cells the hourly measurement reads.
        const auto cells = std::ranges::find(mountain->Runs, piste->Asset, &Snow::RunCells::Asset);
        if (cells == mountain->Runs.end())
            return surface;
        for (const i32 address : cells->Addresses)
        {
            const i32 index = mountain->Grid.Index(address % Snow::kResolution, address / Snow::kResolution);
            Count(surface, Snow::Classify(mountain->Grid[index].Snow, mountain->Wear[index]));
        }
        return surface;
    }

    std::optional<Shape> ShapeOf(const Scene& scene, u64 record)
    {
        const auto* piste = FindPiste(scene, record);
        const auto* network = PisteNetwork::Find(scene);
        const auto* named = piste ? FindNamed(network, *piste) : nullptr;
        if (!named)
            return std::nullopt;

        // The line as the network measured it, one sample after another.
        struct Place
        {
            f64 Along = 0.0; // metres
            f64 Height = 0.0;
        };
        TArray<Place> line;
        Shape shape;
        std::vector<PisteNetwork::GradePoint> run;
        u32 narrowest = ~0u, widest = 0;
        const PisteNetwork::Sample* previous = nullptr;
        for (const PisteNetwork::Id segment : named->Segments)
        {
            const auto corridor = network->GetCorridors().find(segment);
            if (corridor == network->GetCorridors().end())
                return std::nullopt;
            for (const auto& sample : corridor->second.Samples)
            {
                narrowest = std::min(narrowest, static_cast<u32>(sample.Width));
                widest = std::max(widest, static_cast<u32>(sample.Width));
                Place place{ line.IsEmpty() ? 0.0 : line.Last().Along, sample.Height / 100.0 };
                if (previous)
                {
                    const f64 step = std::hypot(static_cast<f64>(sample.Position.X) - previous->Position.X, static_cast<f64>(sample.Position.Z) - previous->Position.Z) / 100.0;
                    // Two sections share the sample where they meet.
                    if (!(step > 0.0))
                        continue;
                    place.Along += step;
                }
                line.Add(place);
                run.push_back({ place.Along, place.Height });
                previous = &sample;
            }
        }
        if (line.Num() < 2)
            return std::nullopt;

        // As steep as its colour says: the same measure gave it.
        f64 steepestAt = 0.0;
        const auto content = Content::ForScene(scene);
        if (const auto* rule = content ? content->Find(named->Assessed.ToView()) : nullptr)
        {
            const auto reading = PisteNetwork::ReadGrade(*rule, run);
            shape.Steepest = static_cast<f32>(reading.Percent);
            steepestAt = run[static_cast<sizet>(reading.At)].Along;
        }
        const f64 length = line.Last().Along;
        shape.Length = static_cast<f32>(length);
        shape.Top = static_cast<f32>(line[0].Height);
        shape.Bottom = static_cast<f32>(line.Last().Height);
        shape.Narrowest = static_cast<f32>(narrowest) / 100.0f;
        shape.Widest = static_cast<f32>(widest) / 100.0f;
        shape.SteepestAt = static_cast<f32>(steepestAt / length);
        i32 at = 1;
        for (i32 i = 0; i < kProfilePoints; ++i)
        {
            const f64 along = length * i / (kProfilePoints - 1);
            while (at + 1 < line.Num() && line[at].Along < along)
                ++at;
            const auto& [from, low] = line[at - 1];
            const auto& [to, high] = line[at];
            shape.Heights.Add(static_cast<f32>(std::lerp(low, high, std::clamp((along - from) / (to - from), 0.0, 1.0))));
        }
        if (const auto content = Content::ForScene(scene))
        {
            const auto name = [&](std::string_view rule)
            {
                const auto* definition = content->Find(rule);
                return std::string(definition ? definition->GetString("Name").value_or(rule) : rule);
            };
            shape.Signed = name(named->Advertised.ToView());
            if (const auto* sign = content->Find(named->Advertised.ToView()))
                shape.Colour = glm::vec3(sign->GetVec4("Color").value_or(glm::vec4(shape.Colour, 1.0f)));
            shape.Measured = name(named->Assessed.ToView());
        }
        return shape;
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        // Mirrored by PisteFacts in Assets/Scripts/Source/UI/PisteText.cs.
        constexpr uintptr_t kSurfaceNumbers = 7, kShapeNumbers = 10;

        bool ScriptGetSurface(u64 record, MonoArray* numbers)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !numbers || mono_array_length(numbers) != kSurfaceNumbers)
                return false;
            const auto surface = SurfaceOf(*scene, record);
            if (!surface)
                return false;
            const u32 values[kSurfaceNumbers]{ surface->Smooth, surface->Bumpy, surface->Icy, surface->Wet, surface->Bare, surface->Guests, surface->Groomed ? 1u : 0u };
            for (uintptr_t i = 0; i < kSurfaceNumbers; ++i)
                mono_array_set(numbers, u32, i, values[i]);
            return true;
        }

        // The difficulty on the signs and the measured one, separated by a tab; null without a piste.
        MonoString* ScriptGetShape(u64 record, MonoArray* numbers, MonoArray* heights)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !numbers || mono_array_length(numbers) != kShapeNumbers || !heights || mono_array_length(heights) != static_cast<uintptr_t>(kProfilePoints))
                return nullptr;
            const auto shape = ShapeOf(*scene, record);
            if (!shape)
                return nullptr;
            const f32 values[kShapeNumbers]{ shape->Length, shape->Top, shape->Bottom, shape->Narrowest, shape->Widest, shape->Steepest, shape->SteepestAt,
                                             shape->Colour.r, shape->Colour.g, shape->Colour.b };
            for (uintptr_t i = 0; i < kShapeNumbers; ++i)
                mono_array_set(numbers, f32, i, values[i]);
            for (i32 i = 0; i < kProfilePoints; ++i)
                mono_array_set(heights, f32, i, shape->Heights[i]);
            return ScriptText::ToMono(ScriptText::Escape(shape->Signed) + '\t' + ScriptText::Escape(shape->Measured));
        }
    } // namespace
#endif

    void Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Piste_GetSurface", reinterpret_cast<const void*>(&ScriptGetSurface));
        registry.AddScriptBinding("Kestrel.InternalCalls::Piste_GetShape", reinterpret_cast<const void*>(&ScriptGetShape));
#endif
    }
} // namespace Kestrel::PisteReport
