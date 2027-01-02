// ResetBridge: answers a std_srvs Trigger by calling the graph's own service demo::Reset (chapters 08 and 09)
#include <optional>

#include "fw/fw.hpp"
#include "types/reset.hpp"
#include <std_srvs/srv/trigger.hpp>

namespace {
class ResetBridge {
public:
    void on_request(fw::Context& ctx, const std_srvs::srv::Trigger::Request&,
                    fw::Responder<std_srvs::srv::Trigger> responder) {
        if (waiting_) return responder.fail("a reset is under way");
        waiting_.emplace(std::move(responder));  // answered when the reply comes
        ctx.call("reset", demo::Reset::Request{});
    }
    void on_reset_reply(const fw::Reply<demo::Reset>& reply) {
        if (reply.ok()) {
            std_srvs::srv::Trigger::Response response;
            response.success = true;
            response.message = std::to_string(reply.response().cleared) + " value(s) cleared";
            waiting_->reply(response);
        } else {
            waiting_->fail(reply.error());
        }
        waiting_.reset();
    }

private:
    std::optional<fw::Responder<std_srvs::srv::Trigger>> waiting_;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(ResetBridge, CALLS(("reset", demo::Reset), &ResetBridge::on_reset_reply),
                            SERVES(("request", std_srvs::srv::Trigger), &ResetBridge::on_request, USES("reset")));
