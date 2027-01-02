#pragma once

#include <functional>

// A process box as a ROS 2 LifecycleNode: the standard lifecycle services drive the box, and the box's clock is the
// node's ROS clock (use_sim_time supported).
//
// Cross-box connections become ROS 2 topics /_fw/<source box>/<block>/<port> of type fw_msgs/msg/Envelope: one
// publisher per output that feeds other boxes, one subscription per (source output, this box); latest inputs get their
// own transient_local one while active. A connection over the shared memory link carries the same envelopes in the
// output's ring instead; the receiving box attaches to the ring its sender names in its flow state, and one thread of
// the box takes from its rings. ROS boundary blocks get a subscription per ROS input port and a publisher per ROS
// output port, of the port's .msg type; tf_out ports share /tf and /tf_static. ROS service blocks get a service server
// (ros_service_in) or client (ros_service_out). All are created at configure and released at cleanup.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <diagnostic_msgs/msg/diagnostic_array.hpp>
#include <rclcpp/generic_publisher.hpp>
#include <rclcpp/generic_subscription.hpp>
#include <rclcpp_lifecycle/lifecycle_node.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <tf2_msgs/msg/tf_message.hpp>

#include "fw/container.hpp"
#include "fw/ros/envelope.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace fw::ros {

namespace shm {
class Doorbell;
class Reader;
class Writer;
struct Message;
}  // namespace shm

// The shared memory segments the process pid made for box; fw_container's outer process calls
// it once its inner process ended
void remove_shm_segments(const std::string& box, int pid);

class BoxNode : public rclcpp_lifecycle::LifecycleNode {
public:
    using CallbackReturn = rclcpp_lifecycle::node_interfaces::LifecycleNodeInterface::CallbackReturn;

    // box: the box of the graph this node runs (the node is named after it); empty: the graph's only box
    explicit BoxNode(GraphSpec graph, std::string box = {}, const rclcpp::NodeOptions& options = rclcpp::NodeOptions());
    // With the box's ROS clock given: under the sim target's lockstep, the clock its steps move (sim_world.hpp)
    BoxNode(GraphSpec graph, std::string box, const rclcpp::NodeOptions& options, std::shared_ptr<Clock> clock);
    ~BoxNode() override;

