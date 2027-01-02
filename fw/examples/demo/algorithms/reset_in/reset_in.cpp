// reset_in: a ROS service that a block of the graph answers (chapter 08). The graph names it and its timeout
#include "fw/fw.hpp"
#include "fw/ros/service.hpp"
#include <std_srvs/srv/trigger.hpp>

namespace {
// The call in the graph did not end ok. A ROS service has no way to say so: the response has to
void on_reset_error(fw::CallStatus status, const std::string& error, std_srvs::srv::Trigger::Response& response) {
    response.success = false;
    response.message = error.empty() ? fw::to_string(status) : error;
}
}  // namespace

FW_REGISTER_ROS_SERVICE_IN(reset_in, std_srvs::srv::Trigger, &on_reset_error);
