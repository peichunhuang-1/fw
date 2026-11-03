#include "fw/ros/box_node.hpp"

#include <cstring>

#include <rclcpp/serialization.hpp>

#include "fw/ros/envelope.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace fw::ros {
namespace {

class RosClock final : public Clock {
public:
    explicit RosClock(rclcpp::Clock::SharedPtr clock) : clock_(std::move(clock)) {}
    Time now() const override { return Time{clock_->now().nanoseconds()}; }

private:
    rclcpp::Clock::SharedPtr clock_;
};

Container::Options options_for(rclcpp_lifecycle::LifecycleNode& node) {
    Container::Options o;
    o.clock = std::make_shared<RosClock>(node.get_clock());
    auto logger = node.get_logger();
    o.log = [logger](Severity s, const std::string& m) {
        switch (s) {
            case Severity::info: RCLCPP_INFO(logger, "%s", m.c_str()); break;
            case Severity::warning: RCLCPP_WARN(logger, "%s", m.c_str()); break;
            case Severity::error: RCLCPP_ERROR(logger, "%s", m.c_str()); break;
        }
    };
    return o;
}

// The node is named after its box; mirrors Container's choice of the graph's only box
std::string node_name(const GraphSpec& g, const std::string& box) {
    if (!box.empty()) return box;
    if (g.boxes.size() == 1) return g.boxes.begin()->first;
    return kDefaultBox;
}

rclcpp::QoS qos_of(const RemoteEndpoint& ep) {
    rclcpp::QoS q{rclcpp::KeepLast(ep.depth)};
    if (ep.reliability == Reliability::reliable) q.reliable();
    else q.best_effort();
    if (ep.durability == Durability::transient_local) q.transient_local();  // the last value for later boxes
    else q.durability_volatile();
    return q;
}

rclcpp::QoS qos_of(const RosEndpoint& ep) {
    rclcpp::QoS q{rclcpp::KeepLast(ep.depth)};
    if (ep.reliability == Reliability::reliable) q.reliable();
    else q.best_effort();
    if (ep.durability == Durability::transient_local) q.transient_local();
    else q.durability_volatile();
    return q;
}

const char* policy_name(rmw_qos_policy_kind_t k) {
    switch (k) {
        case RMW_QOS_POLICY_RELIABILITY: return "reliability";
        case RMW_QOS_POLICY_DURABILITY: return "durability";
        case RMW_QOS_POLICY_DEADLINE: return "deadline";
        case RMW_QOS_POLICY_LIVELINESS: return "liveliness";
        case RMW_QOS_POLICY_LIFESPAN: return "lifespan";
        case RMW_QOS_POLICY_HISTORY: return "history";
        case RMW_QOS_POLICY_DEPTH: return "depth";
        default: return "a QoS policy";
    }
}

// Copies serialized bytes into a SerializedMessage
void to_message(void* ctx, const std::uint8_t* data, std::size_t size) {
    auto* m = static_cast<rclcpp::SerializedMessage*>(ctx);
    m->reserve(size);
    auto& raw = m->get_rcl_serialized_message();
    std::memcpy(raw.buffer, data, size);
    raw.buffer_length = size;
}

}  // namespace

BoxNode::BoxNode(GraphSpec graph, std::string box, const rclcpp::NodeOptions& options)
    : rclcpp_lifecycle::LifecycleNode(node_name(graph, box), options), box_(std::move(graph), [&] {
          auto o = options_for(*this);
          o.box = box;
          o.egress = [this](std::size_t i, const AnyMsg& m) { return send(i, m); };
          o.ros_egress = [this](std::size_t i, const AnyMsg& m) { send_ros(i, m); };
          o.ros_call = [this](std::size_t i, const AnyMsg& m, RosCallDone done) { return forward(i, m, std::move(done)); };
          o.tap_sink = [this](std::size_t i, const TapEndpoint& ep, const AnyMsg& m, const std::uint8_t* d, std::size_t n) {
              tap(i, ep, m, d, n);
          };
          return o;
      }()) {}

BoxNode::CallbackReturn BoxNode::result(Result r, const char* transition) {
    switch (r) {
        case Result::ok: return CallbackReturn::SUCCESS;
        case Result::error: return CallbackReturn::FAILURE;
        case Result::restart_required:
            // Threads cannot be stopped in process; fw_agent restarts the box (§5, M4)
            RCLCPP_FATAL(get_logger(), "%s: stop_timeout exceeded, the process must be restarted", transition);
            return CallbackReturn::ERROR;
    }
    return CallbackReturn::ERROR;
}

