#include "fw/ros/box_node.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <set>
#include <thread>

#include "../ros_names.hpp"
#include "../threads.hpp"

#include <lifecycle_msgs/msg/state.hpp>
#include <rcl/error_handling.h>
#include <rclcpp/serialization.hpp>
#include <rosgraph_msgs/msg/clock.hpp>

#include "fw/registry.hpp"
#include "fw/ros/envelope.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros/tap_recorder.hpp"
#include "shm_ring.hpp"

namespace fw::ros {

using internal::flow_topic;
using internal::source_box;

namespace {
// Guards every BoxNode's RosIn subs: set and dropped on ROS threads, read by ros_input_publishers on the lockstep
// thread. One for all nodes (a node uses it at configure, activate, deactivate, cleanup, and before its first done),
// not a member: keeps BoxNode's ABI layout unchanged
std::mutex ros_ins_mu;

// Each BoxNode's stop_box stop: closing once the node is being destroyed (no stop starts after it), running while a
// stop's thread has not finished (docs/plans/issues/2026-12-27-box-stopper-on-destroy.md). The fields are guarded by
// that node's stopper_mu_, the map by stop_states_mu. At file scope, not members: keeps BoxNode's ABI layout. A
// constructor that throws leaves its entry behind, as a new one: neither flag is set before the node is active
struct StopState {
    bool closing = false;
    bool running = false;
};
std::mutex stop_states_mu;
std::map<const BoxNode*, std::shared_ptr<StopState>> stop_states;

std::shared_ptr<StopState> stop_state_for(const BoxNode* node) {
    std::lock_guard<std::mutex> lk(stop_states_mu);
    auto& st = stop_states[node];
    if (!st) st = std::make_shared<StopState>();
    return st;
}
void erase_stop_state(const BoxNode* node) {
    std::lock_guard<std::mutex> lk(stop_states_mu);
    stop_states.erase(node);
}
}  // namespace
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

// A WireCodec::Place: ctx is a SerializedMessage, which becomes the message
std::uint8_t* place_in_message(void* ctx, std::size_t size) {
    auto* m = static_cast<rclcpp::SerializedMessage*>(ctx);
    m->reserve(size);
    m->get_rcl_serialized_message().buffer_length = size;
    return m->get_rcl_serialized_message().buffer;
}

// As GenericPublisher::publish, which takes only a message that owns its bytes
void publish(rclcpp::GenericPublisher& pub, const std::uint8_t* data, std::size_t size) {
    rcl_serialized_message_t m = rmw_get_zero_initialized_serialized_message();
    m.buffer = const_cast<std::uint8_t*>(data);  // read only
    m.buffer_length = m.buffer_capacity = size;
    const auto r = rcl_publish_serialized_message(pub.get_publisher_handle().get(), &m, nullptr);
    if (r != RCL_RET_OK) rclcpp::exceptions::throw_from_rcl_error(r, "failed to publish serialized message");
}

// The ring reader of an input: one per subscription the box would have
std::string reader_key(const std::string& box, bool latest) { return box + (latest ? "#latest" : "#stream"); }

// The node of a box: of what rclcpp gives every lifecycle node, the services that a person or `ros2 lifecycle` uses
// stay; the others are hidden under the node's own name, since a graph runs once per robot, each in its namespace.
// fw's parameters are in config://, not ROS parameters: no parameter services.
rclcpp::NodeOptions node_options(rclcpp::NodeOptions o) {
    auto args = o.arguments();
    args.push_back("--ros-args");
    for (const char* name : {"get_available_states", "get_transition_graph", "transition_event"}) {
        args.push_back("-r");
        args.push_back(std::string("~/") + name + ":=~/_fw/" + name);
    }
    o.arguments(args);
    o.start_parameter_services(false);
    return o;
}

// A shared memory link that cannot be made: configure fails with the reason, without the fw_msgs hint
struct ShmError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

}  // namespace

bool declares_restart_process(const GraphSpec& g, const std::string& box) {
    const std::string me = node_name(g, box);
    for (const auto& b : g.blocks) {
        if ((b.box.empty() ? std::string(kDefaultBox) : b.box) != me) continue;
        const auto* d = Registry::instance().find(b.type);
        if (d && d->options.restart_process) return true;
    }
    return false;
}

void remove_shm_segments(const std::string& box, int pid) { shm::remove_segments_of(box, static_cast<pid_t>(pid)); }

BoxNode::BoxNode(GraphSpec graph, std::string box, const rclcpp::NodeOptions& options)
    : BoxNode(Prepared{declares_restart_process(graph, box), std::move(graph)}, std::move(box), options) {}

BoxNode::BoxNode(GraphSpec graph, std::string box, const rclcpp::NodeOptions& options, std::shared_ptr<Clock> clock)
    : BoxNode(Prepared{declares_restart_process(graph, box), std::move(graph), std::move(clock)}, std::move(box),
              options) {}

