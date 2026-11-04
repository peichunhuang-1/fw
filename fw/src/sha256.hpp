#pragma once

// SHA-256 (FIPS 180-4) of a byte string, as lowercase hex: the graph file's identity in a generated launch file
// (§5 fw launch).

#include <string>

namespace fw::internal {

std::string sha256_hex(const std::string& data);

}  // namespace fw::internal