void BoxNode::open_remote() {
    const auto outs = box_.remote_outputs();
    for (const auto& ep : outs) {
        auto o = std::make_unique<Out>();
        o->ep = ep;
        o->pub = create_generic_publisher(ep.topic, kEnvelopeType, qos_of(ep));
        outs_.push_back(std::move(o));
    }
    const auto ins = box_.remote_inputs();
    for (std::size_t i = 0; i < ins.size(); ++i) {
        auto in = std::make_shared<In>();
        in->ep = ins[i];
        in->index = i;
        if (!in->ep.latest) subscribe(in);  // latest inputs subscribe while active (on_activate)
        ins_.push_back(in);
    }

    // ROS services (§4.7)
    const auto sins = box_.ros_services_in();
    for (std::size_t i = 0; i < sins.size(); ++i) {
        const auto* ops = static_cast<const ServiceOps*>(sins[i].ops);
        auto on_request = [this, i, ops](std::shared_ptr<void> request, ServiceOps::Respond respond) {
            box_.call_ros(i, std::move(request), [ops, respond](CallStatus s, AnyMsg response, std::string error) {
                if (s == CallStatus::ok) {
                    respond(response.data.get());
                } else if (ops->error_response) {
                    auto r = ops->error_response(s, error);
                    respond(r.get());
                }  // no on_error: no response (counted by the core)
            });
        };
        srv_ins_.push_back({sins[i], ops->serve(*this, sins[i].service, on_request)});
    }
    for (const auto& ep : box_.ros_services_out())
        srv_outs_.push_back({ep, static_cast<const ServiceOps*>(ep.ops)->client(*this, ep.service)});

    // ROS boundary ports (§4.7 §4.12): the port's own .msg type
    const auto routs = box_.ros_outputs();
    for (std::size_t i = 0; i < routs.size(); ++i) {
        auto o = std::make_unique<RosOut>();
        o->ep = routs[i];
        if (o->ep.tf) {
            auto& pub = o->ep.topic == "/tf_static" ? tf_static_pub_ : tf_pub_;
            if (!pub) pub = create_publisher<tf2_msgs::msg::TFMessage>(o->ep.topic, qos_of(o->ep));
            ros_outs_.push_back(std::move(o));
            continue;
        }
        rclcpp::PublisherOptions po;
        po.event_callbacks.incompatible_qos_callback = [this, i, topic = o->ep.topic](rclcpp::QOSOfferedIncompatibleQoSInfo& e) {
            const std::string p = policy_name(e.last_policy_kind);
            RCLCPP_WARN(get_logger(), "ROS output %s: a subscriber requests incompatible %s", topic.c_str(), p.c_str());
            box_.note_ros_out(i, RosEvent::qos_incompatible, p);
        };
        o->pub = create_generic_publisher(o->ep.topic, std::string(o->ep.wire), qos_of(o->ep), po);
        ros_outs_.push_back(std::move(o));
    }
    const auto rins = box_.ros_inputs();
    for (std::size_t i = 0; i < rins.size(); ++i) {
        auto in = std::make_shared<RosIn>();
        in->ep = rins[i];
        in->index = i;
        rclcpp::SubscriptionOptions so;
        so.event_callbacks.incompatible_qos_callback = [this, i, topic = in->ep.topic](rclcpp::QOSRequestedIncompatibleQoSInfo& e) {
            const std::string p = policy_name(e.last_policy_kind);
            RCLCPP_WARN(get_logger(), "ROS input %s: a publisher offers incompatible %s", topic.c_str(), p.c_str());
            box_.note_ros_in(i, RosEvent::qos_incompatible, p);
        };
        in->sub = create_generic_subscription(in->ep.topic, std::string(in->ep.wire), qos_of(in->ep),
                                              [this, in](std::shared_ptr<rclcpp::SerializedMessage> m) { receive_ros(*in, *m); },
                                              so);
        ros_ins_.push_back(in);
    }
}

