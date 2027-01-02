#pragma once
// Reset: written by fw scaffold. It is a service's request and response (CALLS, SERVES: demo::Reset).

#include "fw/fw.hpp"

namespace demo {

struct Reset {
    struct Request {
        // its fields
    };
    struct Response {
        int cleared = 0;
    };
};

}  // namespace demo

FW_REGISTER_TYPE(demo::Reset::Request, "demo/Reset_Request")
FW_REGISTER_TYPE(demo::Reset::Response, "demo/Reset_Response")
