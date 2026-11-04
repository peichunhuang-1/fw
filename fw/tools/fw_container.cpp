// fw_container (§5): runs one process box of a graph file as a ROS 2 LifecycleNode.
//
//   fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>]
//
// --graph-sha256 (from a launch file written by fw launch): the graph must still be the one the launch file was
// made from; otherwise the box does not start (a box added since would silently not run).
//
// Reads the graph and finds the project root, loads the block libraries the graph uses (ament index + manifests),
// runs the whole graph's load-time checks, then spins the node on a MultiThreadedExecutor. --autostart configures
// and activates it (until fw_agent, M4); otherwise the standard lifecycle services drive it.
//
// Exit codes: 0 stopped cleanly (SIGINT / SIGTERM: deactivate, cleanup, shutdown), or a job that ended well;
// 1 graph, library or configure error; 2 usage; 3 deactivate exceeded stop_timeout (the process must be
// restarted, §5); 4 a job ended with a block in error, or was stopped by a block's on_error: stop_box (§4.3).
//
// mode: job: once every block ended (EOS) and the box is idle (taps recorded), the box stops and the process
// exits.

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rcpputils/scope_exit.hpp>

#include "fw/graph_file.hpp"
#include "fw/package_index.hpp"
#include "fw/priority.hpp"
#include "fw/ros/box_node.hpp"

namespace {

std::atomic<bool> stop_requested{false};

void on_signal(int) { stop_requested = true; }

int usage() {
    std::fprintf(stderr, "usage: fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>]\n");
    return 2;
}

void print_all(const char* prefix, const std::vector<std::string>& lines) {
    for (const auto& l : lines) std::fprintf(stderr, "%s%s\n", prefix, l.c_str());
}

using State = lifecycle_msgs::msg::State;

// A MultiThreadedExecutor whose threads we start ourselves (as its spin() does), so the caller knows when all of
// them exist: they must be there before the box configures, or the configure-time detection (§4.3) would take
// them for threads a block created. No timeout and no thread counting, so load or other threads cannot fool it.
class BoxExecutor : public rclcpp::executors::MultiThreadedExecutor {
public:
    using MultiThreadedExecutor::MultiThreadedExecutor;

    // Starts the executor's other threads, calls ready(), then runs on the calling thread until cancelled
    void spin_after(const std::function<void()>& ready) {
        if (spinning.exchange(true)) throw std::runtime_error("spin_after() called while already spinning");
        RCPPUTILS_SCOPE_EXIT(this->spinning.store(false););
        std::vector<std::thread> threads;
        const std::size_t n = get_number_of_threads();
        for (std::size_t i = 0; i + 1 < n; ++i) threads.emplace_back([this, i] { run(i); });  // inherit our priority
        ready();
        run(n - 1);
        for (auto& t : threads) t.join();
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::string graph_path, box, expected_sha;
    bool autostart = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--graph" && i + 1 < argc) graph_path = argv[++i];
        else if (a == "--box" && i + 1 < argc) box = argv[++i];
        else if (a == "--autostart") autostart = true;
        else if (a == "--graph-sha256" && i + 1 < argc) expected_sha = argv[++i];
        else if (a == "--ros-args") break;  // ROS arguments follow (remapping, log level)
        else return usage();
    }
    if (graph_path.empty() || box.empty()) return usage();

    auto parsed = fw::parse_graph_file(graph_path);
    print_all("warning: ", parsed.warnings);
    print_all("error: ", parsed.errors);
    if (!parsed.graph) return 1;
    const auto& gf = *parsed.graph;
    if (!expected_sha.empty() && expected_sha != gf.sha256) {
        std::fprintf(stderr, "error: %s changed since its launch file was generated; regenerate it with "
                             "`fw launch %s`\n", graph_path.c_str(), graph_path.c_str());
        return 1;
    }
    if (gf.ros_distro != FW_ROS_DISTRO) {
        std::fprintf(stderr, "error: %s: ros_distro '%s', but this fw_container is built for '%s'\n",
                     graph_path.c_str(), gf.ros_distro.c_str(), FW_ROS_DISTRO);
        return 1;
    }
    if (!gf.spec.boxes.count(box)) {
        std::fprintf(stderr, "error: %s: no box '%s' in the graph\n", graph_path.c_str(), box.c_str());
        return 1;
    }
    const auto index = fw::read_package_index();
    auto errors = index.errors;
    const auto load = fw::load_graph_libraries(index, gf.spec);
    errors.insert(errors.end(), load.begin(), load.end());
    print_all("error: ", errors);
    if (!errors.empty()) return 1;