void BoxNode::send_tf(const RosOut& o, const AnyMsg& msg) {
    // Through the port's codec (TypeAdapter types and stamp: envelope included), then as a TFMessage
    rclcpp::SerializedMessage bytes;
    o.ep.codec->to_cdr(msg.data.get(), o.ep.stamp == RosStamp::envelope ? &msg.stamp : nullptr, &to_message, &bytes);
    tf2_msgs::msg::TFMessage tf;
    if (o.ep.wire == TypeId("geometry_msgs/msg/TransformStamped")) {
        tf.transforms.resize(1);
        rclcpp::Serialization<geometry_msgs::msg::TransformStamped>().deserialize_message(&bytes, &tf.transforms[0]);
    } else {
        rclcpp::Serialization<tf2_msgs::msg::TFMessage>().deserialize_message(&bytes, &tf);
    }
    if (o.ep.topic != "/tf_static") {
        tf_pub_->publish(tf);
        return;
    }
    std::lock_guard<std::mutex> lk(tf_static_mu_);  // also keeps the full sets in update order
    for (auto& t : tf.transforms) tf_static_[t.child_frame_id] = std::move(t);
    tf2_msgs::msg::TFMessage all;
    for (const auto& [child, t] : tf_static_) all.transforms.push_back(t);
    tf_static_pub_->publish(all);
}

void BoxNode::send_ros(std::size_t i, const AnyMsg& msg) {
    RosOut& o = *ros_outs_.at(i);
    if (o.ep.tf) return send_tf(o, msg);
    rclcpp::SerializedMessage out;
    o.ep.codec->to_cdr(msg.data.get(), o.ep.stamp == RosStamp::envelope ? &msg.stamp : nullptr, &to_message, &out);
    o.pub->publish(out);
}

void BoxNode::receive_ros(RosIn& in, const rclcpp::SerializedMessage& m) {
    const auto& raw = m.get_rcl_serialized_message();
    const bool want_header = in.ep.stamp != RosStamp::receive;
    Time header{};
    std::shared_ptr<void> payload;
    try {
        payload = in.ep.codec->from_cdr(raw.buffer, raw.buffer_length, want_header ? &header : nullptr);
    } catch (const std::exception&) {
        box_.note_ros_in(in.index, RosEvent::malformed);
        return;
    }
    box_.push_ros(in.index, std::move(payload), want_header ? std::optional<Time>(header) : std::nullopt);
}

std::function<void()> BoxNode::forward(std::size_t i, const AnyMsg& request, RosCallDone done) {
    const SrvOut& o = srv_outs_.at(i);
    const auto* ops = static_cast<const ServiceOps*>(o.ep.ops);
    if (!ops->ready(o.client)) {
        done(CallStatus::unavailable, {}, "external service " + o.ep.service + " is not available");
        return {};
    }
    return ops->send(o.client, request.data.get(),
                     [done, type = o.ep.response, stamp = request.stamp](std::shared_ptr<void> response) {
                         done(CallStatus::ok, AnyMsg{type, stamp, nullptr, std::move(response)}, {});
                     });
}

void BoxNode::tap(std::size_t i, const TapEndpoint& ep, const AnyMsg& msg, const std::uint8_t* data, std::size_t size) {
    if (ep.record) {
        if (!recorder_) {
            auto logger = get_logger();
            recorder_ = std::make_unique<TapRecorder>(box_.box_spec().tap_dir, box_.box(),
                                                      [logger](const std::string& m) { RCLCPP_WARN(logger, "%s", m.c_str()); });
        }
        recorder_->write(i, ep, get_clock()->now().nanoseconds(), msg.stamp.ns, data, size);
        std::lock_guard<std::mutex> lk(tap_file_mu_);
        if (tap_file_.empty()) tap_file_ = recorder_->path();
    }
    if (ep.publish) {
        auto& pub = tap_pubs_[i];
        if (!pub) pub = create_generic_publisher(ep.topic, std::string(ep.schema), rclcpp::QoS(10).reliable().durability_volatile());
        rclcpp::SerializedMessage m;
        to_message(&m, data, size);
        pub->publish(m);
    }
}

std::string BoxNode::tap_file() const {
    std::lock_guard<std::mutex> lk(tap_file_mu_);
    return tap_file_;
}

void BoxNode::subscribe(const std::shared_ptr<In>& in) {
    in->last_seq = 0;  // a new subscription: the sequence starts over, no loss is counted
    // The callback holds the In, so a callback still running while the box is cleaned up stays valid
    in->sub = create_generic_subscription(in->ep.topic, kEnvelopeType, qos_of(in->ep),
                                          [this, in](std::shared_ptr<rclcpp::SerializedMessage> m) { receive(*in, *m); });
}

void BoxNode::close_remote() {
    tap_pubs_.clear();
    if (recorder_) recorder_->close();  // the box's tap thread has stopped (cleanup)
    recorder_.reset();
    srv_ins_.clear();
    srv_outs_.clear();
    tf_pub_.reset();
    tf_static_pub_.reset();
    {
        std::lock_guard<std::mutex> lk(tf_static_mu_);
        tf_static_.clear();
    }
    ros_ins_.clear();
    ros_outs_.clear();
    ins_.clear();
    outs_.clear();
}