BoxNode::BoxNode(Prepared p, std::string box, const rclcpp::NodeOptions& options)
    : rclcpp_lifecycle::LifecycleNode(node_name(p.graph, box), node_options(options)),
      restart_process_(p.restart_process),  // declared before box_, so set before it (box_ is last on purpose)
      box_(std::move(p.graph), [&] {
          auto o = options_for(*this);
          if (p.clock) o.clock = p.clock;
          o.box = box;
          o.egress = [this](std::size_t i, const AnyMsg& m) { return send(i, m); };
          o.before_start = [this] { return before_start(); };
          o.ros_egress = [this](std::size_t i, const AnyMsg& m) { send_ros(i, m); };
          o.ros_call = [this](std::size_t i, const AnyMsg& m, RosCallDone done) {
              return forward(i, m, std::move(done));
          };
          o.tap_sink = [this](std::size_t i, const TapEndpoint& ep, const AnyMsg& m, const std::uint8_t* d,
                              std::size_t n) { tap(i, ep, m, d, n); };
          o.tap_tick = [this] {  // the tap thread, as tap(): the only user of recorder_ while the box runs
              return recorder_ && recorder_->flush_older(kRecordingChunkAge);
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
          o.stop_request = [this, st = stop_state_for(this)](const std::string&) {
              // Not in place: the request comes from the scheduler, and deactivate drains it. One stop at a time and
              // none once the node is being destroyed, so that no thread that uses this is ever detached; the one
              // before has finished and is joined
              std::thread finished;
              {
                  std::lock_guard<std::mutex> lk(stopper_mu_);
                  if (st->closing || st->running) return;
                  st->running = true;
                  finished = std::move(stopper_);
                  stopper_ = std::thread([this, st] {
                      try {
                          if (get_current_state().id() == lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE)
                              deactivate();
                      } catch (const std::exception& e) {
                          RCLCPP_ERROR(get_logger(), "stop_box: deactivate failed: %s", e.what());
                      } catch (...) {
                          RCLCPP_ERROR(get_logger(), "stop_box: deactivate failed with an exception of no known type");
                      }
                      std::lock_guard<std::mutex> lk(stopper_mu_);
                      st->running = false;
                  });
              }
              if (finished.joinable()) finished.join();
          };
          return o;
      }()) {
    data_group_ = create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive);
    diag_pub_ = rclcpp::create_publisher<diagnostic_msgs::msg::DiagnosticArray>(*this, "/diagnostics", rclcpp::QoS(10));
    diag_timer_ = create_wall_timer(
        std::chrono::seconds(1),
        [this] {
            publish_diagnostics();
            publish_flow();  // the numbers sent so far: a receiver counts what never arrived (count_unarrived)
        },
        data_group_);
    // Simulated time: every /clock update reaches PERIOD. A jump callback runs after the node's clock took
    // the new time (a /clock subscription of our own might run before it); any change counts as a jump here.
    rcl_jump_threshold_t any;
    any.on_clock_change = true;
    any.min_forward.nanoseconds = 1;
    any.min_backward.nanoseconds = -1;
    clock_jump_ = get_clock()->create_jump_callback(
        nullptr, [this](const rcl_time_jump_t&) { box_.clock_changed(); }, any);
    flow_timer_ = create_wall_timer(std::chrono::milliseconds(50), [this] { check_eos_deadlines(); }, data_group_);
    flow_timer_->cancel();  // until an input waits for its sender's end (arm_eos_timer)
}

// The time an mcap driver plays: /clock for the other boxes, and this node's clock at once (a ROS time
// override, as the time source would set it from /clock)
void BoxNode::publish_clock(Time t) {
    std::lock_guard<std::mutex> lk(clock_mu_);
    if (!clock_pub_)
        clock_pub_ = rclcpp::create_publisher<rosgraph_msgs::msg::Clock>(*this, "/clock", rclcpp::ClockQoS());
    rosgraph_msgs::msg::Clock m;
    m.clock = rclcpp::Time(t.ns);
    clock_pub_->publish(m);
    // Another /clock on this ROS domain (a second replay, a simulator, ros2 bag play --clock): every use_sim_time
    // node, this box's included, takes both, and a lossless replay is no longer the same run twice. Looked for
    // every 2 s of wall time (discovery takes a while), said once for the process: the boxes of one process share it
    // (docs/plans/issues/2026-12-27-publish-clock-static-race.md)
    static std::atomic<std::int64_t> next_look_ns{0};
    static std::atomic<bool> said{false};
    if (!said.load(std::memory_order_relaxed)) {
        const std::int64_t now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
        std::int64_t expected = next_look_ns.load(std::memory_order_relaxed);
        constexpr std::int64_t kTwoSecondsNs = 2'000'000'000LL;
        if (now_ns >= expected &&
            next_look_ns.compare_exchange_strong(expected, now_ns + kTwoSecondsNs, std::memory_order_relaxed)) {
            std::string others;
            try {
                for (const auto& e : get_publishers_info_by_topic("/clock"))
                    if (e.node_name() != get_name() || e.node_namespace() != get_namespace())
                        others += (others.empty() ? "" : ", ") + e.node_namespace() +
                                  (e.node_namespace() == "/" ? "" : "/") + e.node_name();
            } catch (const std::exception&) {  // the graph is being updated: looked at again
            }
            if (!others.empty() && !said.exchange(true, std::memory_order_relaxed)) {
                RCLCPP_WARN(
                    get_logger(),
                    "another node publishes /clock on this ROS domain (%s): the boxes on simulated time take both "
                    "clocks, so this replay may drop data and differ from the same run alone; run each replay on "
                    "its own ROS_DOMAIN_ID",
                    others.c_str());
            }
        }
    }
    if (get_clock()->ros_time_is_active() &&
        rcl_set_ros_time_override(get_clock()->get_clock_handle(), t.ns) != RCL_RET_OK) {
        RCLCPP_WARN_ONCE(get_logger(), "this box's own clock did not take the recording's time: %s",
                         rcl_get_error_string().str);
        rcl_reset_error();
    }
}

