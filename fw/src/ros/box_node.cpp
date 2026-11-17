#include "fw/ros/box_node.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <thread>

#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/serialization.hpp>
#include <rosgraph_msgs/msg/clock.hpp>

#include "fw/registry.hpp"
#include "fw/ros/envelope.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace fw::ros {
namespace {

// A recording's open chunk is written when it is this old, full or not (TapRecorder::flush_older): what a box
// that ends abnormally can lose of a recording with little data
constexpr std::chrono::seconds kRecordingChunkAge{1};


class RosClock final : public Clock {
public:
    explicit RosClock(rclcpp::Clock::SharedPtr clock) : clock_(std::move(clock)) {}
    Time now() const override { return Time{clock_->now().nanoseconds()}; }
    bool simulated() const override { return clock_->ros_time_is_active(); }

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

// An upper bound of the callback groups the box needs: two per cross-box connection into it (a latest and a
// trigger / sync subscription at most), one per ROS input port and one per ROS service block
std::size_t groups_needed(const GraphSpec& g, const std::string& box) {
    const std::string me = node_name(g, box);
    std::map<std::string, std::string> box_of;
    for (const auto& b : g.blocks) box_of[b.name] = b.box.empty() ? std::string(kDefaultBox) : b.box;
    auto block_of = [](const std::string& ref) { return ref.substr(0, ref.find('.')); };
    std::size_t n = 0;
    for (const auto& e : g.edges) {
        const auto from = box_of.find(block_of(e.from)), to = box_of.find(block_of(e.to));
        if (from != box_of.end() && to != box_of.end() && to->second == me && from->second != me) n += 3;  // + its flow
    }
    for (const auto& b : g.blocks) {
        if (box_of[b.name] != me) continue;
        const auto* d = Registry::instance().find(b.type);
        if (!d) continue;
        if (d->kind == BlockKind::ros_input) n += d->outputs.size();
        if (d->kind == BlockKind::ros_service_in || d->kind == BlockKind::ros_service_out) n += 1;
    }
    return n;
}

bool declares_restart_process(const GraphSpec& g, const std::string& box) {
    const std::string me = node_name(g, box);
    for (const auto& b : g.blocks) {
        if ((b.box.empty() ? std::string(kDefaultBox) : b.box) != me) continue;
        const auto* d = Registry::instance().find(b.type);
        if (d && d->options.restart_process) return true;
    }
    return false;
}

BoxNode::BoxNode(GraphSpec graph, std::string box, const rclcpp::NodeOptions& options)
    : BoxNode(Prepared{groups_needed(graph, box), declares_restart_process(graph, box), std::move(graph)}, std::move(box),
              options) {}

BoxNode::BoxNode(Prepared p, std::string box, const rclcpp::NodeOptions& options)
    : rclcpp_lifecycle::LifecycleNode(node_name(p.graph, box), options), box_(std::move(p.graph), [&] {
          auto o = options_for(*this);
          o.box = box;
          o.egress = [this](std::size_t i, const AnyMsg& m) { return send(i, m); };
          o.before_start = [this] { return before_start(); };
          o.ros_egress = [this](std::size_t i, const AnyMsg& m) { send_ros(i, m); };
          o.ros_call = [this](std::size_t i, const AnyMsg& m, RosCallDone done) { return forward(i, m, std::move(done)); };
          o.tap_sink = [this](std::size_t i, const TapEndpoint& ep, const AnyMsg& m, const std::uint8_t* d, std::size_t n) {
              tap(i, ep, m, d, n);
          };
          o.tap_tick = [this] {  // the tap thread, as tap(): the only user of recorder_ while the box runs
              if (recorder_) recorder_->flush_older(kRecordingChunkAge);
          };
          o.health_changed = [this] { publish_diagnostics(); };
          o.clock_sink = [this](Time t) { publish_clock(t); };
          o.remote_output_ended = [this](std::size_t i) {
              {
                  std::lock_guard<std::mutex> lk(flow_mu_);
                  if (i < outs_.size()) outs_[i]->ended = true;
              }
              publish_flow();
          };
          o.stop_request = [this](const std::string&) {
              // Not in place: the request comes from the scheduler, and deactivate drains it
              std::lock_guard<std::mutex> lk(stopper_mu_);
              if (stopper_.joinable()) stopper_.detach();  // a previous stop has long finished
              stopper_ = std::thread([this] {
                  if (get_current_state().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE) deactivate();
              });
          };
          return o;
      }()),
      restart_process_(p.restart_process) {
    for (std::size_t i = 0; i < p.groups; ++i)
        groups_.push_back(create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive));
    diag_group_ = create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive);
    diag_pub_ = rclcpp::create_publisher<diagnostic_msgs::msg::DiagnosticArray>(*this, "/diagnostics", rclcpp::QoS(10));
    diag_timer_ = create_wall_timer(std::chrono::seconds(1), [this] { publish_diagnostics(); }, diag_group_);
    // Simulated time (§4.3): every /clock update reaches PERIOD. A jump callback runs after the node's clock took
    // the new time (a /clock subscription of our own might run before it); any change counts as a jump here.
    rcl_jump_threshold_t any;
    any.on_clock_change = true;
    any.min_forward.nanoseconds = 1;
    any.min_backward.nanoseconds = -1;
    clock_jump_ = get_clock()->create_jump_callback(nullptr, [this](const rcl_time_jump_t&) { box_.clock_changed(); }, any);
    flow_group_ = create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive);
    flow_timer_ = create_wall_timer(std::chrono::milliseconds(50), [this] { check_eos_deadlines(); }, flow_group_);
}

