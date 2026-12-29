// Suite 1A, the other side: the loop of bench_group_rt run by ros2_control instead of an fw group, to compare like
// with like. Not a ctest (its numbers are the machine's); bench/run_bench.py runs it when it is built (it needs
// ros-humble-controller-manager and ros-humble-realtime-tools).
//
// The loop: a hardware_interface::SystemInterface reads (the device) -> a controller_interface::ControllerInterface
// burns --work-us (the PID, 20 us) -> the system interface writes, in a controller_manager::ControllerManager, at
// 100, 500 and 1000 Hz. The thread that runs it is ros2_control_node's own (Humble, controller_manager 2.54): its
// realtime settings are the node's parameters thread_priority, cpu_affinity and lock_memory, applied with
// realtime_tools as the node applies them; the controller manager's node spins in a MultiThreadedExecutor, as there;
// the loop sleeps with std::this_thread::sleep_until on the system clock and, when it is late, runs the periods it
// missed back to back (it catches up; an fw group skips them). The cases are the rows of bench_group_rt that
// ros2_control can express:
//
//   R2C_G1      default scheduling, no noise
//   R2C_G2      default scheduling, with the noise
//   R2C_G4      thread_priority 80 (SCHED_FIFO), with the noise
//   R2C_G5      thread_priority 80 + cpu_affinity the last CPU + lock_memory, with the noise
//   R2C_G7      as G4, the loop, the executor's threads and the writer on the last CPU; a thread of normal priority
//               writes the controller a setpoint without pause through realtime_tools::RealtimeBuffer
//               (writeFromNonRT; the controller reads it with readFromRT, which does not wait: while the writer
//               holds the buffer it reads the previous setpoint)
//   R2C_G7_sub  as G7, the setpoint published on a topic every 50 us; the controller's subscription writes it into
//               the RealtimeBuffer (the usual way a ros2_control controller takes a setpoint)
//   R2C_G8      as G4, the controller publishes its state every cycle through realtime_tools::RealtimePublisher
//               (whose own thread publishes); bench_group_rt's G8 does the same with a block outside the group
//
// G3 (the box's nice) and G6 (two loops and a resource shared with a third party) have no ros2_control
// counterpart. The noise is bench_group_rt's: one thread per CPU at normal priority, each burning CPU and sweeping
// 4 MB of memory; and inside the process, where bench_group_rt's box has a driver that feeds a worker block, a timer
// of the controller manager's executor that burns 150 us every 200 us.
//
// Per case, as bench_group_rt's (nanoseconds, from the loop's own thread):
//   start_delay      how late each cycle started against the loop's schedule (the time it slept until)
//   chain_latency    from the system interface's read to its write in the same cycle
//   inter_cycle_gap  between two cycles' starts
//   caught_up        cycles that started a whole period or more late: the loop ran them without sleeping
//   minflt, majflt, nivcsw, thread_cpu_ms_per_s, thread_cpu_us_per_cycle   of the loop's thread (RUSAGE_THREAD)
// A case that needs a permission the process does not have (SCHED_FIFO, a CPU, an unlimited memlock) is reported
// skipped with the reason, as bench_group_rt does (ros2_control_node itself would only warn and run without it).
//
//   bench_ros2_control [--profile quick|standard] [--rates 100,500,1000] [--cases G1,G2,G4,G5,G7,G7_sub,G8]
//                      [--seconds S] [--cycles N] [--work-us U]
//
// quick: 3 s per case; standard: 40 s per case (as bench_group_rt).

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <controller_interface/controller_interface.hpp>
#include <controller_manager/controller_manager.hpp>
#include <controller_manager_msgs/srv/switch_controller.hpp>
#include <hardware_interface/hardware_info.hpp>
#include <hardware_interface/resource_manager.hpp>
#include <hardware_interface/system_interface.hpp>
#include <hardware_interface/types/hardware_interface_return_values.hpp>
#include <lifecycle_msgs/msg/state.hpp>
#include <rclcpp/rclcpp.hpp>
#include <realtime_tools/realtime_buffer.hpp>
#include <realtime_tools/realtime_helpers.hpp>
#include <realtime_tools/realtime_publisher.hpp>
#include <std_msgs/msg/float64.hpp>