// ---- a job's start and end across boxes ----

std::string BoxNode::receivers_missing() {
    std::string missing;
    auto check = [&](const auto& pub, const std::string& topic, const std::vector<std::string>& boxes,
                     rclcpp::DurabilityPolicy durability) {
        if (boxes.empty()) return;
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
        // Over the shared memory link a receiver is ready once it attached to the ring
        std::vector<std::string> over_dds;
        for (const auto& b : o->ep.receivers) {
            const auto key = reader_key(b, false);
            const bool shm = std::find(o->ep.shm_readers.begin(), o->ep.shm_readers.end(), key) !=
                             o->ep.shm_readers.end();
            if (!shm) over_dds.push_back(b);
            else if (!o->ring->attached(key))
                missing += (missing.empty() ? "" : ", ") + b + " (" + o->ep.topic + ", shared memory)";
        }
        if (o->pub) check(o->pub, o->ep.topic, over_dds, rclcpp::DurabilityPolicy::Volatile);
        for (const auto& b : o->ep.receivers)
            if (std::find(all.begin(), all.end(), b) == all.end()) all.push_back(b);
    }
    if (flow_pub_) check(flow_pub_, flow_topic(box_.box()), all, rclcpp::DurabilityPolicy::TransientLocal);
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
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline -
                                                                                   std::chrono::steady_clock::now());
            if (pub.wait_for_all_acked(std::max(left, std::chrono::nanoseconds(0)))) return;
            RCLCPP_WARN(get_logger(), "%s: a receiver did not confirm what was sent within eos_timeout", topic.c_str());
        } catch (const std::exception& e) {
            RCLCPP_WARN(get_logger(), "%s: cannot wait for receivers: %s", topic.c_str(), e.what());
        }
    };
    for (const auto& o : outs_)
        if (o->pub && !o->ep.receivers.empty()) acked(*o->pub, o->ep.topic);
    for (const auto& o : outs_) {  // the shared memory link: each attached reader took everything
        if (!o->ring) continue;
        while (!o->ring->all_taken() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!o->ring->all_taken())
            RCLCPP_WARN(get_logger(), "%s: a receiver did not take what was sent within eos_timeout (shared memory)",
                        o->ep.topic.c_str());
    }
    if (flow_pub_) acked(*flow_pub_, flow_topic(box_.box()));
}

// ---- EOS across boxes ----

void BoxNode::publish_flow() {
    // The state is taken and published under one lock: the topic keeps only the last message (KeepLast(1)), so a
    // state taken earlier and published later would replace a newer one, and a receiver would wait for ever for an
    // end it was told and then untold. close_remote drops the publisher under the same lock
    std::lock_guard<std::mutex> lk(flow_mu_);
    if (!flow_pub_) return;
    std::vector<FlowOutputState> outs;
    for (const auto& o : outs_) {
        std::lock_guard<std::mutex> ol(o->mu);  // seq follows the publish order
        outs.push_back({o->ep.topic, o->ended, o->seq, process_run_id(), o->pub != nullptr,
                        o->ring ? o->ring->name() : std::string()});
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
    std::vector<Unarrived> unarrived;
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        flows_[source] = std::move(outs);
        apply_flow(source, ended);
        count_unarrived(source, unarrived);
    }
    for (const auto& u : unarrived) {
        if (u.lost) box_.note_remote(u.index, RemoteEvent::lost, u.lost);
        if (!u.warning.empty()) RCLCPP_WARN(get_logger(), "%s", u.warning.c_str());
    }
    for (auto i : ended) box_.remote_input_ended(i);  // without flow_mu_: it may end our outputs (publish_flow)
    check_links(source);
    std::vector<std::shared_ptr<In>> shm_ins;  // the sender may name a new ring (it restarted)
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        for (const auto& in : ins_)
            if (in->ep.link == Link::shm && source_box(in->ep.topic) == source) shm_ins.push_back(in);
    }
    for (const auto& in : shm_ins) attach_shm(in);
}

// The data executor thread: does the sender send each of our inputs from it the way this box takes it? Boxes run
// with different profiles otherwise; the blocks it feeds are in error until it does
void BoxNode::check_links(const std::string& source) {
    std::vector<std::pair<std::shared_ptr<In>, std::string>> verdicts;  // input, why not (empty: it does)
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        const auto it = flows_.find(source);
        if (it == flows_.end()) return;
        for (const auto& in : ins_) {
            if (source_box(in->ep.topic) != source) continue;
            for (const auto& st : it->second) {
                if (st.topic != in->ep.topic) continue;
                const bool ok = in->ep.link == Link::shm ? !st.ring.empty() : st.over_ros;
                verdicts.push_back(
                    {in, ok ? std::string()
                            : std::string("box '") + source + "' sends " + st.topic +
                                  (st.over_ros ? " over DDS" : " over the shared memory link") + ", but box '" +
                                  box_.box() + "' takes it " +
                                  (in->ep.link == Link::shm ? "over the shared memory link" : "over DDS") +
                                  ": the boxes run with different profiles (fw_container "
                                  "--profile); nothing arrives"});
            }
        }
    }
    for (auto& [in, why] : verdicts) {
        if (!why.empty() && !in->link_bad) {
            in->link_bad = true;
            RCLCPP_ERROR(get_logger(), "%s", why.c_str());
            box_.remote_link_state(in->index, false, why);
        } else if (why.empty() && in->link_bad) {
            in->link_bad = false;
            box_.remote_link_state(in->index, true);
        }
    }
}

