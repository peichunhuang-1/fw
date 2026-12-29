// fw sim world.
#ifdef FW_WITH_ROS_WRITERS
#include <rclcpp/rclcpp.hpp>

#include "fw/ros/fs_writers.hpp"
#include "fw/ros/sim_world.hpp"
#endif

#include "cli.hpp"

namespace fw_cli {
#ifdef FW_WITH_ROS_WRITERS
// ---- fw sim world (sim-protocol.md): the world as a box would find it, without starting one ----
static int sim_world(int argc, char** argv) {
    std::string graph, instance;
    bool json = false;
    int timeout_s = 10;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--instance" && i + 1 < argc) instance = argv[++i];
        else if (a == "--timeout" && i + 1 < argc) {
            std::int64_t s = 0;
            if (!fw::detail::parse_param(argv[++i], s) || s < 0 || s > 3600)
                return bad_usage("sim world", std::string("--timeout ") + argv[i] + ": it takes seconds, to 3600");
            timeout_s = static_cast<int>(s);
        } else if (!a.empty() && a[0] != '-' && graph.empty()) graph = a;
        else return bad_argument("sim world", a);
    }
    std::optional<fw::GraphFile> gf;
    if (!graph.empty()) {
        auto parsed = fw::parse_graph_file(graph);
        if (!parsed.graph) {
            print_all("error: ", parsed.errors);
            return 1;
        }
        gf = std::move(parsed.graph);
        if (!gf->spec.sim) {
            std::fprintf(stderr, "fw sim world: %s has no sim target (sim:, or a block bound to the world)\n",
                         graph.c_str());
            return 1;
        }
        if (!instance.empty() && gf->spec.sim_robot()) gf->spec.sim_robot()->instance = instance;
    }
    rclcpp::init(0, nullptr, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
    const auto p = fw::ros::probe_world(gf ? &gf->spec : nullptr, std::chrono::seconds(timeout_s));
    rclcpp::shutdown();
    const char* domain = std::getenv("ROS_DOMAIN_ID");
    const char* rmw = std::getenv("RMW_IMPLEMENTATION");
    const std::string where = std::string("ROS_DOMAIN_ID ") + (domain && *domain ? domain : "0 (not set)") + ", RMW " +
                              (rmw && *rmw ? rmw : "the default");
    const bool topics_ok = std::all_of(p.topics.begin(), p.topics.end(), [](const auto& t) { return t.peers > 0; });
    // A lockstep world waits for its boxes' done before it steps: a still /clock is how it is, not a pause
    const Json w = parse_json(p.world).value_or(Json());  // what the world says of itself; null when it is not JSON
    const bool lockstep = str_or(w, "mode") == "lockstep";
    const bool ok = !p.world.empty() && (p.clocks > 0 || lockstep) && p.problem.empty() && topics_ok;
    if (json) {
        std::string topics;
        for (const auto& t : p.topics)
            topics += (topics.empty() ? "" : ",") + ("{\"resource\":" + fw::json_string(t.resource)) +
                      ",\"topic\":" + fw::json_string(t.topic) + ",\"actuator\":" + (t.actuator ? "true" : "false") +
                      ",\"peers\":" + std::to_string(t.peers) + "}";
        char rates[96];
        std::snprintf(rates, sizeof rates, "\"rate\":%.1f,\"rtf\":%.3f", p.clock_rate, p.rtf);
        std::printf(
            "{\"fw_sim_world\":1,\"where\":%s,\"world\":%s,\"problem\":%s,\"instance\":%s,\"clock\":{\"count\":%zu,%s},"
            "\"topics\":[%s],\"ok\":%s}\n",
            fw::json_string(where).c_str(), w.dump().c_str(),
            fw::json_string(p.problem).c_str(), fw::json_string(p.instance).c_str(), p.clocks, rates, topics.c_str(),
            ok ? "true" : "false");
        return ok ? 0 : 1;
    }
    if (p.world.empty()) {
        std::printf(
            "no simulated world within %d s (nothing on /fw_sim/world, %s): the world is not open, or it uses "
            "another ROS_DOMAIN_ID or RMW\n",
            timeout_s, where.c_str());
        return 1;
    }
    // A string as it is, a number or true/false as its text, anything else '?'
    auto str = [](const Json& j, const char* key) {
        const Json& n = member(j, key);
        return n.is_string() ? n.get<std::string>() : n.is_primitive() && !n.is_null() ? n.dump() : std::string("?");
    };
    std::printf("world '%s': proto %s, %s, ROS %s, epoch %s (%s)\n", str(w, "name").c_str(), str(w, "proto").c_str(),
                str(w, "mode").c_str(), str(w, "ros_distro").c_str(), str(w, "epoch").c_str(), where.c_str());
    for (const auto& i : list_of(w, "instances")) {
        std::string res;
        for (const char* group : {"sensors", "actuators", "truth"}) {
            const std::string pre = std::strcmp(group, "truth") == 0 ? "truth/" : "";
            const Json& g = member(i, group);
            if (g.is_object())
                for (auto r = g.begin(); r != g.end(); ++r) res += (res.empty() ? "" : ", ") + pre + r.key();
            else
                for (const auto& r : list_of(i, group))
                    if (r.is_string()) res += (res.empty() ? "" : ", ") + pre + r.get<std::string>();
        }
        std::printf("  %s (%s): %s\n", str(i, "ns").c_str(), str(i, "robot").c_str(),
                    res.empty() ? "nothing built yet" : res.c_str());
    }
    if (p.clocks == 0 && lockstep) std::printf("/clock: still: in lockstep the world steps when its boxes are done\n");
    else if (p.clocks == 0) std::printf("/clock: nothing in 2 s: the world is paused, or does not publish it\n");
    else std::printf("/clock: %.0f per second, %.2f x real time\n", p.clock_rate, p.rtf);
    if (gf) {
        if (!p.problem.empty()) std::printf("%s cannot run in it: %s\n", graph.c_str(), p.problem.c_str());
        else std::printf("%s can run in it, driving %s\n", graph.c_str(), p.instance.c_str());
        for (const auto& t : p.topics)
            std::printf("  %-20s %-28s %s\n", t.resource.c_str(), t.topic.c_str(),
                        t.peers > 0 ? (t.actuator ? "the world subscribes" : "the world publishes")
                                    : (t.actuator ? "NOT subscribed by the world" : "NOT published by the world"));
    }
    return ok ? 0 : 1;
}
#endif

int sim(int argc, char** argv) {
    if (argc < 1 || std::strcmp(argv[0], "world") != 0) return bad_usage("sim", "its subcommand is world");
#ifdef FW_WITH_ROS_WRITERS
    return sim_world(argc - 1, argv + 1);
#else
    std::fprintf(stderr, "fw sim world: this fw was built without ROS 2\n");
    return 1;
#endif
}
}  // namespace fw_cli