// The time an mcap driver plays (§4.7): /clock for the other boxes, and this node's clock at once (a ROS time
// override, as the time source would set it from /clock)
void BoxNode::publish_clock(Time t) {
    std::lock_guard<std::mutex> lk(clock_mu_);
    if (!clock_pub_) clock_pub_ = rclcpp::create_publisher<rosgraph_msgs::msg::Clock>(*this, "/clock", rclcpp::ClockQoS());
    rosgraph_msgs::msg::Clock m;
    m.clock = rclcpp::Time(t.ns);
    clock_pub_->publish(m);
    if (get_clock()->ros_time_is_active()) rcl_set_ros_time_override(get_clock()->get_clock_handle(), t.ns);
}

// ---- a job's start and end across boxes (§4.3) ----

std::string BoxNode::receivers_missing() {
    std::string missing;
    auto check = [&](const auto& pub, const std::string& topic, const std::vector<std::string>& boxes, rclcpp::DurabilityPolicy durability) {
        std::vector<rclcpp::TopicEndpointInfo> infos;
        try {
            infos = get_subscriptions_info_by_topic(topic);
        } catch (const std::exception&) {  // the graph is being updated: asked again
        }
        std::size_t present = 0;
        for (const auto& b : boxes) {
            // By name, with the durability of a trigger / sync subscription: someone else's subscriber, or the box's
            // latest one, does not mean this box takes the data
            const bool there = std::any_of(infos.begin(), infos.end(), [&](const auto& i) {
                return i.node_name() == b && i.qos_profile().durability() == durability;
            });
            if (there) ++present;
            else missing += (missing.empty() ? "" : ", ") + b + " (" + topic + ")";
        }
        // The graph says it exists; the publisher must have matched it too, or what it sends now is lost
        if (present == boxes.size() && pub->get_subscription_count() < boxes.size())
            missing += (missing.empty() ? "" : ", ") + std::string("matching ") + topic;
    };
    std::vector<std::string> all;
    for (const auto& o : outs_) {
        check(o->pub, o->ep.topic, o->ep.receivers, rclcpp::DurabilityPolicy::Volatile);
        for (const auto& b : o->ep.receivers)
            if (std::find(all.begin(), all.end(), b) == all.end()) all.push_back(b);
    }
    if (flow_pub_) check(flow_pub_, "/fw/" + box_.box() + "/flow", all, rclcpp::DurabilityPolicy::TransientLocal);
    return missing;
}

