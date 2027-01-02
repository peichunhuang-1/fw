#pragma once
// Side: written by fw scaffold. A tree file writes its values by name (FW_ENUM); its type is demo/Side.

#include "fw/fw.hpp"

namespace demo {

enum class Side { ABOVE, BELOW };

}  // namespace demo

FW_ENUM(demo::Side, "demo/Side", ABOVE, BELOW)