std::size_t BoxNode::send(std::size_t i, const AnyMsg& msg) {
    Out& o = *outs_.at(i);
    rclcpp::SerializedMessage out;
    struct Ctx {
        rclcpp::SerializedMessage* out;
        std::int64_t stamp;
        TypeId type;
    } ctx{&out, msg.stamp.ns, o.ep.wire};
    o.ep.codec->to_cdr(
        msg.data.get(), nullptr,
        [](void* c, const std::uint8_t* data, std::size_t size) {
            auto* x = static_cast<Ctx*>(c);
            encode_envelope(*x->out, x->stamp, x->type, data, size);
        },
        &ctx);
    std::lock_guard<std::mutex> lk(o.mu);
    set_envelope_seq(out, ++o.seq);
    o.pub->publish(out);
    return out.size();
}

void BoxNode::receive(In& in, const rclcpp::SerializedMessage& m) {
    EnvelopeView v;
    if (!decode_envelope(m, v)) {
        box_.note_remote(in.index, RemoteEvent::malformed);
        return;
    }
    // Sequence: a gap is loss on the way; a smaller number means the sender was restarted (§4.3). A latest
    // subscription keeps only the newest message, so what it skips is not loss
    if (!in.ep.latest && in.last_seq && v.seq > in.last_seq + 1)
        box_.note_remote(in.index, RemoteEvent::lost, v.seq - in.last_seq - 1);
    in.last_seq = v.seq;
    if (v.type != in.ep.wire) {
        box_.note_remote(in.index, RemoteEvent::type_mismatch);
        if (!in.type_logged) {
            in.type_logged = true;
            RCLCPP_ERROR(get_logger(), "%s carries %.*s but this box expects %.*s; the boxes run different block "
                         "versions (further mismatches are counted, not logged)",
                         in.ep.topic.c_str(), static_cast<int>(v.type.size()), v.type.data(),
                         static_cast<int>(in.ep.wire.size()), in.ep.wire.data());
        }
        return;
    }
    std::shared_ptr<void> payload;
    try {
        payload = in.ep.codec->from_cdr(v.payload, v.size, nullptr);
    } catch (const std::exception&) {
        box_.note_remote(in.index, RemoteEvent::malformed);
        return;
    }
    box_.push_remote(in.index, AnyMsg{in.ep.type, Time{v.stamp}, nullptr, std::move(payload)});
}

BoxNode::CallbackReturn BoxNode::on_configure(const rclcpp_lifecycle::State&) {
    const auto r = box_.configure();
    if (r != Result::ok) return result(r, "configure");
    try {
        open_remote();
    } catch (const std::exception& e) {
        RCLCPP_ERROR(get_logger(), "configure: cannot create the box's topics: %s (cross-box topics need fw_msgs "
                     "installed and sourced; ROS boundary topics need their message packages)", e.what());
        close_remote();
        box_.cleanup();
        return CallbackReturn::FAILURE;
    }
    return CallbackReturn::SUCCESS;
}

// Cross-box latest inputs subscribe while active: a new transient_local subscription gets the source's last
// message, so updates refused while inactive are not missed (§4.3)
BoxNode::CallbackReturn BoxNode::on_activate(const rclcpp_lifecycle::State&) {
    const auto r = box_.activate();
    if (r == Result::ok)
        for (auto& in : ins_)
            if (in->ep.latest) subscribe(in);
    return result(r, "activate");
}

BoxNode::CallbackReturn BoxNode::on_deactivate(const rclcpp_lifecycle::State&) {
    for (auto& in : ins_)
        if (in->ep.latest) in->sub.reset();
    return result(box_.deactivate(), "deactivate");
}

BoxNode::CallbackReturn BoxNode::on_cleanup(const rclcpp_lifecycle::State&) {
    const auto r = box_.cleanup();
    close_remote();
    return result(r, "cleanup");
}

BoxNode::CallbackReturn BoxNode::on_shutdown(const rclcpp_lifecycle::State&) {
    const auto r = box_.shutdown();
    if (r != Result::restart_required) close_remote();  // workers left behind may still send
    return result(r, "shutdown");
}
BoxNode::CallbackReturn BoxNode::on_error(const rclcpp_lifecycle::State&) {
    // Recover only when the box is in a state the core can still clean up; otherwise stay finalized
    return box_.state() == LifecycleState::needs_restart ? CallbackReturn::FAILURE : CallbackReturn::SUCCESS;
}

}  // namespace fw::ros