bool BoxNode::before_start() {
    if (box_.mode() != Mode::job) return true;
    for (auto& in : ins_)
        if (!in->ep.latest) subscribe(in);  // before waiting: boxes sending to each other do not wait for each other
    const auto deadline = std::chrono::steady_clock::now() + box_.box_spec().connect_timeout;
    for (;;) {
        const std::string missing = receivers_missing();
        if (missing.empty()) return true;
        if (stop_check_ && stop_check_()) return false;
        if (std::chrono::steady_clock::now() >= deadline) {
            RCLCPP_ERROR(get_logger(), "box '%s': mode: job does not start: not ready within connect_timeout: %s",
                         box_.box().c_str(), missing.c_str());
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void BoxNode::wait_acknowledged() {
    const auto deadline = std::chrono::steady_clock::now() + box_.box_spec().eos_timeout;
    auto acked = [&](rclcpp::GenericPublisher& pub, const std::string& topic) {
        try {
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - std::chrono::steady_clock::now());
            if (pub.wait_for_all_acked(std::max(left, std::chrono::nanoseconds(0)))) return;
            RCLCPP_WARN(get_logger(), "%s: a receiver did not confirm what was sent within eos_timeout", topic.c_str());
        } catch (const std::exception& e) {
            RCLCPP_WARN(get_logger(), "%s: cannot wait for receivers: %s", topic.c_str(), e.what());
        }
    };
    for (const auto& o : outs_)
        if (!o->ep.receivers.empty()) acked(*o->pub, o->ep.topic);
    if (flow_pub_) acked(*flow_pub_, "/fw/" + box_.box() + "/flow");
}

// ---- EOS across boxes (§4.3) ----

void BoxNode::publish_flow() {
    // The state is taken and published under one lock: the topic keeps only the last message (KeepLast(1)), so a
    // state taken earlier and published later would replace a newer one, and a receiver would wait for ever for an
    // end it was told and then untold (§4.3). close_remote drops the publisher under the same lock
    std::lock_guard<std::mutex> lk(flow_mu_);
    if (!flow_pub_) return;
    std::vector<FlowOutputState> outs;
    for (const auto& o : outs_) {
        std::lock_guard<std::mutex> ol(o->mu);  // seq follows the publish order
        outs.push_back({o->ep.topic, o->ended, o->seq, process_run_id()});
    }
    rclcpp::SerializedMessage m;
    encode_flow(m, box_.box(), outs);
    flow_pub_->publish(m);
}

void BoxNode::on_flow(const std::string& source, const rclcpp::SerializedMessage& m) {
    std::string box;
    std::vector<FlowOutputState> outs;
    if (!decode_flow(m, box, outs)) {
        RCLCPP_WARN(get_logger(), "malformed flow state from box '%s'", source.c_str());
        return;
    }
    std::vector<std::size_t> ended;
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        flows_[source] = std::move(outs);
        apply_flow(source, ended);
    }
    for (auto i : ended) box_.remote_input_ended(i);  // without flow_mu_: it may end our outputs (publish_flow)
}

void BoxNode::apply_flow(const std::string& source, std::vector<std::size_t>& ended) {
    const auto it = flows_.find(source);
    if (it == flows_.end() || box_.state() != LifecycleState::active) return;
    for (const auto& st : it->second) {
        if (!st.ended) continue;  // a new round of the sender does not revive an ended input (§4.3)
        for (auto& in : ins_) {
            // A latest input as well: its subscription (from activate on) gets the sender's last message, the
            // one the state names, or there is none
            if (in->ep.topic != st.topic || in->eos_reported) continue;
            if (!in->eos_target) {
                in->eos_target = In::Target{st.run, st.sent};  // only messages of that run count (§4.3)
                in->eos_deadline = std::chrono::steady_clock::now() +
                                   std::chrono::duration_cast<std::chrono::steady_clock::duration>(box_.box_spec().eos_timeout);
            }
            if (check_eos(*in)) ended.push_back(in->index);
        }
    }
}

void BoxNode::In::note_seen(std::uint64_t run, std::uint64_t seq) {
    if (seen[0].run == run) {
        seen[0].seq = std::max(seen[0].seq, seq);
    } else if (seen[1].run == run) {
        seen[1].seq = std::max(seen[1].seq, seq);
    } else {
        seen[1] = seen[0];
        seen[0] = {run, seq};
    }
}

std::uint64_t BoxNode::In::seen_of(std::uint64_t run) const {
    for (const auto& s : seen)
        if (s.run == run) return s.seq;
    return 0;
}

bool BoxNode::check_eos(In& in) {
    if (in.eos_reported || !in.eos_target) return false;
    if (in.seen_of(in.eos_target->run) < in.eos_target->seq) return false;
    in.eos_reported = true;
    return true;
}

void BoxNode::check_eos_deadlines() {
    std::vector<std::pair<std::size_t, std::string>> late;
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        const auto now = std::chrono::steady_clock::now();
        for (auto& in : ins_) {
            if (in->eos_reported || !in->eos_target) continue;
            if (check_eos(*in)) {
                late.push_back({in->index, {}});
                continue;
            }
            if (now < in->eos_deadline) continue;
            const auto seen = in->seen_of(in->eos_target->run);
            const auto missing = in->eos_target->seq > seen ? in->eos_target->seq - seen : 0;
            in->eos_reported = true;
            if (in->ep.latest) {  // only its last message matters, and what a latest input skips is not loss
                late.push_back({in->index, in->ep.topic + ": its last message did not arrive within eos_timeout; "
                                                          "the latest input ends with the value it has"});
                continue;
            }
            box_.note_remote(in->index, RemoteEvent::lost, missing);
            late.push_back({in->index, in->ep.topic + ": the last " + std::to_string(missing) +
                                           " message(s) did not arrive within eos_timeout; it ends without them"});
        }
    }
    for (auto& [index, why] : late) {
        if (!why.empty()) RCLCPP_WARN(get_logger(), "EOS on %s", why.c_str());
        box_.remote_input_ended(index);
    }
}

