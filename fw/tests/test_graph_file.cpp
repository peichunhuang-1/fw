// The graph file: parsing into GraphSpec, errors with file:line:col, the project root, the kind key
// check and queue overrides that keep the declared policy.

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "box_test.hpp"
#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/graph_file.hpp"
#include "fw/launch_file.hpp"
#include "../src/model.hpp"
#include "../src/sha256.hpp"

namespace {

void relay(const int& x, int& y) { y = x; }
void sink(const int&) {}
void source(fw::DriverContext&) {}

namespace fs = std::filesystem;

// A project folder with a package.xml; graphs go in its graphs/
struct Project : fwtest::TempFolder {
    Project() : TempFolder("graph_test") {
        write("package.xml", "<package/>");
        fs::create_directories(root / "graphs");
    }
    std::string graph(const std::string& name = "g.graph.yaml") const { return path("graphs/" + name); }
};

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

}  // namespace

FW_REGISTER_ALGORITHM(relay, INPUTS(("x", int, trigger, QUEUE(4, drop_newest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(sink, INPUTS(("x", int, trigger)));
FW_REGISTER_DRIVER(source, OUTPUTS(("out", int)));

TEST_CASE(durations) {
    using namespace std::chrono_literals;
    CHECK(fw::parse_duration("60s") == fw::Duration(60s));
    CHECK(fw::parse_duration("500ms") == fw::Duration(500ms));
    CHECK(fw::parse_duration("1.5m") == fw::Duration(90s));
    CHECK(fw::parse_duration("2h") == fw::Duration(7200s));
    CHECK(fw::parse_duration("250us") == fw::Duration(250us));
    CHECK(fw::parse_duration("7ns") == fw::Duration(7ns));
    CHECK(!fw::parse_duration("5"));
    CHECK(!fw::parse_duration("5 s"));
    CHECK(!fw::parse_duration("s"));
    CHECK(!fw::parse_duration("5sec"));
}

TEST_CASE(full_graph) {
    Project p;
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
use_sim_time: true
mode: job
cores: 8
boxes:
  slam:
    workers: 6
    stop_timeout: 60s
    eos_timeout: 2s
    connect_timeout: 4s
    stats_window: 500ms
    detection_min_samples: 30
    tap_record: true
    tap_queue: 64
    on_crash: restart
    restart_backoff: 2s
    max_restarts: 3
    restart_window: 10m
    priority: { realtime: 80, cpus: [2, 3], lock_memory: true }
    blocks:
      src:  { driver: source }
      r:    { algorithm: relay, threads: 2, queue: { x: 1 }, max_wait: { x: 50ms },
              on_error: restart, restart_backoff: 2s, max_restarts: 3, restart_window: 10m, input_timeout: { x: 50ms } }
      r2:   { algorithm: relay, queue: { x: { depth: 2, policy: drop_oldest } }, max_wait: { x: unbounded } }
  io:
    priority: { nice: -5 }
    on_crash: report
    blocks:
      s:    { algorithm: sink }
      scan: { ros: scan_in, topics: { scan: /scan } }
      odom: { ros: odom_out, topics: { odom: { topic: /odom, stamp: message,
                                               qos: { reliability: best_effort, depth: 5, durability: transient_local } },
                                       tf: { topic: '', static: true } } }
      init: { ros: init_in, service: { name: /init, timeout: 2s, max_inflight: 3 } }
edges:
  - src.out -> r.x
  - r.y -> [r2.x, s.x]
  - { from: r2.y, to: s.x, qos: { reliability: reliable, depth: 10 } }
taps:
  - { output: r.y, record: true }
  - { output: r2.y, publish: true }
  - { resource: atlas, period: 500ms, publish: true }
)",
                                        p.graph());
    for (const auto& e : r.errors) std::printf("  %s\n", e.c_str());
    CHECK(r.graph && r.errors.empty() && r.warnings.empty());
    if (!r.graph) return;
    const auto& gf = *r.graph;
    const auto& g = gf.spec;
    CHECK(gf.version == 1 && gf.ros_distro == "humble" && gf.use_sim_time && gf.mode == "job" &&
          g.mode == fw::Mode::job && g.cores == 8u);
    CHECK(g.boxes.at("slam").eos_timeout == std::chrono::seconds(2) &&
          g.boxes.at("io").eos_timeout == std::chrono::seconds(5));
    CHECK(g.boxes.at("slam").connect_timeout == std::chrono::seconds(4) &&
          g.boxes.at("io").connect_timeout == std::chrono::seconds(30));
    CHECK(gf.project_root == p.root.lexically_normal().string());
    CHECK(gf.spec.root == gf.project_root);  // URIs resolve against it
    const auto& slam = g.boxes.at("slam");
    CHECK(slam.workers == 6 && slam.stop_timeout == std::chrono::seconds(60) &&
          slam.stats_window == std::chrono::milliseconds(500) && slam.detection_min_samples == 30 &&
          slam.tap_queue == 64);
    CHECK(slam.tap_record);  // true / false
    CHECK(slam.priority.realtime == 80 && !slam.priority.nice && slam.priority.cpus == std::vector<int>({2, 3}) &&
          slam.priority.lock_memory);
    CHECK(g.boxes.at("io").priority.nice == -5 && g.boxes.at("io").workers == 2);
    CHECK(slam.restart_on_crash && slam.restart_backoff == std::chrono::seconds(2) && slam.max_restarts == 3u &&
          slam.restart_window == std::chrono::minutes(10));
    CHECK(!g.boxes.at("io").restart_on_crash && !g.boxes.at("io").restart_backoff);
    CHECK(g.blocks.size() == 7);
    auto& gg = const_cast<fw::GraphSpec&>(g);
    const auto& src = gg.block("src");
    CHECK(src.type == "source" && src.kind == "driver" && src.box == "slam");
    const auto& rr = gg.block("r");
    CHECK(rr.kind == "algorithm" && rr.threads == 2u && rr.queue.at("x").depth == 1 && !rr.queue.at("x").policy &&
          !rr.max_wait.at("x").unbounded && rr.max_wait.at("x").value == std::chrono::milliseconds(50));
    CHECK(rr.on_error == fw::OnError::restart && rr.restart_backoff == std::chrono::seconds(2) &&
          rr.max_restarts == 3u && rr.restart_window == std::chrono::minutes(10) &&
          rr.input_timeout.at("x") == std::chrono::milliseconds(50));
    CHECK(gg.block("src").on_error == fw::OnError::report && !gg.block("src").restart_backoff);
    const auto& r2 = gg.block("r2");
    CHECK(r2.queue.at("x").depth == 2 && r2.queue.at("x").policy == fw::QueuePolicy::drop_oldest &&
          r2.max_wait.at("x").unbounded);
    CHECK(gg.block("scan").kind == "ros" && gg.block("scan").ros.at("scan").topic == "/scan" &&
          !gg.block("scan").ros.at("scan").stamp && gg.block("scan").box == "io");
    const auto& odom = gg.block("odom").ros;
    CHECK(odom.at("odom").topic == "/odom" && odom.at("odom").stamp == fw::RosStamp::message &&
          odom.at("odom").qos.reliability == fw::Reliability::best_effort && odom.at("odom").qos.depth == 5u &&
          odom.at("odom").qos.durability == fw::Durability::transient_local && odom.at("tf").static_);
    const auto& init = gg.block("init").service;
    CHECK(init.name == "/init" && init.timeout == std::chrono::seconds(2) && init.max_inflight == 3u);
    CHECK(g.edges.size() == 4);
    CHECK(g.edges[0].from == "src.out" && g.edges[0].to == "r.x" && !g.edges[0].qos);
    CHECK(g.edges[1].from == "r.y" && g.edges[1].to == "r2.x" && g.edges[2].to == "s.x");
    CHECK(g.edges[3].qos && g.edges[3].qos->reliability == fw::Reliability::reliable && g.edges[3].qos->depth == 10u);
    CHECK(g.taps.size() == 3 && g.taps[0].output == "r.y" && g.taps[0].record && !g.taps[0].publish &&
          g.taps[1].publish && !g.taps[1].record);
    CHECK(g.taps.size() == 3 && g.taps[2].resource == "atlas" && g.taps[2].output.empty() &&  // a resource tap
          g.taps[2].period == std::chrono::milliseconds(500) && g.taps[2].publish);
}

// The root is one text, however the graph's path was written: it goes in front of every file's path, and is compared
TEST_CASE(project_root_of_a_path_with_dots) {
    const Project p;
    for (const char* name : {"./graphs/g.graph.yaml", "graphs/../graphs/g.graph.yaml", "graphs//g.graph.yaml"}) {
        const auto r = fw::parse_graph_text("version: 1\nros_distro: humble\nboxes: { a: { blocks: {} } }\n",
                                            p.path(name));
        CHECK(r.graph && r.graph->project_root == p.root.string() && r.graph->runtime_root == p.root.string());
    }
}

TEST_CASE(errors_carry_file_line_col) {
    Project p;
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  a:
    worker: 2
    stop_timeout: 5
    blocks:
      x: { algorithm: relay, queue: { x: 0 } }
      y: { algorithm: relay, driver: source }
      z: { threads: 2 }
      t: { algorithm: relay, topics: { y: /y } }
      u: { algorithm: relay, params: config://u.yaml }
      v: { algorithm: relay, on_error: reboot }
  b:
    priority: { nice: 5, realtime: 10 }
    on_crash: restart
    blocks:
      x: { algorithm: sink }
      w: { transport: ws }
edges:
  - x.y => y.x
  - { from: x.y, to: y.x, queue: 4 }
  - x.y -> [y.x, zz]
  - { from: x.y }
taps:
  - { record: true }
mode: jobs
)",
                                        p.graph("bad.graph.yaml"));
    CHECK(!r.graph);
    const std::string f = p.graph("bad.graph.yaml");
    CHECK(has(r.errors, f + ":5:5: unknown key 'worker' in box 'a' (did you mean 'workers'?)"));
    CHECK(has(r.errors,
              f + ":6:19: box 'a' stop_timeout is a duration with a unit (ns, us, ms, s, m, h), e.g. 500ms, not '5'"));
    CHECK(has(r.errors, ":8:42: block 'x' queue 'x' must be at least 1"));
    CHECK(has(r.errors,
              ":9:10: block 'y' names its kind once: algorithm: <type>, driver: <type>, device: <type>, "
              "ros: <type> or tree: <file>"));
    CHECK(has(r.errors, ":10:10: block 'z' names its kind once"));
    CHECK(has(r.errors, ":11:38: block 't': topics binds the ports of ROS boundary blocks (ros: <type>)"));
    CHECK(has(r.errors, ":12:30: unknown key 'params' in block 'u'"));  // parameters are connections
    CHECK(has(r.errors, "block 'v' on_error is one of report, restart, stop_box, not 'reboot'"));
    CHECK(has(r.errors, "box 'b' priority sets both nice and realtime; choose one"));
    CHECK(has(r.errors, "block 'x' is declared twice; block names are unique in the whole graph"));
    CHECK(has(r.errors, "transport blocks (gRPC / WebSocket) are not implemented yet"));
    CHECK(has(r.errors, ":21:5: edge 'x.y => y.x' is written 'a.out -> b.in'"));
    CHECK(has(r.errors, "edge 'x.y -> y.x': queue applies to a connection into a URI (a plugin's write port)"));
    CHECK(has(r.errors, "edge: 'zz' is not block.port"));
    CHECK(has(r.errors, "an edge needs from and to"));
    CHECK(has(r.errors, "a tap needs an output (block.port)"));
    CHECK(has(r.errors, ":27:7: mode is one of service, job, not 'jobs'"));
}

TEST_CASE(init_of_a_builtin_when_port) {
    Project p;
    const auto text = [](const std::string& init) {
        return "version: 1\nros_distro: humble\nboxes:\n  b:\n    blocks:\n      g: { algorithm: fw/Gate, init: " +
               init +
               " }\n      r: { algorithm: relay }\n      s: { algorithm: sink }\n"
               "edges:\n  - r.y -> g.in\n  - g.out -> s.x\n";
    };
    const auto r = fw::parse_graph_text(text("{ when: true }"), p.graph());
    CHECK(r.errors.empty());
    CHECK(r.graph && r.graph->spec.blocks[0].init.at("when"));
    if (r.graph) CHECK(fw::Container(r.graph->spec).validate().ok());
    const auto bad = fw::parse_graph_text(text("{ when: 3 }"), p.graph());
    CHECK(!bad.errors.empty());
}

// The keys are read; their meaning is fw check's
TEST_CASE(groups_devices_and_actuators) {
    using namespace std::chrono_literals;
    Project p;
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  b:
    blocks:
      enc: { device: Encoder, period: 5ms, actuate: true }
      m: { algorithm: Wheels, watchdog: { cmd: 0, other: 100ms } }
groups:
  arm_loop: { period: 2ms, blocks: [enc, m], jitter_warn: 25%, rt_priority: 80, cpu: 3 }
  slow: { period: 1s, blocks: [enc], jitter_warn: 5 }
)",
                                        p.graph());
    CHECK(r.errors.empty());
    if (!r.graph) return;
    const auto& g = r.graph->spec;
    CHECK(g.blocks[0].kind == "device" && g.blocks[0].period == fw::Duration(5ms) && g.blocks[0].actuate == true);
    CHECK(g.blocks[1].kind == "algorithm" && !g.blocks[1].actuate);
    CHECK(g.blocks[1].watchdog.at("cmd") == fw::Duration::zero() &&
          g.blocks[1].watchdog.at("other") == fw::Duration(100ms));
    CHECK(g.groups.size() == 2 && g.groups[0].name == "arm_loop" && g.groups[0].period == fw::Duration(2ms));
    CHECK(g.groups[0].blocks == (std::vector<std::string>{"enc", "m"}) && g.groups[0].rt_priority == 80 &&
          g.groups[0].cpu == 3);
    CHECK(g.groups[0].jitter_warn > 0.2499 && g.groups[0].jitter_warn < 0.2501);
    CHECK(g.groups[1].jitter_warn > 0.0499 && g.groups[1].jitter_warn < 0.0501);
    const auto bad = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  b:
    blocks:
      enc: { device: Encoder }