// Attaches the input to the ring its sender named last, when it wants one and is not on it (a new sender process
// names a new ring). Not under flow_mu_: the ring is looked up first
void BoxNode::attach_shm(const std::shared_ptr<In>& in) {
    std::string ring;
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        const auto it = flows_.find(source_box(in->ep.topic));
        if (it == flows_.end()) return;
        for (const auto& st : it->second)
            if (st.topic == in->ep.topic) ring = st.ring;
    }
    if (ring.empty()) return;
    std::shared_ptr<shm::Doorbell> bell;
    {
        std::lock_guard<std::mutex> lk(shm_mu_);
        if (!bell_ || !in->shm_wanted || (in->reader && in->reader->ring() == ring)) return;
        bell = bell_;
        try {
            in->reader = std::make_shared<shm::Reader>(ring, reader_key(box_.box(), in->ep.latest), *bell,
                                                       in->ep.latest);
            ++in->shm_gen;
            in->ring_failed.clear();
        } catch (const std::exception& e) {
            in->reader.reset();
            if (in->ring_failed != ring) {  // a sender that restarted names its new ring in its next flow state
                in->ring_failed = ring;
                RCLCPP_WARN(get_logger(), "%s: %s", in->ep.topic.c_str(), e.what());
            }
            return;
        }
    }
    bell->ring();  // what was written before it attached
}

// The box's shm thread: every ring's new messages, then asleep until a sender rings
void BoxNode::shm_loop() {
    struct Taking {
        std::shared_ptr<In> in;
        std::shared_ptr<shm::Reader> reader;
        std::uint64_t gen;
    };
    std::vector<Taking> rings;
    while (!shm_stop_.load()) {
        const auto seen = bell_->seen();
        rings.clear();
        {
            std::lock_guard<std::mutex> lk(shm_mu_);
            for (const auto& in : ins_)
                if (in->reader) rings.push_back({in, in->reader, in->shm_gen});
        }
        bool any = false;
        for (auto& t : rings) {
            if (t.in->taken_gen != t.gen) {  // a new attachment: its sequence starts over, as a new subscription's
                t.in->taken_gen = t.gen;
                t.in->taken = {};
            }
            for (int n = 0; n < 64; ++n) {  // then the next ring, so that none waits behind a busy one
                shm::Message m = t.reader->take();
                if (!m.data) break;
                any = true;
                receive(t.in, t.in->taken, std::move(m));
            }
        }
        if (!any) bell_->sleep_unless_rung_since(seen);
    }
}

bool BoxNode::links_attached() {
    std::lock_guard<std::mutex> lk(shm_mu_);
    for (const auto& in : ins_)
        if (in->ep.link == Link::shm && in->shm_wanted && !in->reader) return false;
    return true;
}

void BoxNode::stop_shm() {
    if (!shm_thread_.joinable()) return;
    shm_stop_ = true;
    bell_->ring();
    shm_thread_.join();
    shm_stop_ = false;
}

void BoxNode::apply_flow(const std::string& source, std::vector<std::size_t>& ended) {
    const auto it = flows_.find(source);
    // Not state(): it waits while the box activates, and a job's activate waits for receivers that attach from
    // flow states; on_activate applies what came meanwhile
    if (it == flows_.end() || box_.state_now() != LifecycleState::active) return;
    for (const auto& st : it->second) {
        if (!st.ended) continue;  // a new round of the sender does not revive an ended input
        for (auto& in : ins_) {
            // A latest input as well: its subscription (from activate on) gets the sender's last message, the
            // one the state names, or there is none
            if (in->ep.topic != st.topic || in->eos_reported) continue;
            if (!in->eos_target) {
                in->eos_target = In::Seen{st.run, st.sent};  // only messages of that run count
                in->eos_deadline = std::chrono::steady_clock::now() +
                                   std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                       box_.box_spec().eos_timeout);
                arm_eos_timer();
            }
            if (check_eos(*in)) ended.push_back(in->index);
        }
    }
}

// A message has this long to arrive after its sender's flow state counted it, before it counts as lost: states come
// once a second, so it is the number of the state before that is compared, if that one is at least this old
constexpr auto kUnarrivedAfter = std::chrono::milliseconds(500);

