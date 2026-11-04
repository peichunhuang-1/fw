#pragma once

#include "fw/fw.hpp"

namespace sample {
struct Path {
    int length = 0;
};
struct Plan {
    struct Request {
        int goal = 0;
    };
    struct Response {
        Path path;
    };
};
struct Reset {
    struct Request {};
    struct Response {};
};
}  // namespace sample

FW_REGISTER_TYPE(sample::Path, "sample/Path")
FW_REGISTER_TYPE(sample::Plan::Request, "sample/Plan_Request")
FW_REGISTER_TYPE(sample::Plan::Response, "sample/Plan_Response")
FW_REGISTER_TYPE(sample::Reset::Request, "sample/Reset_Request")
FW_REGISTER_TYPE(sample::Reset::Response, "sample/Reset_Response")
