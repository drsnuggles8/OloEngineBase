#include "OloEnginePCH.h"
#include "OloEngine/Core/CanonicalHasher.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace OloEngine
{
    static_assert(std::endian::native == std::endian::little,
                  "CanonicalHasher writes values in native order, which must be little-endian");

    namespace
    {
        constexpr u8 kSectionMarker = 0xA5;
        constexpr u32 kCanonicalNaN32 = 0x7FC00000u;
        constexpr u64 kCanonicalNaN64 = 0x7FF8000000000000ull;
        constexpr u32 kNegativeZero32 = 0x80000000u;
        constexpr u64 kNegativeZero64 = 0x8000000000000000ull;
    } // namespace

    CanonicalHasher::CanonicalHasher(u64 seed) noexcept
        : m_Stream(seed)
    {
    }

    u32 CanonicalHasher::CanonicalBits(f32 value) noexcept
    {
        if (std::isnan(value))
            return kCanonicalNaN32;
        const u32 bits = std::bit_cast<u32>(value);
        return bits == kNegativeZero32 ? 0u : bits;
    }

    u64 CanonicalHasher::CanonicalBits(f64 value) noexcept
    {
        if (std::isnan(value))
            return kCanonicalNaN64;
        const u64 bits = std::bit_cast<u64>(value);
        return bits == kNegativeZero64 ? 0ull : bits;
    }

    void CanonicalHasher::Append(const void* data, sizet size) noexcept
    {
        m_ByteCount += size;
        if (m_BufferUsed + size > sizeof(m_Buffer))
        {
            m_Stream.Update(m_Buffer, m_BufferUsed);
            m_BufferUsed = 0;
            if (size > sizeof(m_Buffer))
            {
                m_Stream.Update(data, size);
                return;
            }
        }
        std::memcpy(m_Buffer + m_BufferUsed, data, size);
        m_BufferUsed += static_cast<u32>(size);
    }

    void CanonicalHasher::WriteBool(bool value) noexcept
    {
        WriteU8(value ? 1 : 0);
    }

    void CanonicalHasher::WriteU8(u8 value) noexcept
    {
        Append(&value, sizeof(value));
    }

    void CanonicalHasher::WriteU16(u16 value) noexcept
    {
        Append(&value, sizeof(value));
    }

    void CanonicalHasher::WriteU32(u32 value) noexcept
    {
        Append(&value, sizeof(value));
    }

    void CanonicalHasher::WriteU64(u64 value) noexcept
    {
        Append(&value, sizeof(value));
    }

    void CanonicalHasher::WriteI32(i32 value) noexcept
    {
        WriteU32(static_cast<u32>(value));
    }

    void CanonicalHasher::WriteI64(i64 value) noexcept
    {
        WriteU64(static_cast<u64>(value));
    }

    void CanonicalHasher::WriteF32(f32 value) noexcept
    {
        if (std::isnan(value))
            ++m_NaNCount;
        WriteU32(CanonicalBits(value));
    }

    void CanonicalHasher::WriteF64(f64 value) noexcept
    {
        if (std::isnan(value))
            ++m_NaNCount;
        WriteU64(CanonicalBits(value));
    }

    void CanonicalHasher::WriteString(std::string_view value) noexcept
    {
        WriteU64(static_cast<u64>(value.size()));
        if (!value.empty())
            Append(value.data(), value.size());
    }

    void CanonicalHasher::BeginSection(std::string_view name) noexcept
    {
        WriteU8(kSectionMarker);
        WriteString(name);
    }

    u64 CanonicalHasher::Finish() const noexcept
    {
        Hash::XXH64Stream stream = m_Stream;
        stream.Update(m_Buffer, m_BufferUsed);
        return stream.Digest();
    }
} // namespace OloEngine