void BoxNode::count_unarrived(const std::string& source, std::vector<Unarrived>& out) {
    const auto it = flows_.find(source);
    if (it == flows_.end() || box_.state_now() != LifecycleState::active) return;
    const auto now = std::chrono::steady_clock::now();
    for (const auto& st : it->second) {
        for (auto& in : ins_) {
            // A latest input keeps only the newest message: what it skips is not loss. An ended one is the EOS's
            if (in->ep.topic != st.topic || in->ep.latest || in->eos_reported) continue;
            auto& e = in->expect;
            if (!e.set || e.run != st.run) {  // the first state since subscribing, or a new process of the sender
                e = {};
                e.set = true;
                e.run = st.run;
                e.base = e.counted = e.prev = st.sent;  // what it sent before is not counted here
                e.prev_at = now;
                continue;
            }
            if (now - e.prev_at < kUnarrivedAfter) continue;  // the state before is kept: it is compared later
            const std::uint64_t due = e.prev, covered = std::max(e.arrived, e.counted);
            const std::uint64_t since = due > e.counted ? due - e.counted : 0;  // due since the last check
            e.prev = st.sent;
            e.prev_at = now;
            if (due <= covered) continue;
            const std::uint64_t lost = due - covered;
            e.counted = due;
            std::string warning;
            if (!e.warned && 2 * lost >= since) {  // most of what it sent: no ordinary loss of best_effort
                e.warned = true;
                const bool reliable = in->ep.reliability == Reliability::reliable;
                warning = in->ep.topic + ": " + std::to_string(lost) + " of the " + std::to_string(since) +
                          " messages box '" + source + "' sent did not arrive" +
                          (reliable ? std::string(" (reliable)")
                                    : std::string(" (best_effort: a large message is lost whole when one of its UDP "
                                                  "fragments is; make the connection reliable, use link: shm on one "
                                                  "machine, or give the socket a larger receive buffer)")) +
                          "; further losses are counted, not logged";
            }
            out.push_back({in->index, lost, std::move(warning)});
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

void BoxNode::arm_eos_timer() {
    if (!flow_timer_->is_canceled()) return;
    flow_timer_->reset();
    // From on_activate this runs on the control thread while the data executor may wait without a deadline:
    // woken, it takes the timer into its next wait
    get_node_base_interface()->get_notify_guard_condition().trigger();
}

void BoxNode::check_eos_deadlines() {
    std::vector<std::pair<std::size_t, std::string>> late;
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        bool waiting = false;  // an input still waits for its sender's last message: looked at again
        const auto now = std::chrono::steady_clock::now();
        for (auto& in : ins_) {
            if (in->eos_reported || !in->eos_target) continue;
            if (check_eos(*in)) {
                late.push_back({in->index, {}});
                continue;
            }
            if (now < in->eos_deadline) {
                waiting = true;
                continue;
            }
            const auto run = in->eos_target->run, target = in->eos_target->seq, seen = in->seen_of(run);
            auto missing = target > seen ? target - seen : 0;
            // What count_unarrived counted already is not counted again
            if (in->expect.set && in->expect.run == run) missing -= in->expect.counted_of(seen, target);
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
        if (!waiting) flow_timer_->cancel();  // under flow_mu_: a target set from now on arms it again
    }
    for (auto& [index, why] : late) {
        if (!why.empty()) RCLCPP_WARN(get_logger(), "EOS on %s", why.c_str());
        box_.remote_input_ended(index);
    }
}

BoxNode::~BoxNode() {
    std::thread stop;
    {
        auto st = stop_state_for(this);
        std::lock_guard<std::mutex> lk(stopper_mu_);
        st->closing = true;
        stop = std::move(stopper_);
    }
    if (stop.joinable()) stop.join();
    stop_shm();
    clock_jump_.reset();  // before box_ goes
    // Shut down box_ while closing is true and publishers are still alive, so no worker can spawn another stopper_
    // or touch destroyed endpoints before member destruction begins.
    box_.shutdown();
    close_remote();
    {
        std::lock_guard<std::mutex> lk(stopper_mu_);
        if (stopper_.joinable()) stopper_.join();
        erase_stop_state(this);
    }
}

void BoxNode::publish_diagnostics() {
    using diagnostic_msgs::msg::DiagnosticStatus;
    auto level = [](Health h) {
        return h == Health::ok         ? DiagnosticStatus::OK
               : h == Health::degraded ? DiagnosticStatus::WARN
                                       : DiagnosticStatus::ERROR;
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
            // Threads cannot be stopped in process; the outer fw_container restarts the box
            RCLCPP_FATAL(get_logger(), "%s: stop_timeout exceeded, the process must be restarted", transition);
            return CallbackReturn::ERROR;
    }
    return CallbackReturn::ERROR;
}

void BoxNode::open_remote() {
    const auto outs = box_.remote_outputs();
    const auto ins = box_.remote_inputs();
    // The shared memory link: what a crashed process of this box left goes first
    const bool shm_out = std::any_of(outs.begin(), outs.end(), [](const auto& ep) { return !ep.shm_readers.empty(); });
    const bool shm_in = std::any_of(ins.begin(), ins.end(), [](const auto& ep) { return ep.link == Link::shm; });
    if (shm_out || shm_in) shm::remove_stale_segments(box_.box());
    for (const auto& ep : outs) {
        auto o = std::make_unique<Out>();
        o->ep = ep;
        if (ep.over_ros || ep.shm_readers.empty())
            o->pub = create_generic_publisher(ep.topic, kEnvelopeType, qos_of(ep));
        if (!ep.shm_readers.empty()) {
            try {
                o->ring = std::make_shared<shm::Writer>(box_.box(), ep.depth, ep.shm_readers);
            } catch (const std::exception& e) { throw ShmError(ep.topic + ": the shared memory link: " + e.what()); }
        }
        outs_.push_back(std::move(o));
    }
    if (!outs.empty()) {  // our EOS state: the current one only, for receivers that start later
        rclcpp::QoS q{rclcpp::KeepLast(1)};
        q.reliable().transient_local();
        flow_pub_ = create_generic_publisher(flow_topic(box_.box()), kFlowType, q);
    }
    if (shm_in) {
        try {
            bell_ = std::make_shared<shm::Doorbell>(box_.box());
        } catch (const std::exception& e) { throw ShmError(std::string("the shared memory link: ") + e.what()); }
    }
    for (std::size_t i = 0; i < ins.size(); ++i) {
        auto in = std::make_shared<In>();
        in->ep = ins[i];
        in->index = i;
        ins_.push_back(in);
    }
    // The shm thread runs from here to cleanup, a thread of the framework like the tap thread
    if (bell_)
        shm_thread_ = std::thread([this] {
            fw::internal::set_thread_name("fw:shm-rx");
            shm_loop();
        });
    // Latest inputs subscribe while active (on_activate), a job's others as it starts (before_start)
    for (const auto& in : ins_)
        if (!in->ep.latest && box_.mode() != Mode::job) subscribe(in);
    // The senders of our inputs: their EOS state. Of latest inputs too: a value that was never sent is not waited
    // for once its output ended
    std::set<std::string> sources;
    for (const auto& in : ins_)
        if (const auto src = source_box(in->ep.topic); !src.empty()) sources.insert(src);
    for (const auto& src : sources) {
        rclcpp::QoS q{rclcpp::KeepLast(1)};
        q.reliable().transient_local();
        rclcpp::SubscriptionOptions so;
        so.callback_group = data_group_;
        flow_subs_.push_back(create_generic_subscription(
            flow_topic(src), kFlowType, q,
            [this, src](std::shared_ptr<rclcpp::SerializedMessage> m) { on_flow(src, *m); }, so));
    }

    // ROS services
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
        srv_ins_.push_back({sins[i], ops->serve(*this, sins[i].service, data_group_, on_request)});
    }
    for (const auto& ep : box_.ros_services_out())
        srv_outs_.push_back({ep, static_cast<const ServiceOps*>(ep.ops)->client(*this, ep.service, data_group_)});

    // ROS boundary ports: the port's own .msg type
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
        po.event_callbacks.incompatible_qos_callback = [this, i,
                                                        topic = o->ep.topic](rclcpp::QOSOfferedIncompatibleQoSInfo& e) {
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
        in->lane = box_.ingress_lane(in->ep.depth);
        // A transient_local input subscribes at activate: subscribed now, the publishers' last messages would come
        // while the box is inactive, be refused and not come again (/tf_static)
        if (in->ep.durability != Durability::transient_local) subscribe_ros(in);
        std::lock_guard<std::mutex> lk(ros_ins_mu);
        ros_ins_.push_back(in);
    }
}

void BoxNode::subscribe_ros(const std::shared_ptr<RosIn>& in) {
    rclcpp::SubscriptionOptions so;
    so.callback_group = data_group_;
    so.event_callbacks.incompatible_qos_callback = [this, i = in->index,
                                                    topic = in->ep.topic](rclcpp::QOSRequestedIncompatibleQoSInfo& e) {
        const std::string p = policy_name(e.last_policy_kind);
        RCLCPP_WARN(get_logger(), "ROS input %s: a publisher offers incompatible %s", topic.c_str(), p.c_str());
        box_.note_ros_in(i, RosEvent::qos_incompatible, p);
    };
    // The callback holds the RosIn, so a callback still running while the box is cleaned up stays valid
    auto sub = create_generic_subscription(
        in->ep.topic, std::string(in->ep.wire), qos_of(in->ep),
        [this, in](std::shared_ptr<rclcpp::SerializedMessage> m) { receive_ros(in, std::move(m)); }, so);
    std::lock_guard<std::mutex> lk(ros_ins_mu);
    in->sub = std::move(sub);
}

std::size_t BoxNode::ros_input_publishers(std::size_t index) {
    std::shared_ptr<rclcpp::GenericSubscription> sub;
    {
        std::lock_guard<std::mutex> lk(ros_ins_mu);
        if (index < ros_ins_.size()) sub = ros_ins_[index]->sub;
    }
    return sub ? sub->get_publisher_count() : 0;
}

void BoxNode::send_tf(const RosOut& o, const AnyMsg& msg) {
    // Through the port's codec (TypeAdapter types and stamp: envelope included), then as a TFMessage
    rclcpp::SerializedMessage bytes;
    o.ep.codec->to_cdr(msg.data.get(), o.ep.stamp == RosStamp::envelope ? &msg.stamp : nullptr, &place_in_message,
                       &bytes);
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
    o.ep.codec->to_cdr(msg.data.get(), o.ep.stamp == RosStamp::envelope ? &msg.stamp : nullptr, &place_in_message,
                       &out);
    o.pub->publish(out);
}

template <class Input, class Deliver>
bool BoxNode::deliver_here(const Input& in, std::size_t size, Deliver&& deliver) {
    constexpr std::size_t small = 16 << 10;
    if (size > small || in.ep.codec->user_code || !box_.enter_ingress(*in.lane)) return false;
    try {
        deliver();
    } catch (...) {  // as on the lane: it reports its own failures
    }
    box_.leave_ingress(*in.lane);
    return true;
}

// The data executor thread; stamp: receive is taken here. The bytes go to the input's lane
void BoxNode::receive_ros(const std::shared_ptr<RosIn>& in, std::shared_ptr<rclcpp::SerializedMessage> m) {
    const Time received = box_.now();
    if (deliver_here(*in, m->size(), [&] { deliver_ros(*in, *m, received); })) return;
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
            recorder_ = std::make_unique<TapRecorder>(
                rec ? rec->path : std::string(), box_.box(),
                [logger](const std::string& m) { RCLCPP_WARN(logger, "%s", m.c_str()); }, rec);
        }
        recorder_->write(i, ep, get_clock()->now().nanoseconds(), msg.stamp.ns, data, size);
        std::lock_guard<std::mutex> lk(tap_file_mu_);
        if (tap_file_.empty()) tap_file_ = recorder_->path();
    }
    if (ep.publish) {
        auto& pub = tap_pubs_[i];
        if (!pub) {  // a behavior block's tree info and checkpoint: the last one stays for late subscribers
            auto qos = ep.port == "_tree_info" || ep.port == "_checkpoint"
                           ? rclcpp::QoS(1).reliable().transient_local()
                           : rclcpp::QoS(10).reliable().durability_volatile();
            pub = create_generic_publisher(internal::published_tap_topic(ep.topic, ep.port), std::string(ep.schema),
                                           qos);
        }
        publish(*pub, data, size);
    }
}

