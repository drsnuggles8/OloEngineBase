#pragma once

#include <filesystem>
#include <functional>

namespace OloEngine::Tests
{
    /// Put the files under `source` into `destination`, a directory below `TempRoot()`, without copying them for every case.
    ///
    /// The first case of a process that needs a file copies it into `TempRoot()`; every staged file is a hard link to
    /// that copy. KESTREL's models and material library are 0.4 GB, and about a hundred cases stage them: as copies
    /// they were 40 GB a run, and the AMD nightly's disk stalled every test that wrote a file (#2106).
    ///
    /// A staged file therefore shares its bytes with every other case's. To change one, call `Unshare()` first. A case
    /// that writes without it fails the next case that stages the file, which gets a fresh copy.
    ///
    /// `wanted` gets each file's path relative to `source`; leave it out to stage all of them.
    /// Throws `std::filesystem::filesystem_error` when a file cannot be copied or linked.
    void StageFiles(const std::filesystem::path& source, const std::filesystem::path& destination,
                    const std::function<bool(const std::filesystem::path&)>& wanted = {});

    /// Remove a staged file, so that writing its path makes a file of its own. No effect when there is none.
    void Unshare(const std::filesystem::path& file);
} // namespace OloEngine::Tests