BoxNode::~BoxNode() {
    clock_jump_.reset();  // before box_ goes
    std::lock_guard<std::mutex> lk(stopper_mu_);
    if (stopper_.joinable()) stopper_.join();
}

void BoxNode::publish_diagnostics() {
    using diagnostic_msgs::msg::DiagnosticStatus;
    auto level = [](Health h) {
        return h == Health::ok ? DiagnosticStatus::OK : h == Health::degraded ? DiagnosticStatus::WARN : DiagnosticStatus::ERROR;
    };
    const auto s = box_.stats();
    diagnostic_msgs::msg::DiagnosticArray a;
    a.header.stamp = now();
    DiagnosticStatus box;
    box.name = "fw/" + box_.box();
    box.hardware_id = box_.box();
    box.level = level(s.box_health);
    box.message = s.box_health == Health::ok ? "ok" : s.box_message;
    a.status.push_back(box);
    for (const auto& h : s.health) {
        DiagnosticStatus d;
        d.name = "fw/" + box_.box() + "/" + h.block;
        d.hardware_id = box_.box();
        d.level = level(h.health);
        d.message = h.health == Health::ok ? "ok" : h.message;
        for (const auto& e : h.sources) {
            diagnostic_msgs::msg::KeyValue kv;
            kv.key = to_string(e.source);
            kv.value = std::string(to_string(e.health)) + ": " + e.message;
            d.values.push_back(kv);
        }
        if (h.restarts) {
            diagnostic_msgs::msg::KeyValue kv;
            kv.key = "restarts";
            kv.value = std::to_string(h.restarts);
            d.values.push_back(kv);
        }
        a.status.push_back(std::move(d));
    }
    diag_pub_->publish(a);
}