std::string BoxNode::tap_file() const {
    std::lock_guard<std::mutex> lk(tap_file_mu_);
    return tap_file_;
}

void BoxNode::subscribe(const std::shared_ptr<In>& in) {
    // The callback holds the In, so a callback still running while the box is cleaned up stays valid
    if (!in->lane) in->lane = box_.ingress_lane(in->ep.depth);
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        in->expect = {};  // what never arrived counts from the sender's next flow state
    }
    if (in->ep.link == Link::shm) {  // its ring, once its sender named it (the shm thread starts the sequence over)
        {
            std::lock_guard<std::mutex> lk(shm_mu_);
            in->shm_wanted = true;
        }
        attach_shm(in);
        return;
    }
    rclcpp::SubscriptionOptions so;
    so.callback_group = data_group_;
    // The sequence is the subscription's own: a new one starts over and counts no loss, whatever a callback of the one
    // before it is still doing
    in->sub = create_generic_subscription(
        in->ep.topic, kEnvelopeType, qos_of(in->ep),
        [this, in, last = In::Seen{}](std::shared_ptr<rclcpp::SerializedMessage> m) mutable {
            const auto& bytes = m->get_rcl_serialized_message();
            receive(in, last, shm::Message{bytes.buffer, bytes.buffer_length, m});
        },
        so);
}