#include "bench_common.hpp"

namespace fb = fw::bench;
using namespace std::chrono_literals;

namespace {

std::atomic<std::int64_t> work_ns{20'000};

// What the loop records (written by the loop's thread only, read after it stopped)
struct Slot {
    std::atomic<bool> measuring{false};
    std::atomic<std::uint64_t> measured{0};
    bool started = false;  // the first measured cycle has begun
    std::int64_t read_mono = 0;
    std::uint64_t caught_up = 0;
    fb::LatencyHistogram start_delay, chain, gap;
    fb::RusageProbe first_ru, last_ru;
    void reset() {
        measuring = false;
        measured = 0;
        started = false;
        read_mono = 0;
        caught_up = 0;
        start_delay.reset();
        chain.reset();
        gap.reset();
        first_ru = last_ru = {};
    }
};
Slot g_slot;

// ---- The noise outside the process's loop: bench_group_rt's ----

class Noise {
public:
    void start() {
        stop_ = false;
        const unsigned n = std::max(1u, std::thread::hardware_concurrency());
        for (unsigned i = 0; i < n; ++i)
            threads_.emplace_back([this, i] {
                fb::name_thread("bench:noise-" + std::to_string(i));
                std::vector<char> mem(4u << 20);
                std::size_t at = 0;
                while (!stop_.load(std::memory_order_relaxed)) {
                    fb::burn_cpu(500'000);
                    for (std::size_t k = 0; k < 256; ++k, at = (at + 4096) % mem.size()) mem[at] = char(at);
                }
            });
    }
    void stop() {
        stop_ = true;
        for (auto& t : threads_) t.join();
        threads_.clear();
    }
    ~Noise() {
        if (!threads_.empty()) stop();
    }

private:
    std::atomic<bool> stop_{false};
    std::vector<std::thread> threads_;
};

int last_cpu() {
    const unsigned n = std::thread::hardware_concurrency();
    return n ? int(n) - 1 : 0;
}

// ---- The case ----

struct CaseSpec {
    std::string name;  // G1, G2, ...
    bool noise = true;
    int priority = 0;  // thread_priority; 0: default scheduling
    bool pin = false;  // cpu_affinity: the loop on the last CPU
    bool lock_memory = false;
    bool all_on_last_cpu = false;  // the executor's threads and the setpoint writer on the last CPU too (G7)
    bool rtbuf_writer = false;
    bool sub_writer = false;
    bool rt_pub = false;
};

const std::vector<CaseSpec>& all_cases() {
    //                                       noise  prio  pin    lock   all    rtbuf  sub    rtpub
    static const std::vector<CaseSpec> v = {
        {"G1", false, 0, false, false, false, false, false, false},
        {"G2", true, 0, false, false, false, false, false, false},
        {"G4", true, 80, false, false, false, false, false, false},
        {"G5", true, 80, true, true, false, false, false, false},
        {"G7", true, 80, true, false, true, true, false, false},
        {"G7_sub", true, 80, true, false, true, false, true, false},
        {"G8", true, 80, false, false, false, false, false, true},
    };
    return v;
}

// ---- The device: read -> a state interface, a command interface -> write ----

class BenchArmHardware : public hardware_interface::SystemInterface {
public:
    std::vector<hardware_interface::StateInterface> export_state_interfaces() override {
        std::vector<hardware_interface::StateInterface> out;
        out.emplace_back("arm", "position", &pos_);
        return out;
    }
    std::vector<hardware_interface::CommandInterface> export_command_interfaces() override {
        std::vector<hardware_interface::CommandInterface> out;
        out.emplace_back("arm", "effort", &cmd_);
        return out;
    }
    hardware_interface::return_type read(const rclcpp::Time&, const rclcpp::Duration&) override {
        g_slot.read_mono = fb::mono_ns();
        pos_ += 1.0;
        return hardware_interface::return_type::OK;
    }
    hardware_interface::return_type write(const rclcpp::Time&, const rclcpp::Duration&) override {
        if (g_slot.measuring.load(std::memory_order_relaxed) && g_slot.started) {
            g_slot.chain.record(fb::mono_ns() - g_slot.read_mono);
            g_slot.last_ru = fb::probe_rusage(true);
            g_slot.measured.fetch_add(1, std::memory_order_release);
        }
        return hardware_interface::return_type::OK;
    }

private:
    double pos_ = 0.0;
    double cmd_ = 0.0;
};

// ---- The PID: a controller, with the case's setpoint input or state output ----

class BenchPidController : public controller_interface::ControllerInterface {
public:
    BenchPidController(const CaseSpec& c, std::string prefix) : c_(c), prefix_(std::move(prefix)) {
        rt_buf_.initRT(0.0);
    }
    void write_setpoint(double v) { rt_buf_.writeFromNonRT(v); }

    controller_interface::InterfaceConfiguration command_interface_configuration() const override {
        return {controller_interface::interface_configuration_type::INDIVIDUAL, {"arm/effort"}};
    }
    controller_interface::InterfaceConfiguration state_interface_configuration() const override {
        return {controller_interface::interface_configuration_type::INDIVIDUAL, {"arm/position"}};
    }
    controller_interface::CallbackReturn on_init() override { return controller_interface::CallbackReturn::SUCCESS; }
    controller_interface::CallbackReturn on_configure(const rclcpp_lifecycle::State&) override {
        if (c_.sub_writer)
            sub_ = get_node()->create_subscription<std_msgs::msg::Float64>(
                prefix_ + "/setpoint", rclcpp::QoS(4),
                [this](const std_msgs::msg::Float64::SharedPtr msg) { rt_buf_.writeFromNonRT(msg->data); });
        if (c_.rt_pub) {
            auto pub = get_node()->create_publisher<std_msgs::msg::Float64>(prefix_ + "/state", rclcpp::QoS(4));
            rt_pub_ = std::make_unique<realtime_tools::RealtimePublisher<std_msgs::msg::Float64>>(pub);
        }
        return controller_interface::CallbackReturn::SUCCESS;
    }
    controller_interface::return_type update(const rclcpp::Time&, const rclcpp::Duration&) override {
        const double pos = state_interfaces_[0].get_value();
        double target = 0.0;
        if (c_.rtbuf_writer || c_.sub_writer)
            if (const double* p = rt_buf_.readFromRT()) target = *p;
        fb::burn_cpu(work_ns.load(std::memory_order_relaxed));
        command_interfaces_[0].set_value(pos + target);
        if (rt_pub_ && rt_pub_->trylock()) {
            rt_pub_->msg_.data = pos;
            rt_pub_->unlockAndPublish();
        }
        return controller_interface::return_type::OK;
    }

private:
    CaseSpec c_;
    std::string prefix_;
    realtime_tools::RealtimeBuffer<double> rt_buf_;
    rclcpp::Subscription<std_msgs::msg::Float64>::SharedPtr sub_;
    std::unique_ptr<realtime_tools::RealtimePublisher<std_msgs::msg::Float64>> rt_pub_;
};

hardware_interface::HardwareInfo make_hw_info() {
    hardware_interface::HardwareInfo info;
    info.name = "bench_arm";
    info.type = "system";
    hardware_interface::ComponentInfo joint;
    joint.name = "arm";
    joint.type = "joint";
    hardware_interface::InterfaceInfo pos, eff;
    pos.name = "position";
    eff.name = "effort";
    joint.state_interfaces.push_back(pos);
    joint.command_interfaces.push_back(eff);
    info.joints.push_back(joint);
    return info;
}

// Whether this process may use the case's settings (tried on a short-lived thread; lock_memory is not tried, it
// would stay for the cases after: its limit is read instead). Empty when it may.
std::string may_use(const CaseSpec& c) {
    std::string why;
    std::thread([&] {
        if (c.pin || c.all_on_last_cpu)
            if (const auto r = realtime_tools::set_current_thread_affinity(last_cpu()); !r.first) {
                why = "cpu_affinity " + std::to_string(last_cpu()) + " refused: " + r.second;
                return;
            }
        if (c.priority && !realtime_tools::configure_sched_fifo(c.priority))
            why = "SCHED_FIFO " + std::to_string(c.priority) + " refused (" + std::strerror(errno) +
                  "; Docker: --cap-add SYS_NICE --ulimit rtprio=99)";
    }).join();
    if (!why.empty()) return why;
    if (c.lock_memory) {
        rlimit rl{};
        getrlimit(RLIMIT_MEMLOCK, &rl);
        if (rl.rlim_cur != RLIM_INFINITY)
            return "lock_memory needs an unlimited memlock limit (Docker: --ulimit memlock=-1)";
    }
    return {};
}

struct Options {
    std::vector<int> rates{100, 500, 1000};
    std::vector<std::string> cases{"G1", "G2", "G4", "G5", "G7", "G7_sub", "G8"};
    double seconds = 3;
    std::uint64_t cycles = 0;  // instead of seconds when set
    double warmup_s = 0.5;
};

std::uint64_t cycles_for(const Options& o, int hz) {
    return o.cycles ? o.cycles : std::max<std::uint64_t>(10, static_cast<std::uint64_t>(o.seconds * hz));
}

std::string run_case(const CaseSpec& c, int hz, const Options& o, std::string& error) {
    const std::int64_t period_ns = 1'000'000'000 / hz;
    const std::uint64_t cycles = cycles_for(o, hz);
    g_slot.reset();
    std::string id = c.name + "_" + std::to_string(hz);

    // ros2_control_node locks the memory first, before its loop's thread is made
    if (c.lock_memory)
        if (const auto r = realtime_tools::lock_memory(); !r.first) {
            error = "lock_memory: " + r.second;
            return {};
        }

    auto exec = std::make_shared<rclcpp::executors::MultiThreadedExecutor>();
    auto rm = std::make_unique<hardware_interface::ResourceManager>();
    rm->import_component(std::make_unique<BenchArmHardware>(), make_hw_info());
    rclcpp_lifecycle::State active(lifecycle_msgs::msg::State::PRIMARY_STATE_ACTIVE, "active");
    rm->set_component_state("bench_arm", active);
    auto opts = controller_manager::get_cm_node_options();
    opts.parameter_overrides({{"update_rate", hz}});
    auto cm = std::make_shared<controller_manager::ControllerManager>(std::move(rm), exec, "cm_" + id, "", opts);
    exec->add_node(cm);

    const std::string pfx = "/bench_r2c_" + id;
    auto ctrl = std::make_shared<BenchPidController>(c, pfx);
    cm->add_controller(ctrl, "bench_pid", "bench_pid");
    if (cm->configure_controller("bench_pid") != controller_interface::return_type::OK) {
        if (c.lock_memory) munlockall();
        error = "configure_controller failed";
        return {};
    }

    // The noise inside the process: a timer of the executor, 150 us of work every 200 us
    rclcpp::Node::SharedPtr noise_node;
    rclcpp::TimerBase::SharedPtr noise_timer;
    if (c.noise) {
        noise_node = std::make_shared<rclcpp::Node>("noise_" + id);
        noise_timer = noise_node->create_wall_timer(200us, [] { fb::burn_cpu(150'000); });
        exec->add_node(noise_node);
    }
    rclcpp::Node::SharedPtr pub_node;
    rclcpp::Publisher<std_msgs::msg::Float64>::SharedPtr sp_pub;
    if (c.sub_writer) {
        pub_node = std::make_shared<rclcpp::Node>("setpoint_" + id);
        sp_pub = pub_node->create_publisher<std_msgs::msg::Float64>(pfx + "/setpoint", rclcpp::QoS(4));
    }
    // The executor's threads are made by spin(): they inherit this thread's CPU
    std::thread exec_thread([&] {
        fb::name_thread("r2c:exec");
        if (c.all_on_last_cpu) realtime_tools::set_current_thread_affinity(last_cpu());
        exec->spin();
    });

    // ros2_control_node's loop's thread (controller_manager 2.54, ros2_control_node.cpp), the measuring added
    std::atomic<bool> stop_rt{false}, rt_ready{false};
    std::string rt_why;
    std::thread rt_thread([&] {
        fb::name_thread("r2c:rt");
        if (c.pin)
            if (const auto r = realtime_tools::set_current_thread_affinity(last_cpu()); !r.first) rt_why = r.second;
        if (c.priority && !realtime_tools::configure_sched_fifo(c.priority)) rt_why = "SCHED_FIFO refused";
        rt_ready = true;
        const auto period = std::chrono::nanoseconds(1'000'000'000 / cm->get_update_rate());
        const auto cm_now = std::chrono::nanoseconds(cm->now().nanoseconds());
        std::chrono::time_point<std::chrono::system_clock, std::chrono::nanoseconds> next_iteration_time{cm_now};
        rclcpp::Time previous_time = cm->now();
        std::int64_t last_start = 0;
        while (!stop_rt.load(std::memory_order_relaxed)) {
            const auto current_time = cm->now();
            const auto measured_period = current_time - previous_time;
            previous_time = current_time;
            if (g_slot.measuring.load(std::memory_order_relaxed)) {
                // next_iteration_time: the time this cycle slept until
                const std::int64_t start = fb::mono_ns();
                const std::int64_t late = (std::chrono::system_clock::now() - next_iteration_time).count();
                if (!g_slot.started) {
                    g_slot.started = true;
                    g_slot.first_ru = fb::probe_rusage(true);
                } else {
                    g_slot.start_delay.record(std::max<std::int64_t>(0, late));
                    if (late >= period_ns) ++g_slot.caught_up;
                    g_slot.gap.record(start - last_start);
                }
                last_start = start;
            }
            cm->read(cm->now(), measured_period);
            cm->update(cm->now(), measured_period);
            cm->write(cm->now(), measured_period);
            next_iteration_time += period;
            std::this_thread::sleep_until(next_iteration_time);
        }
    });
    while (!rt_ready.load()) std::this_thread::sleep_for(1ms);

    auto finish = [&] {
        stop_rt = true;
        rt_thread.join();
        exec->cancel();
        exec_thread.join();
        if (c.lock_memory) munlockall();  // the cases after G5 run unlocked again
    };
    if (!rt_why.empty()) {
        finish();
        error = rt_why;
        return {};
    }
    using SwitchSrv = controller_manager_msgs::srv::SwitchController;
    if (cm->switch_controller({"bench_pid"}, {}, SwitchSrv::Request::STRICT, true, rclcpp::Duration(2, 0)) !=
        controller_interface::return_type::OK) {
        finish();
        error = "switch_controller failed";
        return {};
    }

    std::atomic<bool> stop_sp{false};
    std::thread sp_thread;
    if (c.rtbuf_writer || c.sub_writer)
        sp_thread = std::thread([&] {
            fb::name_thread("r2c:setpoint");
            if (c.all_on_last_cpu) realtime_tools::set_current_thread_affinity(last_cpu());
            double v = 0.0;
            while (!stop_sp.load(std::memory_order_relaxed)) {
                v += 1.0;
                if (c.rtbuf_writer) {
                    ctrl->write_setpoint(v);
                } else {
                    std_msgs::msg::Float64 msg;
                    msg.data = v;
                    sp_pub->publish(msg);
                    std::this_thread::sleep_for(50us);
                }
            }
        });

    Noise noise;
    if (c.noise) noise.start();
    std::this_thread::sleep_for(std::chrono::duration<double>(o.warmup_s));
    g_slot.measuring = true;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration<double>(2.0 * double(cycles) / hz + 5.0);
    while (g_slot.measured.load(std::memory_order_acquire) < cycles && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(7ms);  // not a multiple of the periods
    g_slot.measuring = false;
    if (c.noise) noise.stop();
    if (sp_thread.joinable()) {
        stop_sp = true;
        sp_thread.join();
    }
    finish();

    const fb::RusageProbe f = g_slot.last_ru - g_slot.first_ru;
    const std::int64_t cpu_ns = f.user_ns + f.system_ns;
    const std::uint64_t cyc = g_slot.measured.load();
    const double span_s = double(cyc) * double(period_ns) / 1e9;
    if (cyc < cycles) error = "measured " + std::to_string(cyc) + " of " + std::to_string(cycles) + " cycles";
    const std::string loop = fb::Json::Object()
                                 .add("period_ns", period_ns)
                                 .add("cycles", cyc)
                                 .raw("start_delay", g_slot.start_delay.json())
                                 .raw("chain_latency", g_slot.chain.json())
                                 .raw("inter_cycle_gap", g_slot.gap.json())
                                 .add("late_starts", g_slot.start_delay.above(period_ns / 10))
                                 .add("caught_up", g_slot.caught_up)
                                 .add("thread_cpu_ms_per_s", span_s > 0 ? double(cpu_ns) / 1e6 / span_s : 0.0)
                                 .add("thread_cpu_us_per_cycle", cyc > 0 ? double(cpu_ns) / 1e3 / double(cyc) : 0.0)
                                 .add("minflt", f.minflt)
                                 .add("majflt", f.majflt)
                                 .add("nivcsw", f.nivcsw)
                                 .add("p9999_meaningful", cyc >= 10000)
                                 .str();
    return fb::Json::Object()
        .add("rate_hz", hz)
        .add("work_ns", work_ns.load())
        .add("sched", c.priority ? "SCHED_FIFO " + std::to_string(c.priority) : std::string("default"))
        .raw("loop", loop)
        .str();
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string x; std::getline(in, x, ',');)
        if (!x.empty()) out.push_back(x);
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (!v) {
            std::fprintf(stderr, "bench_ros2_control: %s needs a value\n", a.c_str());
            return 2;
        }
        ++i;
        if (a == "--profile") {
            o.seconds = !std::strcmp(v, "standard") ? 40 : 3;
        } else if (a == "--rates") {
            o.rates.clear();
            for (const auto& r : split(v)) o.rates.push_back(std::atoi(r.c_str()));
        } else if (a == "--cases") {
            o.cases = split(v);
        } else if (a == "--seconds") {
            o.seconds = std::atof(v);
        } else if (a == "--cycles") {
            o.cycles = std::strtoull(v, nullptr, 10);
        } else if (a == "--work-us") {
            work_ns = std::int64_t(std::atof(v) * 1000);
        } else {
            std::fprintf(stderr, "bench_ros2_control: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    const auto& all = all_cases();
    for (const auto& want : o.cases)
        if (std::none_of(all.begin(), all.end(), [&](const CaseSpec& c) { return c.name == want; })) {
            std::fprintf(stderr, "bench_ros2_control: no case %s (G1, G2, G4, G5, G7, G7_sub, G8)\n", want.c_str());
            return 2;
        }
    rclcpp::init(0, nullptr);
    fb::name_thread("bench:main");
    fb::Report rep("bench_ros2_control");
    if (!fb::release_build()) rep.note("not a Release build: numbers are not comparable");
    rep.note(
        "the loop is ros2_control_node's (Humble): it catches up on periods it missed where an fw group skips them; "
        "start_delay is against the loop's own schedule");
    int failed = 0;
    for (int hz : o.rates) {
        if (hz <= 0) continue;
        for (const auto& want : o.cases) {
            const CaseSpec& c = *std::find_if(all.begin(), all.end(),
                                              [&](const CaseSpec& x) { return x.name == want; });
            const std::string name = "R2C_" + want + "_" + std::to_string(hz) + "hz";
            if (const std::string why = may_use(c); !why.empty()) {
                std::printf("%-18s skipped: %s\n", name.c_str(), why.c_str());
                rep.skip_case(name, why, "ros2_control");
                continue;
            }
            std::string error;
            const std::string m = run_case(c, hz, o, error);
            if (m.empty()) {
                ++failed;
                std::printf("%-18s FAILED: %s\n", name.c_str(), error.c_str());
                rep.skip_case(name, "failed: " + error, "ros2_control");
                continue;
            }
            if (!error.empty()) rep.note(name + ": " + error);
            std::printf("%-18s start_delay %s\n%-18s chain       %s\n", name.c_str(), g_slot.start_delay.line().c_str(),
                        "", g_slot.chain.line().c_str());
            std::fflush(stdout);
            rep.add_case(name, m, "ros2_control");
        }
    }
    rep.emit();
    rclcpp::shutdown();
    return failed ? 1 : 0;
}
