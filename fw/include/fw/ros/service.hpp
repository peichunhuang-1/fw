#pragma once

// ROS services in the graph: built-in blocks that join external ROS services to call connections.
//
//   FW_REGISTER_ROS_SERVICE_IN(initialize_in, autoware_adapi_v1_msgs::srv::InitializeLocalization, &fill_error);
//   FW_REGISTER_ROS_SERVICE_OUT(global_loc_out, hdl_global_localization::srv::QueryGlobalLocalization);
//
//   ros_service_in  serves the ROS service and calls the graph through its CALLS port "call"
//   ros_service_out its SERVES port "serve" forwards each request to the external ROS service
//
// The service name (and for ros_service_in the call's timeout, required, and max_inflight) is set in the graph:
//   g.add("init", "initialize_in").block("init").service = {"/localization/initialize", 2s};
//
// A ROS service has no error channel. on_error, if given, fills the response sent when a call does not end ok:
//   void fill_error(fw::CallStatus status, const std::string& error, Srv::Response& response);
// Without it a failed call leaves the external client without a response (counted as unanswered).

#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include <rclcpp/rclcpp.hpp>
#include <rclcpp_lifecycle/lifecycle_node.hpp>

#include "fw/call.hpp"
#include "fw/descriptor.hpp"
#include "fw/register.hpp"

namespace fw::ros {

// Typed service operations generated in the block's .so, where the service type is known
struct ServiceOps {
    using Respond = std::function<void(const void* response)>;
    using OnRequest = std::function<void(std::shared_ptr<void> request, Respond respond)>;
    // ros_service_in: a server, in the given callback group, that hands each request to on_request; respond sends
    // the response (deferred)
    std::shared_ptr<void> (*serve)(rclcpp_lifecycle::LifecycleNode& node, const std::string& name,
                                   const rclcpp::CallbackGroup::SharedPtr& group, OnRequest on_request);
    // The response for a call that did not end ok (on_error); null without on_error
    std::shared_ptr<void> (*error_response)(CallStatus status, const std::string& error);
    // ros_service_out: a client in the given callback group; whether its service is available; sends a request
    // (done gets the response) and returns a function that forgets it while pending
    std::shared_ptr<void> (*client)(rclcpp_lifecycle::LifecycleNode& node, const std::string& name,
                                    const rclcpp::CallbackGroup::SharedPtr& group);
    bool (*ready)(const std::shared_ptr<void>& client);
    std::function<void()> (*send)(const std::shared_ptr<void>& client, const void* request,
                                  std::function<void(std::shared_ptr<void> response)> done);
};

namespace detail {

template <class Srv, auto OnError>
struct ServiceOpsFor {
    using Req = typename Srv::Request;
    using Res = typename Srv::Response;

    static std::shared_ptr<void> serve(rclcpp_lifecycle::LifecycleNode& node, const std::string& name,
                                       const rclcpp::CallbackGroup::SharedPtr& group,
                                       ServiceOps::OnRequest on_request) {
        auto holder = std::make_shared<std::weak_ptr<rclcpp::Service<Srv>>>();
        auto svc = node.create_service<Srv>(
            name,
            [holder, on_request](std::shared_ptr<rmw_request_id_t> id, std::shared_ptr<Req> req) {
                std::weak_ptr<rclcpp::Service<Srv>> weak = *holder;
                on_request(std::move(req), [weak, id](const void* response) {
                    if (auto s = weak.lock()) {
                        Res r = *static_cast<const Res*>(response);
                        s->send_response(*id, r);
                    }
                });
            },
            rmw_qos_profile_services_default, group);
        *holder = svc;
        return svc;
    }

    static std::shared_ptr<void> error_response(CallStatus status, const std::string& error) {
        auto r = std::make_shared<Res>();
        OnError(status, error, *r);
        return r;
    }

    static std::shared_ptr<void> client(rclcpp_lifecycle::LifecycleNode& node, const std::string& name,
                                        const rclcpp::CallbackGroup::SharedPtr& group) {
        return node.create_client<Srv>(name, rmw_qos_profile_services_default, group);
    }

    static bool ready(const std::shared_ptr<void>& c) {
        return std::static_pointer_cast<rclcpp::Client<Srv>>(c)->service_is_ready();
    }

    static std::function<void()> send(const std::shared_ptr<void>& c, const void* request,
                                      std::function<void(std::shared_ptr<void>)> done) {
        auto cl = std::static_pointer_cast<rclcpp::Client<Srv>>(c);
        auto req = std::make_shared<Req>(*static_cast<const Req*>(request));  // the shared request stays immutable
        auto f = cl->async_send_request(req,
                                        [done](typename rclcpp::Client<Srv>::SharedFuture fut) { done(fut.get()); });
        std::weak_ptr<rclcpp::Client<Srv>> weak = cl;
        const auto id = f.request_id;
        return [weak, id] {
            if (auto cl = weak.lock()) cl->remove_pending_request(id);
        };
    }

    static constexpr ServiceOps value() {
        ServiceOps o{&serve, nullptr, &client, &ready, &send};
        if constexpr (!std::is_same_v<decltype(OnError), std::nullptr_t>) o.error_response = &error_response;
        return o;
    }
    static inline const ServiceOps ops = value();
};

template <class Srv, auto OnError>
BlockDescriptor build_service_in(const char* name) {
    static_assert(::fw::detail::has_srv_types<Srv>::value,
                  "fw: a service type needs nested Request and Response types");
    if constexpr (!std::is_same_v<decltype(OnError), std::nullptr_t>)
        static_assert(std::is_invocable_v<decltype(OnError), CallStatus, const std::string&, typename Srv::Response&>,
                      "fw: on_error is void(fw::CallStatus, const std::string& error, Srv::Response& response)");
    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::ros_service_in;
    CallPortDesc c;
    c.name = "call";
    c.request = type_id<typename Srv::Request>();
    c.response = type_id<typename Srv::Response>();
    d.calls.push_back(c);
    d.ros_service = &ServiceOpsFor<Srv, OnError>::ops;
    d.service_error_reply = !std::is_same_v<decltype(OnError), std::nullptr_t>;
    return d;
}

template <class Srv>
BlockDescriptor build_service_out(const char* name) {
    static_assert(::fw::detail::has_srv_types<Srv>::value,
                  "fw: a service type needs nested Request and Response types");
    BlockDescriptor d;
    d.name = name;
    d.kind = BlockKind::ros_service_out;
    ServePortDesc sv;
    sv.name = "serve";
    sv.request = type_id<typename Srv::Request>();
    sv.response = type_id<typename Srv::Response>();
    d.serves.push_back(sv);
    d.ros_service = &ServiceOpsFor<Srv, nullptr>::ops;
    return d;
}

}  // namespace detail
}  // namespace fw::ros

#define FW_REGISTER_ROS_SERVICE_IN(name, Srv, ...) \
    FW_DETAIL_REGISTER((::fw::ros::detail::build_service_in<Srv, FW_DETAIL_ON_ERROR(__VA_ARGS__)>(#name)))
#define FW_DETAIL_ON_ERROR(...) FW_DETAIL_ON_ERROR_I(__VA_ARGS__ __VA_OPT__(, ) nullptr)
#define FW_DETAIL_ON_ERROR_I(first, ...) first

#define FW_REGISTER_ROS_SERVICE_OUT(name, Srv) FW_DETAIL_REGISTER((::fw::ros::detail::build_service_out<Srv>(#name)))