void BoxNode::unsubscribe(In& in) {
    in.sub.reset();
    std::lock_guard<std::mutex> lk(shm_mu_);
    in.shm_wanted = false;
    in.reader.reset();  // detaches; the shm thread may finish a message it took
}

void BoxNode::close_remote() {
    stop_shm();
    // The recording first, before any DDS endpoint goes: its file is the box's own work, and a teardown that goes
    // wrong in the RMW must not leave it a .mcap.partial. The tap thread, its
    // only other user, has stopped (cleanup)
    if (recorder_) recorder_->close();
    recorder_.reset();
    {
        std::lock_guard<std::mutex> lk(flow_mu_);
        flow_subs_.clear();
        flows_.clear();
        flow_pub_.reset();
    }
    tap_pubs_.clear();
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
    std::vector<std::shared_ptr<RosIn>> ros_ins;
    {
        std::lock_guard<std::mutex> lk(ros_ins_mu);
        ros_ins.swap(ros_ins_);
    }
    for (auto& in : ros_ins) in->sub.reset();
    // The data executor may be in on_flow or in the timer of the ends meanwhile: it reads the inputs under these locks
    std::vector<std::shared_ptr<In>> ins;
    {
        std::scoped_lock lk(flow_mu_, shm_mu_);
        ins.swap(ins_);
    }
    for (auto& in : ins) unsubscribe(*in);
    {
        std::lock_guard<std::mutex> lk(shm_mu_);
        bell_.reset();
    }
    ros_ins.clear();
    ros_outs_.clear();
    ins.clear();
    outs_.clear();
}

std::size_t BoxNode::send(std::size_t i, const AnyMsg& msg) {
    Out& o = *outs_.at(i);
    // The envelope is written straight to where it travels from: the ring, or a message for DDS
    struct Envelope {
        const AnyMsg& msg;
        TypeId type;
        shm::Writer* ring;
        std::uint8_t* at = nullptr;
        std::size_t size = 0;
        bool in_ring = false;
        std::string no_room{};
        rclcpp::SerializedMessage apart{};
    } out{msg, o.ep.wire, o.ring.get()};
    const WireCodec::Place place = [](void* ctx, std::size_t size) {
        auto& e = *static_cast<Envelope*>(ctx);
        e.size = envelope_size(e.type, size);
        if (e.ring) e.at = e.ring->reserve(e.size, e.no_room);
        e.in_ring = e.at != nullptr;
        if (!e.in_ring) e.at = place_in_message(&e.apart, e.size);
        return open_envelope(e.at, e.msg.stamp.ns, process_run_id(), e.type, size);
    };
    std::unique_lock<std::mutex> lk(o.mu, std::defer_lock);
    if (o.ring) lk.lock();  // one thread at a time writes to it
    o.ep.codec->to_cdr(msg.data.get(), nullptr, place, &out);
    if (!lk) lk.lock();
    set_envelope_seq(out.at, ++o.seq);
    if (out.in_ring) o.ring->commit();
    if (o.pub) publish(*o.pub, out.at, out.size);
    if (!out.no_room.empty() && !o.ring_failed) {
        o.ring_failed = true;  // the receivers count what they miss as loss
        RCLCPP_ERROR(get_logger(), "%s: %s: %s (further ones are not logged)", o.ep.topic.c_str(),
                     out.in_ring ? "the shared memory link holds fewer messages than its queue length, and a receiver "
                                   "that lags loses the oldest"
                                 : "a message did not fit the shared memory link and is lost",
                     out.no_room.c_str());
    }
    return out.size;
}

