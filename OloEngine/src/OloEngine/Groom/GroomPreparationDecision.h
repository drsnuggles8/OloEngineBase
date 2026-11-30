#pragma once

#include "OloEngine/Core/Base.h"

namespace OloEngine
{
    // =========================================================================
    // What a coat changing tier does with the work its new tier needs (#1839,
    // #1895): build it here, in the frame, or hand it to a worker and keep
    // drawing what it drew. Pure, so the decision is pinned on the CPU and a
    // regression to the inline build fails there, not only in a GPU capture.
    // GroomRenderPass::ResolveRestPreparation and AcquireCoatVolume act on it.
    // =========================================================================

    /// A coat's REST strand stream for the tier it asks for (#1839).
    enum class GroomRestPreparationAction : u8
    {
        BuildHere,        ///< drawn as asked: built (or resident) on the main thread
        IntegrateNow,     ///< its prepared vertices are uploaded: the rest is built this frame
        StartAndKeepTier, ///< send the walk to a worker; draw the tier it drew
        KeepTier          ///< a worker has it (or no slot is free): draw the tier it drew
    };

    struct GroomRestPreparationState
    {
        bool OnWorker = true;             ///< the worker path is on (tests may turn it off)
        bool StreamResident = false;      ///< the tier's stream is already built
        bool PreparationExists = false;   ///< a worker has, or had, this stream
        bool PreparationFailed = false;   ///< ...and could not prepare it
        bool PreparationUploaded = false; ///< ...and its vertices are on the GPU
        bool IntegrationGranted = false;  ///< this frame may still build one prepared stream
        bool HasPreviousTier = false;     ///< the tier it drew is still built and still valid
        u32 InFlight = 0;
        u32 InFlightCap = 0;
    };

    [[nodiscard]] constexpr GroomRestPreparationAction DecideGroomRestPreparation(
        const GroomRestPreparationState& state) noexcept
    {
        if (!state.OnWorker || state.StreamResident)
        {
            return GroomRestPreparationAction::BuildHere;
        }
        if (state.PreparationExists && state.PreparationFailed)
        {
            return GroomRestPreparationAction::BuildHere; // said when it failed; built as before
        }
        if (state.PreparationExists && state.PreparationUploaded && state.IntegrationGranted)
        {
            return GroomRestPreparationAction::IntegrateNow;
        }
        if (!state.HasPreviousTier)
        {
            return GroomRestPreparationAction::BuildHere; // a first build: staged, inline (#1591)
        }
        if (!state.PreparationExists && state.InFlight < state.InFlightCap)
        {
            return GroomRestPreparationAction::StartAndKeepTier;
        }
        return GroomRestPreparationAction::KeepTier;
    }

    /// A coat that needs a self-shadow volume of its own (#1895): baked at
    /// rest, or from its drawn pose.
    enum class GroomCoatPreparationAction : u8
    {
        BakeHere,       ///< baked on the main thread this frame, as before
        InstallNow,     ///< the worker's volume landed: installed this frame
        StartAndBorrow, ///< send the bake to a worker; draw the previous tier's volume
        WaitOnBorrowed  ///< a worker has it (or no slot is free): draw the previous tier's volume
    };

    struct GroomCoatPreparationState
    {
        bool OnWorker = true;
        /// A worker can make this bake: a rest bake (the walk is the asset's),
        /// or a pose bake whose drawn pose this frame has (copied to the job).
        bool WorkerCanBake = false;
        /// It holds no volume of its own: a new tier's entry. A coat whose own
        /// volume is merely out of date keeps drawing it under the count budget.
        bool HasOwnVolume = false;
        /// It draws, or could draw, the volume its previous tier baked.
        bool HasPreviousVolume = false;
        bool PreparationExists = false;
        bool PreparationFailed = false;
        bool PreparationLanded = false;
        bool InstallGranted = false;
        u32 InFlight = 0;
        u32 InFlightCap = 0;
    };

    [[nodiscard]] constexpr GroomCoatPreparationAction DecideGroomCoatPreparation(
        const GroomCoatPreparationState& state) noexcept
    {
        if (!state.OnWorker || !state.WorkerCanBake || state.HasOwnVolume || !state.HasPreviousVolume)
        {
            return GroomCoatPreparationAction::BakeHere; // an arrival has nothing to draw meanwhile
        }
        if (state.PreparationExists)
        {
            if (state.PreparationFailed)
            {
                return GroomCoatPreparationAction::BakeHere;
            }
            return state.PreparationLanded && state.InstallGranted ? GroomCoatPreparationAction::InstallNow
                                                                   : GroomCoatPreparationAction::WaitOnBorrowed;
        }
        return state.InFlight < state.InFlightCap ? GroomCoatPreparationAction::StartAndBorrow
                                                  : GroomCoatPreparationAction::WaitOnBorrowed;
    }
} // namespace OloEngine
