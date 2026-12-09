#pragma once

#include "OloEngine/Core/Base.h"
#include <string>
#include <string_view>

namespace OloEngine
{
    //==============================================================================
    /// Hash utility class for compile-time and runtime string hashing
    /// Currently implements FNV-1a (32-bit and 64-bit), CRC32 and
    /// XXH64 (runtime, bulk data)
    ///
    /// TODO(olbu): Future Hash Algorithm Options (as additional methods, not replacements):
    ///
    /// xxHash32 / XXH3:
    ///   - XXH64 is implemented (Hash::XXH64, Hash::XXH64Stream); the 32-bit
    ///     variant and the newer XXH3 are not
    ///   - Reference: https://xxhash.com/
    ///
    /// MurmurHash3:
    ///   - Good balance of speed vs. collision resistance
    ///   - Widely adopted, simpler implementation than xxHash
    ///   - Available in 32-bit and 128-bit variants
    ///
    /// CityHash/FarmHash:
    ///   - Google's high-performance hash functions
    ///   - Optimized for x86-64 architectures
    ///   - Excellent for bulk data processing
    ///
    /// Blake2/Blake3:
    ///   - Cryptographically secure but extremely fast
    ///   - Overkill for simple hashing, good for security-sensitive data
    ///
    /// SIMD-Optimized Variants:
    ///   - Vectorized implementations of xxHash, CRC32
    ///   - For bulk processing of many strings/data blocks
    ///
    /// Implementation Strategy:
    ///   - Keep FNV-1a as compile-time default (simple, reliable)
    ///   - Add Hash::MurmurHash3() as alternative runtime option
    ///   - Template-based: Hash::Compute<Algorithm>(data) for flexibility
    ///
    class Hash
    {
      public:
        //==============================================================================
        /// Compile-time FNV-1a hash implementation
        /// Perfect for creating compile-time identifiers from string literals
        static constexpr u32 GenerateFNVHash(std::string_view str) noexcept
        {
            constexpr u32 FNV_PRIME = 16777619u;
            constexpr u32 OFFSET_BASIS = 2166136261u;

            const sizet length = str.length();
            const char* data = str.data();

            u32 hash = OFFSET_BASIS;
            for (sizet i = 0; i < length; ++i)
            {
                hash ^= static_cast<u32>(static_cast<unsigned char>(*data++));
                hash *= FNV_PRIME;
            }

            return hash;
        }

        //==============================================================================
        /// Runtime CRC32 hash for larger strings or dynamic content
        static u32 CRC32(const char* str);
        static u32 CRC32(const std::string& string);
        static u32 CRC32(const void* data, sizet size);

        //==============================================================================
        /// Runtime FNV-1a 64-bit over raw bytes. Streamable: pass a previous
        /// result as `seed` to keep hashing across multiple buffers.
        static constexpr u64 FNV1a64OffsetBasis = 14695981039346656037ull;
        static constexpr u64 FNV1a64Prime = 1099511628211ull;

        static constexpr u64 FNV1a64(std::string_view text) noexcept
        {
            u64 hash = FNV1a64OffsetBasis;
            for (const unsigned char byte : text)
            {
                hash ^= byte;
                hash *= FNV1a64Prime;
            }
            return hash;
        }

        static u64 FNV1a64(const void* data, sizet size, u64 seed = FNV1a64OffsetBasis) noexcept
        {
            const auto* bytes = static_cast<const u8*>(data);
            u64 hash = seed;
            for (sizet i = 0; i < size; ++i)
            {
                hash ^= bytes[i];
                hash *= FNV1a64Prime;
            }
            return hash;
        }

        //==============================================================================
        /// XXH64 (xxHash, 64-bit) over raw bytes, exactly as the reference
        /// specification defines it (https://github.com/Cyan4973/xxHash/blob/dev/doc/xxhash_spec.md),
        /// so a value can be checked against any other implementation. Several
        /// times faster than FNV1a64 on long inputs; use it for bulk data such as
        /// a simulation state digest (CanonicalHasher). Not cryptographic.
        static u64 XXH64(const void* data, sizet size, u64 seed = 0) noexcept;

        /// Streaming XXH64: Update() any number of times, Digest() at any point.
        /// Feeding the same bytes in any split gives the same value as one XXH64()
        /// call over their concatenation.
        class XXH64Stream
        {
          public:
            explicit XXH64Stream(u64 seed = 0) noexcept;
            void Reset(u64 seed = 0) noexcept;
            void Update(const void* data, sizet size) noexcept;
            [[nodiscard]] u64 Digest() const noexcept;

          private:
            u64 m_Acc[4]{};
            u64 m_Seed = 0;
            u64 m_TotalLength = 0;
            u8 m_Buffer[32]{};
            u32 m_BufferSize = 0;
        };

        //==============================================================================
        /// Simple 64-bit hash for UUIDs and other numeric data
        static constexpr u64 Hash64(u64 value) noexcept
        {
            // 64-bit hash mixing function (finalizer pattern)
            value ^= value >> 33;
            value *= 0xff51afd7ed558ccdULL;
            value ^= value >> 33;
            value *= 0xc4ceb9fe1a85ec53ULL;
            value ^= value >> 33;
            return value;
        }

        //==============================================================================
        /// Combine two hash values (useful for multi-part identifiers)
        static constexpr u32 Combine(u32 hash1, u32 hash2) noexcept
        {
            return hash1 ^ (hash2 + 0x9e3779b9 + (hash1 << 6) + (hash1 >> 2));
        }
    };

} // namespace OloEngine