// The data executor thread, or the ring's: the envelope's header and loss here, the rest on the input's lane
void BoxNode::receive(const std::shared_ptr<In>& in, In::Seen& last, shm::Message m) {
    EnvelopeView v;
    if (!decode_envelope(m.data, m.size, v)) {
        box_.note_remote(in->index, RemoteEvent::malformed);
        return;
    }
    // Sequence: a gap is loss on the way; a new run id means the sender was restarted and counts afresh. A
    // latest subscription keeps only the newest message, so what it skips is not loss
    std::uint64_t lost = 0;
    if (!in->ep.latest) {
        std::lock_guard<std::mutex> lk(flow_mu_);
        auto& e = in->expect;
        const bool counting = e.set && e.run == v.run;
        if (last.seq && last.run == v.run && v.seq > last.seq + 1) {
            lost = v.seq - last.seq - 1;
            // Of the gap, what count_unarrived counted already (the messages after the last one that arrived)
            if (counting) lost -= e.counted_of(last.seq, v.seq - 1);
        }
        if (counting) e.arrived = std::max(e.arrived, v.seq);
    }
    if (lost) box_.note_remote(in->index, RemoteEvent::lost, lost);
    last = {v.run, v.seq};
    if (deliver_here(*in, m.size, [&] { deliver(*in, m); })) return;
    auto work = [this, in, m] { deliver(*in, m); };
    // Given up for a newer one of the same input: that one is noted seen after it is delivered (the highest number
    // counts), so the end still waits for it
    auto dropped = [this, in] { box_.note_remote(in->index, RemoteEvent::dropped); };
    if (!box_.post_ingress(*in->lane, std::move(work), std::move(dropped))) deliver(*in, m);  // not active: counted
}

void BoxNode::deliver(In& in, const shm::Message& m) {
    EnvelopeView v;
    if (!decode_envelope(m.data, m.size, v)) return;  // decoded once already by receive()
    // EOS: only once this message is in the box (or turned away) does it count as seen, so the end never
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
            RCLCPP_ERROR(get_logger(),
                         "%s carries %.*s but this box expects %.*s; the boxes run different block "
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
        RCLCPP_ERROR(get_logger(),
                     "configure: a block of this box declares RESTART_PROCESS and the box was cleaned up; "
                     "it configures again only in a new process (fw_container restarts it)");
        return CallbackReturn::FAILURE;
    }
    const auto r = box_.configure();
    if (r != Result::ok) return result(r, "configure");
    try {
        open_remote();
        // Receivers attach to our rings from our flow state: before activate, so a job's receivers can be ready
        if (std::any_of(outs_.begin(), outs_.end(), [](const auto& o) { return o->ring != nullptr; })) publish_flow();
    } catch (const ShmError& e) {
        RCLCPP_ERROR(get_logger(), "configure: %s", e.what());
        // The box (its tap thread, workers and watcher) stops before close_remote() destroys recorder_ and tap_pubs_,
        // which the tap thread uses (docs/plans/issues/2026-12-27-box-configure-failure-order.md)
        box_.cleanup();
        close_remote();
        return CallbackReturn::FAILURE;
    } catch (const std::exception& e) {
        RCLCPP_ERROR(get_logger(),
                     "configure: cannot create the box's topics: %s (cross-box topics need fw_msgs "
                     "installed and sourced; ROS boundary topics need their message packages)",
                     e.what());
        box_.cleanup();
        close_remote();
        return CallbackReturn::FAILURE;
    }
    return CallbackReturn::SUCCESS;
}

// Cross-box latest inputs and transient_local ROS inputs subscribe while active: a new transient_local subscription
// gets the source's last message, so updates refused while inactive are not missed
BoxNode::CallbackReturn BoxNode::on_activate(const rclcpp_lifecycle::State&) {
    {
        std::lock_guard<std::mutex> lk(flow_mu_);  // a new round: nothing ended yet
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
        for (auto& in : ros_ins_)
            if (in->ep.durability == Durability::transient_local) subscribe_ros(in);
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
        if (in->ep.latest || job) unsubscribe(*in);
    {
        std::vector<std::shared_ptr<rclcpp::GenericSubscription>> dropped;  // dropped outside the lock
        std::lock_guard<std::mutex> lk(ros_ins_mu);
        for (auto& in : ros_ins_)
            if (in->ep.durability == Durability::transient_local) dropped.push_back(std::move(in->sub));
    }
    const auto r = box_.deactivate();
    if (job && r == Result::ok) wait_acknowledged();
    return result(r, "deactivate");
}

BoxNode::CallbackReturn BoxNode::on_cleanup(const rclcpp_lifecycle::State&) {
    const auto r = box_.cleanup();
    close_remote();
    if (restart_process_) restart_needed_ = true;  // even after a failed cleanup: this process is not clean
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