groups:
  a: { blocks: [], jitter_warn: 0% }
  c: { period: 2ms, blocks: enc, rt_priority: 100 }
)",
                                          p.graph());
    CHECK(has(bad.errors, "group 'a' jitter_warn is a part of the period, more than 0% and at most 100%"));
    CHECK(has(bad.errors, "group 'a' needs a period"));
    CHECK(has(bad.errors, "group 'a' needs blocks"));
    CHECK(has(bad.errors, "group 'c' blocks is a list of block names"));
    CHECK(has(bad.errors, "group 'c' rt_priority"));
}

TEST_CASE(op_of_a_compare_block) {
    Project p;
    const auto r = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes:\n  b:\n    blocks:\n      c: { algorithm: fw/Compare, op: lt }\n"
        "edges: []\n",
        p.graph());
    CHECK(r.errors.empty());
    CHECK(r.graph && r.graph->spec.blocks[0].op == "lt");
    const auto bad = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes:\n  b:\n    blocks:\n      c: { algorithm: fw/Compare, op: [lt] }\n"
        "edges: []\n",
        p.graph());
    CHECK(!bad.errors.empty());
}

TEST_CASE(required_keys_and_version) {
    Project p;
    auto r = fw::parse_graph_text("edges: []\n", p.graph());
    CHECK(has(r.errors, "version is required (version: 1)"));
    CHECK(has(r.errors, "ros_distro is required"));
    CHECK(has(r.errors, "boxes is required"));
    r = fw::parse_graph_text("version: 2\nros_distro: humble\nboxes: { a: { blocks: {} } }\n", p.graph());
    CHECK(has(r.errors, ":1:10: version 2 is not supported; this fw reads version 1"));
    r = fw::parse_graph_text("version: 1\nversion: 1\nros_distro: humble\nboxes: { a: {} }\n", p.graph());
    CHECK(has(r.errors, ":2:1: 'version' appears twice in the graph"));
    r = fw::parse_graph_text("version: 1\nros_distro: humble\nboxes: {}\n", p.graph());
    CHECK(has(r.errors, "declares at least one box"));
    r = fw::parse_graph_text("version: 1\nros_distro: [humble\n", p.graph());
    CHECK(!r.graph && r.errors.size() == 1 && r.errors[0].rfind(p.graph() + ":", 0) == 0);
    // Outside a project
    const auto outside = (fs::temp_directory_path() / "fw_no_project" / "g.graph.yaml").string();
    r = fw::parse_graph_text("version: 1\nros_distro: humble\nboxes: { a: {} }\n", outside);
    CHECK(has(r.errors, "no package.xml in this folder or above"));
}

