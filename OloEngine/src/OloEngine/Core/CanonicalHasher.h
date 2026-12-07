#pragma once

// A deterministic hash of a sequence of typed values, for digests of simulation
// state (issue #1841): two processes that write the same values in the same order
// get the same 64-bit result, however the values were laid out in memory.
//
// What makes it canonical:
//
//   - every value is written as its own bytes, little-endian, at its declared
//     width: no struct padding, no pointer, no host-dependent layout reaches the
//     hash;
//   - floats are canonicalised first: -0 is written as +0, and every NaN as the
//     one quiet NaN (0x7FC00000 for f32, 0x7FF8000000000000 for f64). Values that
//     compare equal hash equal, and a NaN's payload bits (which differ between
//     compilers and instruction sets for the same computation) never reach the
//     hash. NaNs are counted, so a caller can say that state held one;
//   - strings are written as a u64 byte count followed by the bytes, and a
//     section as a marker byte followed by its name the same way, so two
//     adjacent variable-length values can never be read as a different split.
//
// The values carry no type tags: the caller's written definition of its digest
// fixes the sequence of writes, and a different sequence is a different digest
// version. The hash is XXH64 (Hash::XXH64Stream) with the given seed.
//
// This is generic engine code: which state a game digests, and in which order,
// is the game's definition (for KESTREL: OloEditor/KestrelProject/docs/validation/deterministic-core.md).

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Hash.h"

#include <string_view>

namespace OloEngine
{
    class CanonicalHasher
    {
      public:
        explicit CanonicalHasher(u64 seed = 0) noexcept;

        void WriteBool(bool value) noexcept;
        void WriteU8(u8 value) noexcept;
        void WriteU16(u16 value) noexcept;
        void WriteU32(u32 value) noexcept;
        void WriteU64(u64 value) noexcept;
        void WriteI32(i32 value) noexcept;
        void WriteI64(i64 value) noexcept;
        void WriteF32(f32 value) noexcept;
        void WriteF64(f64 value) noexcept;
        void WriteString(std::string_view value) noexcept;

        // Starts a named part of the digest. Moving a value from one section to
        // another changes the result even when the byte sequence would not.
        void BeginSection(std::string_view name) noexcept;

        // The hash of everything written so far. The hasher stays usable: further
        // writes continue the same sequence.
        [[nodiscard]] u64 Finish() const noexcept;

        // NaNs written so far (each was hashed as the canonical NaN).
        [[nodiscard]] u64 GetNaNCount() const noexcept
        {
            return m_NaNCount;
        }

        // Bytes written so far, after canonicalisation.
        [[nodiscard]] u64 GetByteCount() const noexcept
        {
            return m_ByteCount;
        }

        // The bit patterns WriteF32 / WriteF64 hash for a value.
        [[nodiscard]] static u32 CanonicalBits(f32 value) noexcept;
        [[nodiscard]] static u64 CanonicalBits(f64 value) noexcept;

      private:
        void Append(const void* data, sizet size) noexcept;

        Hash::XXH64Stream m_Stream;
        // Writes are a few bytes each; batching them before the stream keeps the
        // per-value cost to a copy.
        u8 m_Buffer[256]{};
        u32 m_BufferUsed = 0;
        u64 m_NaNCount = 0;
        u64 m_ByteCount = 0;
    };
} // namespace OloEngine