    CallbackReturn on_configure(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_activate(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_deactivate(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_cleanup(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_shutdown(const rclcpp_lifecycle::State&) override;
    CallbackReturn on_error(const rclcpp_lifecycle::State&) override;

    Container& box() { return box_; }
    // The current tap recording; empty before the first recorded message
    std::string tap_file() const;
    // RESTART_PROCESS: once a box with such a block was cleaned up, this process cannot configure it cleanly
    // again. True from then on; configure fails, and fw_container restarts the process
    bool process_restart_needed() const { return restart_needed_; }
    // A job waiting for its receivers gives up as soon as this says so; set before the first activate
    void set_stop_check(std::function<bool()> stop) { stop_check_ = std::move(stop); }
    // Every cross-box input that takes messages over the shared memory link now is attached
    // to its sender's ring: what the sender writes from here on arrives (DDS connections: see count_publishers)
    bool links_attached();

    // The boxes that receive from this one and are not connected yet: "box (topic), ..."; empty when every
    // receiver is there (mode: job before it starts; lockstep before its first done)
    std::string receivers_missing();

    // How many publishers the subscription of ROS input `index` (of the box's ros_inputs()) has matched: DDS's own
    // match, not the ROS graph, which can know a publisher before what it sends reaches this subscription (lockstep
    // before its first done). 0 while the input is not subscribed
    std::size_t ros_input_publishers(std::size_t index);

private:
    struct Prepared {
        bool restart_process;  // a block of the box declares RESTART_PROCESS
        GraphSpec graph;
        std::shared_ptr<Clock> clock = {};  // the box's ROS clock instead of the node's
    };
    BoxNode(Prepared p, std::string box, const rclcpp::NodeOptions& options);

    struct Out {
        RemoteEndpoint ep;
        std::shared_ptr<rclcpp::GenericPublisher> pub;  // none when no connection of it goes over DDS
        std::shared_ptr<shm::Writer> ring;              // none when none goes over the shared memory link
        bool ring_failed = false;                       // it had no room (logged once), under mu
        std::mutex mu;  // seq and publish together, so the sequence follows the publish order
        std::uint64_t seq = 0;
        bool ended = false;  // EOS, guarded by flow_mu_
    };
    struct In {
        RemoteEndpoint ep;
        std::size_t index = 0;
        std::shared_ptr<rclcpp::GenericSubscription> sub;
        // Deserialized and delivered on the box's workers, in order; a small one where it was received
        std::shared_ptr<IngressLane> lane;
        bool type_logged = false;
        struct Seen {  // a message's place: its sender's run and its number in it
            std::uint64_t run = 0, seq = 0;
        };
        // The shared memory link: wanted while a DDS subscription would exist; the ring it reads
        // (shm_mu_, gen counts attachments). taken_gen, taken: the shm thread's, the last message of that attachment
        bool shm_wanted = false;
        std::shared_ptr<shm::Reader> reader;
        std::uint64_t shm_gen = 0, taken_gen = 0;
        Seen taken;
        std::string ring_failed;  // the ring an attachment failed for (logged once), under shm_mu_
        bool link_bad = false;    // its sender uses another transport (the data executor thread only)
        // EOS: the sender's (run id, last sequence number) once it ended; the input ends when that message
        // was seen, or at the deadline (eos_timeout). Guarded by flow_mu_. The highest number seen is kept for the
        // two newest runs, so late messages of a restarted sender's earlier process do not hide the new one's
        Seen seen[2];
        std::optional<Seen> eos_target;
        void note_seen(std::uint64_t run, std::uint64_t seq);
        std::uint64_t seen_of(std::uint64_t run) const;
        std::chrono::steady_clock::time_point eos_deadline;
        bool eos_reported = false;
        // Loss of what never arrived (flow_mu_): the number the sender's flow state gave a while ago against the
        // highest one that arrived. A gap between two messages that arrived is counted by receive(); this counts the
        // messages after the last one that arrived, which no later message shows. One run of the sender, from the
        // first flow state since subscribing (base: earlier messages are not counted here); counted: what did not
        // arrive of (base, counted] is counted lost
        struct Expect {
            bool set = false;
            std::uint64_t run = 0, base = 0, counted = 0, arrived = 0;
            // Of the messages (from, to], how many this counted already
            std::uint64_t counted_of(std::uint64_t from, std::uint64_t to) const {
                const auto lo = std::max(from, base), hi = std::min(to, counted);
                return hi > lo ? hi - lo : 0;
            }
            std::uint64_t prev = 0;                         // the number of the state before
            std::chrono::steady_clock::time_point prev_at;  // when that state came
            bool warned = false;
        } expect;
    };

    struct RosOut {
        RosEndpoint ep;
        std::shared_ptr<rclcpp::GenericPublisher> pub;
    };
    struct RosIn {
        RosEndpoint ep;
        std::size_t index = 0;
        std::shared_ptr<rclcpp::GenericSubscription> sub;
        // Deserialized on the box's workers, in order: a large message does not hold up other topics. A small one
        // where it was received
        std::shared_ptr<IngressLane> lane;
    };

    struct SrvIn {
        RosServiceEndpoint ep;
        std::shared_ptr<void> server;
    };
    struct SrvOut {
        RosServiceEndpoint ep;
        std::shared_ptr<void> client;
    };

    CallbackReturn result(Result r, const char* transition);
    std::function<void()> forward(std::size_t i, const AnyMsg& request, RosCallDone done);
    void open_remote();
    void close_remote();
    std::size_t send(std::size_t i, const AnyMsg& msg);
    void subscribe(const std::shared_ptr<In>& in);
    void unsubscribe(In& in);
    // The shared memory link: an input attaches to the ring its sender's flow names; the box's
    // shm thread takes every ring's messages into receive(), as the data executor does for a subscription
    void attach_shm(const std::shared_ptr<In>& in);
    void check_links(const std::string& source);
    void shm_loop();
    std::shared_ptr<shm::Doorbell> bell_;
    std::thread shm_thread_;
    std::atomic<bool> shm_stop_{false};
    std::mutex shm_mu_;
    void stop_shm();
    // On the data executor thread (a ring's: the shm thread): the envelope's header and loss; the rest goes to the
    // input's lane. last: the message before it on the same subscription or attachment
    void receive(const std::shared_ptr<In>& in, In::Seen& last, shm::Message m);
    // Delivers a small message of an input (RosIn, In) on this thread, which takes less than waking a worker for it.
    // false: it did not, since the type's TypeAdapter would run here, or messages of the input before it wait
    template <class Input, class Deliver>
    bool deliver_here(const Input& in, std::size_t size, Deliver&& deliver);
    // On a worker (or inline, deliver_here or when the box is not active): deserialize, deliver, note it seen (EOS)
    void deliver(In& in, const shm::Message& m);
    void send_ros(std::size_t i, const AnyMsg& msg);
    // At configure, or for a transient_local input at activate (its publishers' last messages come then)
    void subscribe_ros(const std::shared_ptr<RosIn>& in);
    void receive_ros(const std::shared_ptr<RosIn>& in, std::shared_ptr<rclcpp::SerializedMessage> m);
    void deliver_ros(RosIn& in, const rclcpp::SerializedMessage& m, Time received);

    std::vector<std::unique_ptr<Out>> outs_;
    std::vector<std::shared_ptr<In>> ins_;
    std::vector<std::unique_ptr<RosOut>> ros_outs_;
    std::vector<std::shared_ptr<RosIn>>
        ros_ins_;  // their subs: guarded by a mutex in box_node.cpp (ros_input_publishers)
    // tf_out ports: one /tf and one /tf_static publisher per box; /tf_static resends the full set
    void send_tf(const RosOut& o, const AnyMsg& msg);
    rclcpp::Publisher<tf2_msgs::msg::TFMessage>::SharedPtr tf_pub_, tf_static_pub_;
    // The data executor's one callback group: subscriptions, services, clients, the flow
    // and the timers. That executor has one thread, so groups of their own would run nothing in parallel and only
    // make every wait longer. Created in the constructor, before the node joins an executor, and kept while the
    // node lives: Humble's executor does not reliably pick up groups created while it spins, and keeps raw
    // pointers to their guard conditions, so a group destroyed while it spins is a use after free.
    rclcpp::CallbackGroup::SharedPtr data_group_;

    std::mutex tf_static_mu_;
    std::map<std::string, geometry_msgs::msg::TransformStamped> tf_static_;  // by child frame
    std::vector<SrvIn> srv_ins_;
    std::vector<SrvOut> srv_outs_;
    // Taps, used on the box's tap thread only (and closed after it stopped)
    void tap(std::size_t i, const TapEndpoint& ep, const AnyMsg& msg, const std::uint8_t* data, std::size_t size);
    std::unique_ptr<TapRecorder> recorder_;
    std::map<std::size_t, std::shared_ptr<rclcpp::GenericPublisher>> tap_pubs_;
    mutable std::mutex tap_file_mu_;
    std::string tap_file_;
    // Health: /diagnostics on every change and once a second (a plain publisher: also while inactive, e.g.
    // after a stop_box stop); stop_box runs the lifecycle deactivate on a thread of its own
    void publish_diagnostics();
    // EOS across boxes: our outputs' state on /_fw/<box>/flow, the senders' states we receive. Published on every
    // change and once a second, so that a receiver can count what never arrived (count_unarrived)
    void publish_flow();
    void on_flow(const std::string& source, const rclcpp::SerializedMessage& m);
    // mode: job: subscribes, then waits for the boxes that receive from this one; false: do not start
    bool before_start();
    void wait_acknowledged();  // what was sent is received, before the publishers close
    std::function<bool()> stop_check_;
    // flow_mu_ held; the inputs that ended are reported after it is released (that may end our outputs)
    void apply_flow(const std::string& source, std::vector<std::size_t>& ended);
    bool check_eos(In& in);
    void check_eos_deadlines();
    // flow_mu_ held: the messages of the source's last state that never arrived, counted as lost; the counts and
    // warnings are given after it is released
    struct Unarrived {
        std::size_t index;
        std::uint64_t lost;
        std::string warning;  // empty: none
    };
    void count_unarrived(const std::string& source, std::vector<Unarrived>& out);
    std::mutex flow_mu_;
    std::shared_ptr<rclcpp::GenericPublisher> flow_pub_;
    std::vector<std::shared_ptr<rclcpp::GenericSubscription>> flow_subs_;
    std::map<std::string, std::vector<FlowOutputState>> flows_;  // by source box: its latest state
    // EOS deadlines (eos_timeout): looked at every 50 ms while an input waits for its sender's last message, and
    // cancelled otherwise; arm_eos_timer() (flow_mu_ held) starts it when a target is set
    rclcpp::TimerBase::SharedPtr flow_timer_;
    void arm_eos_timer();
    rclcpp::JumpHandler::SharedPtr clock_jump_;  // simulated time: PERIOD follows /clock
    void publish_clock(Time t);                  // an mcap driver's time
    std::mutex clock_mu_;
    std::shared_ptr<rclcpp::Publisher<rosgraph_msgs::msg::Clock>> clock_pub_;
    rclcpp::Publisher<diagnostic_msgs::msg::DiagnosticArray>::SharedPtr diag_pub_;
    rclcpp::TimerBase::SharedPtr diag_timer_;
    std::mutex stopper_mu_;
    std::thread stopper_;
    const bool restart_process_;
    std::atomic<bool> restart_needed_{false};
    Container box_;  // last: destroyed first, so no worker sends to a released publisher
};

}  // namespace fw::ros