TEST_CASE(tap_record_and_checkpoint_keys) {
    Project p;
    auto r = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes: { a: { tap_record: 'out://taps/{box}.mcap' } }\n", p.graph());
    CHECK(!r.errors.empty());
    r = fw::parse_graph_text("version: 1\nros_distro: humble\nboxes: { a: { tap_record: maybe } }\n", p.graph());
    CHECK(!r.errors.empty());
    r = fw::parse_graph_text(
        "version: 1\nros_distro: humble\nboxes: { a: { tap_record: true } }\n"
        "taps:\n  - { trace: nav, record: true, checkpoint: 1s }\n",
        p.graph());
    CHECK(r.graph && r.graph->spec.taps.size() == 1 && r.graph->spec.taps[0].checkpoint == std::chrono::seconds(1) &&
          r.graph->spec.boxes.at("a").tap_record);
    if (r.graph) CHECK(r.graph->spec.file_sha256 == r.graph->sha256 && !r.graph->spec.file_text.empty());
}

TEST_CASE(resource_policy) {
    Project p;
    auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  a:
    resources:
      grid: { type: test/VGrid, policy: versioned, max_retained_tiles: 5000 }
      atlas: { type: test/Atlas }
)",
                                  p.graph());
    CHECK(r.graph && r.errors.empty());
    if (r.graph) {
        const auto& res = r.graph->spec.boxes.at("a").resources;
        CHECK(res.at("grid").versioned && res.at("grid").max_retained_tiles == std::uint64_t{5000});
        CHECK(!res.at("atlas").versioned && !res.at("atlas").max_retained_tiles);
    }
    r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  a:
    resources:
      grid: { type: test/VGrid, max_retained_tiles: 10 }
      map: { type: test/VGrid, policy: newest }
      v: { type: test/VGrid, policy: versioned, max_retained_tiles: 0 }
)",
                             p.graph());
    CHECK(has(r.errors, ":6:53: box 'a' resource 'grid': max_retained_tiles applies to policy: versioned"));
    CHECK(has(r.errors, "box 'a' resource 'map' policy is one of writer_pref, versioned, not 'newest'"));
    CHECK(has(r.errors, "box 'a' resource 'v' max_retained_tiles must be at least 1"));
}