BoxNode::CallbackReturn BoxNode::result(Result r, const char* transition) {
    switch (r) {
        case Result::ok: return CallbackReturn::SUCCESS;
        case Result::error: return CallbackReturn::FAILURE;
        case Result::restart_required:
            // Threads cannot be stopped in process; the outer fw_container restarts the box (§5, M4 S8)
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
    if (!outs.empty()) {  // our EOS state (§4.3): the current one only, for receivers that start later
        rclcpp::QoS q{rclcpp::KeepLast(1)};
        q.reliable().transient_local();
        flow_pub_ = create_generic_publisher("/fw/" + box_.box() + "/flow", kFlowType, q);
    }
    const auto ins = box_.remote_inputs();
    for (std::size_t i = 0; i < ins.size(); ++i) {
        auto in = std::make_shared<In>();
        in->ep = ins[i];
        in->index = i;
        // Latest inputs subscribe while active (on_activate), a job's others as it starts (before_start)
        if (!in->ep.latest && box_.mode() != Mode::job) subscribe(in);
        ins_.push_back(in);
    }
    // The senders of our inputs: their EOS state. Of latest inputs too: a value that was never sent is not waited
    // for once its output ended (§4.3)
    std::set<std::string> sources;
    for (const auto& in : ins_) {
        const auto& t = in->ep.topic;  // /fw/<box>/<block>/<port>
        const auto a = t.find('/', 1), b = a == std::string::npos ? a : t.find('/', a + 1);
        if (b != std::string::npos) sources.insert(t.substr(a + 1, b - a - 1));
    }
    for (const auto& src : sources) {
        rclcpp::QoS q{rclcpp::KeepLast(1)};
        q.reliable().transient_local();
        rclcpp::SubscriptionOptions so;
        so.callback_group = take_group();
        flow_subs_.push_back(create_generic_subscription(
            "/fw/" + src + "/flow", kFlowType, q,
            [this, src](std::shared_ptr<rclcpp::SerializedMessage> m) { on_flow(src, *m); }, so));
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
        srv_ins_.push_back({sins[i], ops->serve(*this, sins[i].service, take_group(), on_request)});
    }
    for (const auto& ep : box_.ros_services_out())
        srv_outs_.push_back({ep, static_cast<const ServiceOps*>(ep.ops)->client(*this, ep.service, take_group())});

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
        in->group = take_group();
        so.callback_group = in->group;
        so.event_callbacks.incompatible_qos_callback = [this, i, topic = in->ep.topic](rclcpp::QOSRequestedIncompatibleQoSInfo& e) {
            const std::string p = policy_name(e.last_policy_kind);
            RCLCPP_WARN(get_logger(), "ROS input %s: a publisher offers incompatible %s", topic.c_str(), p.c_str());
            box_.note_ros_in(i, RosEvent::qos_incompatible, p);
        };
        in->lane = box_.ingress_lane(in->ep.depth);
        in->sub = create_generic_subscription(in->ep.topic, std::string(in->ep.wire), qos_of(in->ep),
                                              [this, in](std::shared_ptr<rclcpp::SerializedMessage> m) { receive_ros(in, std::move(m)); },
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

// The data executor thread: the bytes go to the input's lane (§8 ROS 邊界的執行緒); stamp: receive is taken here
void BoxNode::receive_ros(const std::shared_ptr<RosIn>& in, std::shared_ptr<rclcpp::SerializedMessage> m) {
    const Time received = box_.now();
    auto work = [this, in, m, received] { deliver_ros(*in, *m, received); };
    auto dropped = [this, in] { box_.note_ros_in(in->index, RosEvent::dropped); };
    if (!box_.post_ingress(*in->lane, std::move(work), std::move(dropped))) deliver_ros(*in, *m, received);  // counted
}

void BoxNode::deliver_ros(RosIn& in, const rclcpp::SerializedMessage& m, Time received) {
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
    box_.push_ros(in.index, std::move(payload), want_header ? std::optional<Time>(header) : std::nullopt, received);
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
            auto rec = box_.tap_recording();
            recorder_ = std::make_unique<TapRecorder>(rec ? rec->path : std::string(), box_.box(),
                                                      [logger](const std::string& m) { RCLCPP_WARN(logger, "%s", m.c_str()); }, rec);
        }
        recorder_->write(i, ep, get_clock()->now().nanoseconds(), msg.stamp.ns, data, size);
        std::lock_guard<std::mutex> lk(tap_file_mu_);
        if (tap_file_.empty()) tap_file_ = recorder_->path();
    }
    if (ep.publish) {
        auto& pub = tap_pubs_[i];
        if (!pub) {  // a behavior block's tree info and checkpoint: the last one stays for late subscribers (§4.13, M9)
            auto qos = ep.port == "_tree_info" || ep.port == "_checkpoint" ? rclcpp::QoS(1).reliable().transient_local()
                                               : rclcpp::QoS(10).reliable().durability_volatile();
            pub = create_generic_publisher(ep.topic, std::string(ep.schema), qos);
        }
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
    in->last_run = 0;
    // The callback holds the In, so a callback still running while the box is cleaned up stays valid
    if (!in->group) in->group = take_group();  // kept by the In: a latest input resubscribes in the same group
    if (!in->lane) in->lane = box_.ingress_lane(in->ep.depth);
    rclcpp::SubscriptionOptions so;
    so.callback_group = in->group;
    in->sub = create_generic_subscription(in->ep.topic, kEnvelopeType, qos_of(in->ep),
                                          [this, in](std::shared_ptr<rclcpp::SerializedMessage> m) { receive(in, std::move(m)); },
                                          so);
}

rclcpp::CallbackGroup::SharedPtr BoxNode::take_group() {
    if (next_group_ == groups_.size()) {  // groups_needed undercounted: a framework bug, reported, still served
        RCLCPP_ERROR(get_logger(), "fw: more callback groups needed than created at construction (%zu); please report",
                     groups_.size());
        groups_.push_back(create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive));
    }
    return groups_[next_group_++];
}

void BoxNode::close_remote() {
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        flow_subs_.clear();
        flows_.clear();
        flow_pub_.reset();
    }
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
    // A subscription's callback holds its In: drop the subscription first, or the two keep each other (and the node
    // base, and the Context) alive for ever, still taking messages. A callback that is running keeps both until it
    // returns: the executor holds the subscription meanwhile
    for (auto& in : ros_ins_) in->sub.reset();
    for (auto& in : ins_) in->sub.reset();
    ros_ins_.clear();
    ros_outs_.clear();
    ins_.clear();
    outs_.clear();
    next_group_ = 0;  // the groups stay with the node; the next configure reuses them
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
            encode_envelope(*x->out, x->stamp, process_run_id(), x->type, data, size);
        },
        &ctx);
    std::lock_guard<std::mutex> lk(o.mu);
    set_envelope_seq(out, ++o.seq);
    o.pub->publish(out);
    return out.size();
}