    // Our own signal handling: a signal asks for an orderly stop (deactivate drains within stop_timeout)
    rclcpp::init(argc, argv, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    rclcpp::NodeOptions options;
    options.parameter_overrides({rclcpp::Parameter("use_sim_time", gf.use_sim_time)});
    auto node = std::make_shared<fw::ros::BoxNode>(gf.spec, box, options);
    {
        const auto report = node->box().validate();  // the whole graph (appendix C)
        print_all("warning: ", report.warnings);
        print_all("error: ", report.errors);
        if (!report.ok()) {
            node.reset();
            rclcpp::shutdown();
            return 1;
        }
    }

    // The executor's threads take the box priority (§5): they are started from a thread that applied it
    BoxExecutor exec;
    exec.add_node(node->get_node_base_interface());
    std::promise<void> executor_ready;
    const auto& priority = gf.spec.boxes.at(box).priority;
    std::string priority_error;  // written before priority_failed is set
    std::atomic<bool> priority_failed{false};
    std::thread spin([&] {
        if (priority.set()) priority_error = fw::apply_priority(priority);
        if (!priority_error.empty()) {
            priority_failed = true;
            executor_ready.set_value();
            return;
        }
        exec.spin_after([&] { executor_ready.set_value(); });
    });
    executor_ready.get_future().wait();  // all executor threads exist before the box configures

    int code = 0;
    if (autostart) {
        if (node->configure().id() != State::PRIMARY_STATE_INACTIVE ||
            node->activate().id() != State::PRIMARY_STATE_ACTIVE) {
            std::fprintf(stderr, "error: box '%s' did not start (see the log above)\n", box.c_str());
            code = 1;
            stop_requested = true;
        }
    }
    const bool job = gf.spec.mode == fw::Mode::job;
    bool job_done = false;
    while (!stop_requested && rclcpp::ok() && !priority_failed) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!job) continue;
        if (node->box().eos_done()) {  // every block ended: let the taps finish, then stop
            node->box().wait_idle(gf.spec.boxes.at(box).stop_timeout);
            job_done = true;
            break;
        }
        if (node->box().stats().box_message.rfind("stopped: ", 0) == 0) {  // on_error: stop_box ended the job
            std::fprintf(stderr, "error: box '%s' stopped before its end: %s\n", box.c_str(),
                         node->box().stats().box_message.c_str());
            code = 4;
            break;
        }
    }
    if (job_done) {
        for (const auto& h : node->box().stats().health)
            if (h.health == fw::Health::error) {
                std::fprintf(stderr, "error: block '%s' ended in error: %s\n", h.block.c_str(), h.message.c_str());
                code = 4;
            }
    }
    if (priority_failed) {
        std::fprintf(stderr, "error: box '%s': executor: priority: %s\n", box.c_str(), priority_error.c_str());
        code = 1;
    }

    // Orderly stop: deactivate (drains within stop_timeout), cleanup, shutdown
    if (node->get_current_state().id() == State::PRIMARY_STATE_ACTIVE) node->deactivate();
    if (node->box().state() == fw::LifecycleState::needs_restart) {
        std::fprintf(stderr, "error: box '%s' did not stop within stop_timeout; the process must be restarted\n",
                     box.c_str());
        code = 3;
    } else {
        if (node->get_current_state().id() == State::PRIMARY_STATE_INACTIVE) node->cleanup();
        node->shutdown();
    }
    exec.cancel();
    spin.join();
    exec.remove_node(node->get_node_base_interface());
    if (code == 3) {
        std::fflush(nullptr);
        std::_Exit(3);  // threads left behind cannot be joined (§5): leave without running destructors
    }
    node.reset();
    rclcpp::shutdown();
    return code;
}