TEST_CASE(kind_key_and_queue_policy_at_load) {
    Project p;
    const auto r = fw::parse_graph_text(R"(version: 1
ros_distro: humble
boxes:
  a:
    blocks:
      src: { algorithm: source }
      r:   { algorithm: relay, queue: { x: 1 } }
      r2:  { algorithm: relay, queue: { x: { depth: 3, policy: drop_oldest } } }
      s:   { driver: sink }
edges:
  - src.out -> r.x
  - r.y -> r2.x
  - r2.y -> s.x
)",
                                        p.graph());
    CHECK(r.graph);
    if (!r.graph) return;
    fw::LoadReport report;
    const auto m = fw::internal::resolve(r.graph->spec, report);
    CHECK(has(report.errors, "block 'src': 'source' is a driver; write 'driver: source'"));
    CHECK(has(report.errors, "block 's': 'sink' is an algorithm; write 'algorithm: sink'"));
    // The kind errors aside, the queue override keeps the declared policy unless it names one
    auto g = r.graph->spec;
    g.block("src").kind.clear();
    g.block("s").kind.clear();
    fw::LoadReport ok;
    const auto m2 = fw::internal::resolve(g, ok);
    CHECK(ok.ok());
    if (!ok.ok()) return;
    const auto r_i = 1u, r2_i = 2u;
    CHECK(m2.queue[r_i][0].depth == 1 && m2.queue[r_i][0].policy == fw::QueuePolicy::drop_newest);
    CHECK(m2.queue[r2_i][0].depth == 3 && m2.queue[r2_i][0].policy == fw::QueuePolicy::drop_oldest);
}