// The data executor thread: the envelope's header and loss here, the rest on the input's lane (§8 ROS 邊界的執行緒)
void BoxNode::receive(const std::shared_ptr<In>& in, std::shared_ptr<rclcpp::SerializedMessage> m) {
    EnvelopeView v;
    if (!decode_envelope(*m, v)) {
        box_.note_remote(in->index, RemoteEvent::malformed);
        return;
    }
    // Sequence: a gap is loss on the way; a new run id means the sender was restarted and counts afresh (§4.3). A
    // latest subscription keeps only the newest message, so what it skips is not loss
    if (!in->ep.latest && in->last_seq && in->last_run == v.run && v.seq > in->last_seq + 1)
        box_.note_remote(in->index, RemoteEvent::lost, v.seq - in->last_seq - 1);
    in->last_seq = v.seq;
    in->last_run = v.run;
    auto work = [this, in, m] { deliver(*in, *m); };
    // Given up for a newer one of the same input: that one is noted seen after it is delivered (the highest number
    // counts), so the end still waits for it
    auto dropped = [this, in] { box_.note_remote(in->index, RemoteEvent::dropped); };
    if (!box_.post_ingress(*in->lane, std::move(work), std::move(dropped))) deliver(*in, *m);  // not active: counted
}

void BoxNode::deliver(In& in, const rclcpp::SerializedMessage& m) {
    EnvelopeView v;
    if (!decode_envelope(m, v)) return;  // decoded once already by receive()
    // EOS (§4.3): only once this message is in the box (or turned away) does it count as seen, so the end never
    // overtakes it, from here or from the flow callback and the timer
    struct Seen {
        BoxNode& node;
        In& in;
        std::uint64_t run, seq;
        ~Seen() {
            bool ended;
            {
                std::lock_guard<std::mutex> lk(node.flow_mu_);
                in.note_seen(run, seq);
                ended = node.check_eos(in);  // the sender may have reported this as its last message
            }
            if (ended) node.box_.remote_input_ended(in.index);
        }
    } seen{*this, in, v.run, v.seq};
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
    if (restart_needed_) {
        RCLCPP_ERROR(get_logger(), "configure: a block of this box declares RESTART_PROCESS and the box was cleaned up; "
                     "it configures again only in a new process (fw_container restarts it, §5)");
        return CallbackReturn::FAILURE;
    }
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
    {
        std::lock_guard<std::mutex> lk(flow_mu_);  // a new round (§4.3 EOS): nothing ended yet
        for (auto& o : outs_) o->ended = false;
        for (auto& in : ins_) {
            in->eos_target.reset();
            in->eos_reported = false;
            // A latest input subscribes anew below and gets the sender's last message again: its end waits for
            // that, not for what an earlier subscription saw
            if (in->ep.latest) in->seen[0] = in->seen[1] = {};
        }
    }
    const auto r = box_.activate();
    if (r != Result::ok && box_.state() == LifecycleState::active) {  // before_start said no: nothing started
        on_deactivate(rclcpp_lifecycle::State{});
        return CallbackReturn::FAILURE;
    }
    if (r == Result::ok) {
        for (auto& in : ins_)
            if (in->ep.latest) subscribe(in);
        publish_flow();  // receivers that keep an earlier round's state see it reset
        std::vector<std::size_t> ended;
        {
            std::lock_guard<std::mutex> lk(flow_mu_);
            for (const auto& [src, st] : flows_) apply_flow(src, ended);  // the senders' states, received before
        }
        for (auto i : ended) box_.remote_input_ended(i);
    }
    return result(r, "activate");
}

BoxNode::CallbackReturn BoxNode::on_deactivate(const rclcpp_lifecycle::State&) {
    const bool job = box_.mode() == Mode::job;
    for (auto& in : ins_)
        if (in->ep.latest || job) in->sub.reset();
    const auto r = box_.deactivate();
    if (job && r == Result::ok) wait_acknowledged();
    return result(r, "deactivate");
}

BoxNode::CallbackReturn BoxNode::on_cleanup(const rclcpp_lifecycle::State&) {
    const auto r = box_.cleanup();
    close_remote();
    if (restart_process_) restart_needed_ = true;  // even after a failed cleanup: this process is not clean (§5)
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
