// The rule fixtures' own types: a call's request and response, and a project's type with no .msg form
#pragma once

#include "fw/fw.hpp"

namespace rules {
struct Plan {
    struct Request {
        int goal = 0;
    };
    struct Response {
        int length = 0;
    };
};
struct Speed {  // no TypeAdapter: it cannot be bound to the world
    double value = 0;
};
}  // namespace rules

FW_REGISTER_TYPE(rules::Plan::Request, "rules/Plan_Request")
FW_REGISTER_TYPE(rules::Plan::Response, "rules/Plan_Response")
FW_REGISTER_TYPE(rules::Speed, "rules/Speed")