TEST_CASE(sha256_known_answers) {
    using fw::internal::sha256_hex;
    CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(sha256_hex(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE(launch_file_text) {
    Project p;
    const std::string text = "version: 1\nros_distro: humble\nboxes:\n  slam: { stop_timeout: 60s }\n  io: {}\n";
    const auto r = fw::parse_graph_text(text, p.graph("live.graph.yaml"));
    CHECK(r.graph);
    if (!r.graph) return;
    CHECK(r.graph->sha256 == fw::internal::sha256_hex(text));
    const auto launch = fw::launch_file(*r.graph, (p.root / "graphs" / "live.launch.py").string());
    auto has_text = [&](const std::string& part) {
        if (launch.find(part) != std::string::npos) return true;
        std::printf("  missing: %s\n%s\n", part.c_str(), launch.c_str());
        return false;
    };
    CHECK(has_text("GRAPH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'live.graph.yaml')"));
    CHECK(has_text("GRAPH_SHA256 = '" + r.graph->sha256 + "'"));
    CHECK(has_text("_box('io', '10.0', session),\n        _box('slam', '65.0', session),"));  // stop_timeout + 5 s
    // Sessions & RO/RW runtime_dir split: PROJECT_ROOT relative to the launch file, RUNS under runtime_dir
    CHECK(has_text("PROJECT_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))"));
    CHECK(has_text("RUNS = os.path.join(_default_runtime_dir(), 'out', 'runs')"));
    CHECK(has_text("'--runtime-dir', LaunchConfiguration('runtime_dir')") &&
          has_text("DeclareLaunchArgument('runtime_dir', default_value=''"));
    CHECK(has_text("GRAPH_NAME = 'live'") && has_text("os.mkdir(os.path.join(RUNS, name))") &&
          has_text("additional_env={'FW_SESSION': session}") && has_text("atexit.register(_remove_if_empty") &&
          has_text("recording to") && has_text("see it with: fw rec show"));
    CHECK(has_text("JOB = False") && has_text("FW_LAUNCH_STATUS"));  // exit codes recorded in both modes
    CHECK(has_text("FindExecutable(name='fw_container')"));
    CHECK(launch.find(p.root.string()) == std::string::npos);  // no absolute path
    // Elsewhere: the graph path is relative to the launch file
    const auto other = fw::launch_file(*r.graph, (p.root / "launch" / "x.launch.py").string());
    CHECK(other.find("'../graphs/live.graph.yaml'") != std::string::npos);
    // mode: job: a failing box shuts the launch down
    const auto jr = fw::parse_graph_text("version: 1\nros_distro: humble\nmode: job\nboxes:\n  a: {}\n",
                                         p.graph("job.graph.yaml"));
    CHECK(jr.graph);
    if (jr.graph) {
        const auto job = fw::launch_file(*jr.graph, (p.root / "graphs" / "job.launch.py").string());
        CHECK(job.find("JOB = True") != std::string::npos &&
              job.find("RegisterEventHandler(OnProcessExit(target_action=b, on_exit=_exited))") != std::string::npos &&
              job.find("Shutdown(reason=") != std::string::npos);
    }
    // The profile: a launch argument for every box, its default the one fw launch was given
    CHECK(has_text("PROFILE = 'dev'") && has_text("'--profile', LaunchConfiguration('profile')") &&
          has_text("DeclareLaunchArgument('profile', default_value=PROFILE, choices=['dev', 'prod']"));
    const auto prod = fw::launch_file(*r.graph, (p.root / "graphs" / "live.launch.py").string(), fw::Profile::prod);
    CHECK(prod.find("PROFILE = 'prod'") != std::string::npos);
}

TEST_CASE(edge_link) {
    Project p;
    const std::string head = "version: 1\nros_distro: humble\nboxes:\n  a: {}\n  b: {}\nedges:\n";
    {
        const auto r = fw::parse_graph_text(
            head +
                "  - { from: x.y, to: z.w, link: shm }\n  - { from: x.y, to: z.v, link: ros }\n"
                "  - { from: x.y, to: z.u }\n  - x.y -> z.t\n",
            p.graph("link.graph.yaml"));
        CHECK(r.graph);
        if (r.graph) {
            const auto& e = r.graph->spec.edges;
            CHECK(e.size() == 4 && e[0].link == fw::Link::shm && e[1].link == fw::Link::ros && !e[2].link &&
                  !e[3].link);
            CHECK(r.graph->spec.profile == fw::Profile::dev);  // not the graph file's: fw_container --profile
        }
    }
    {
        const auto r = fw::parse_graph_text(head + "  - { from: x.y, to: z.w, link: fast }\n",
                                            p.graph("bad.graph.yaml"));
        CHECK(!r.graph && !r.errors.empty() && r.errors[0].find("link") != std::string::npos);
    }
    {
        const auto r = fw::parse_graph_text(head + "  - { from: config://x.yaml, to: z.params, link: shm }\n",
                                            p.graph("uri.graph.yaml"));
        CHECK(!r.graph && !r.errors.empty() && r.errors[0].find("not to a URI") != std::string::npos);
    }
}

int main() { return fwtest::run_all(); }
