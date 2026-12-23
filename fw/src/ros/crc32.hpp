#pragma once

// The CRC-32 of zlib and mcap, by the CPU's own instructions where it has them: about ten times as fast as by tables

#include <cstddef>
#include <cstdint>

namespace fw::internal {

// crc: that of the bytes before these
std::uint32_t crc32(const void* data, std::size_t size, std::uint32_t crc = 0);

}  // namespace fw::internal
