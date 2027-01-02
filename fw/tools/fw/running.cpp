// What runs on this machine: fw ps, fw stop, fw stats, fw tap, fw crashes. fw_agent knows the boxes that run and passes
// on their statistics; these commands ask it, as the editor does, and never start it: with no agent nothing runs.
#include <chrono>
#include <iomanip>
#include <thread>

#include "cli.hpp"

namespace fw_cli {
namespace {

using Clock = std::chrono::steady_clock;

struct Running {
    Json boxes = Json::array();    // fw_agent's: {box, pid, graph, sha256, session, launch_pid, tappable}
    Json crashes = Json::array();  // {box, pid, graph, time}, oldest first
};

// Reads what the agent sends until the answer to a request: lines with an op are news, not an answer
std::optional<Json> answer_of(fw::AgentConnection& c, std::string& error, int timeout_ms = 15000) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (std::string line; Clock::now() < deadline;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (!c.receive(line, static_cast<int>(std::max<long>(left, 1)))) break;
        std::string why;
        auto m = parse_json(line, &why);
        if (!m) {
            error = "fw_agent's answer is not JSON: " + why;
            return std::nullopt;
        }
        if (!has(*m, "op")) return m;
    }
    error = "fw_agent did not answer";
    return std::nullopt;
}

// Subscribes, which also lists the boxes. No agent: nothing runs, and c stays empty
std::optional<Running> subscribe(std::unique_ptr<fw::AgentConnection>& c, std::string& error) {
    std::string absent;
    c = fw::AgentConnection::open(absent, false);
    if (!c) return Running{};
    if (!c->send("{\"op\":\"subscribe\"}")) {
        error = "fw_agent did not answer";
        return std::nullopt;
    }
    const auto r = answer_of(*c, error);
    if (!r) return std::nullopt;
    return Running{member(*r, "boxes"), member(*r, "crashes")};
}

std::optional<Running> running(std::string& error) {
    std::unique_ptr<fw::AgentConnection> c;
    return subscribe(c, error);
}

std::string canonical(const std::string& path) {
    std::error_code ec;
    const auto p = fs::weakly_canonical(path, ec);
    return ec ? path : p.string();
}

std::vector<std::string> graphs_of(const Json& boxes) {
    std::set<std::string> graphs;
    for (const auto& b : boxes) graphs.insert(need_str(b, "graph"));
    return {graphs.begin(), graphs.end()};
}

std::vector<Json> boxes_of(const Json& boxes, const std::string& graph) {
    std::vector<Json> out;
    for (const auto& b : boxes)
        if (need_str(b, "graph") == graph) out.push_back(b);
    std::sort(out.begin(), out.end(),
              [](const Json& a, const Json& b) { return need_str(a, "box") < need_str(b, "box"); });
    return out;
}

// The graph a command is about: the one named, or the only one that runs. Empty, and said on stderr, when there is none
std::string which_graph(const char* command, const std::string& named, const Json& boxes) {
    const auto graphs = graphs_of(boxes);
    if (!named.empty()) {
        const std::string path = canonical(named);
        if (std::find(graphs.begin(), graphs.end(), path) != graphs.end()) return path;
        std::fprintf(stderr, "fw %s: %s does not run\n", command, named.c_str());
    } else if (graphs.size() == 1) {
        return graphs[0];
    } else {
        std::fprintf(stderr, "fw %s: %s\n", command,
                     graphs.empty() ? "no graph runs" : "several graphs run; name one:");
    }
    for (const auto& g : graphs) std::fprintf(stderr, "  %s\n", g.c_str());
    return {};
}

// ---- processes ----

std::vector<std::string> command_line(long pid) {
    std::vector<std::string> out;
#ifdef __linux__
    std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    for (std::string a; std::getline(f, a, '\0');) out.push_back(a);
#else
    if (FILE* p = ::popen(("ps -o command= -p " + std::to_string(pid)).c_str(), "r")) {
        std::string text;
        for (int ch; (ch = std::fgetc(p)) != EOF;) text += static_cast<char>(ch);
        ::pclose(p);
        std::istringstream words(text);
        for (std::string a; words >> a;) out.push_back(a);
    }
#endif
    return out;
}

// Only a fw launch gets the signal: a box can outlive the one that started it, and the number can be someone else's now
bool is_fw_launch(long pid) {
    const auto args = command_line(pid);
    for (std::size_t i = 0; i + 1 < args.size(); ++i)
        if (fs::path(args[i]).filename() == "fw" && args[i + 1] == "launch") return true;
    return false;
}

// ---- statistics ----

// The boxes' statistics, n samples of each, a second apart; fewer when a box does not send them in time
std::map<long, std::vector<Json>> samples(fw::AgentConnection& c, const std::vector<Json>& boxes, std::size_t n,
                                          std::string& error) {
    std::map<long, std::vector<Json>> got;
    std::map<long, std::vector<Clock::time_point>> at;
    for (const auto& b : boxes) got[need_num<long>(b, "pid")];
    const auto deadline = Clock::now() + std::chrono::seconds(4 + 2 * n);
    auto short_of = [&] {
        return std::any_of(got.begin(), got.end(), [&](const auto& g) { return g.second.size() < n; });
    };
    for (std::string line; short_of() && Clock::now() < deadline;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (!c.receive(line, static_cast<int>(std::max<long>(left, 1)))) break;
        const auto m = parse_json(line);
        if (!m) continue;
        const std::string op = str_or(*m, "op");
        if (op == "box_down") got.erase(need_num<long>(*m, "pid"));
        if (op != "stats") continue;
        const auto it = got.find(need_num<long>(*m, "pid"));
        if (it == got.end() || it->second.size() >= n) continue;
        Json s = *m;
        const auto now = Clock::now();
        auto& times = at[it->first];
        s["after_s"] = times.empty() ? 0.0 : std::chrono::duration<double>(now - times.front()).count();
        times.push_back(now);
        it->second.push_back(std::move(s));
    }
    if (short_of()) error = "a box sent no statistics in time";
    return got;
}

std::uint64_t count(const Json& row, const char* key) { return num_or<std::uint64_t>(row, key); }

struct Row {
    std::string what, note;
    std::uint64_t total = 0;
    std::optional<double> rate;
};

// The rows of one list of the statistics, each with its rate since the sample before
std::vector<Row> rows(const Json& now, const Json* before, double seconds, const char* list, const char* counter,
                      const std::function<std::string(const Json&)>& name,
                      const std::function<std::string(const Json&)>& note) {
    std::vector<Row> out;
    for (const auto& r : list_of(now, list)) {
        Row row{name(r), note(r), count(r, counter), std::nullopt};
        if (before && seconds > 0)
            for (const auto& b : list_of(*before, list))
                if (name(b) == row.what && count(b, counter) <= row.total)
                    row.rate = static_cast<double>(row.total - count(b, counter)) / seconds;
        out.push_back(std::move(row));
    }
    return out;
}

std::string port_of(const Json& r) { return need_str(r, "block") + "." + need_str(r, "port"); }

std::string counted(const Json& r, std::initializer_list<std::pair<const char*, const char*>> keys) {
    std::string out;
    for (const auto& [key, says] : keys)
        if (const auto n = count(r, key))
            out += (out.empty() ? "" : ", ") + std::string(says) + " " + std::to_string(n);
    return out;
}

void print_rows(const char* title, const std::vector<Row>& all) {
    if (all.empty()) return;
    std::size_t width = 0;
    for (const auto& r : all) width = std::max(width, r.what.size());
    std::printf("  %s\n", title);
    for (const auto& r : all) {
        char rate[32] = "-";
        if (r.rate) std::snprintf(rate, sizeof rate, "%.1f", *r.rate);
        std::printf("    %-*s %9s /s %12llu%s%s\n", static_cast<int>(width), r.what.c_str(), rate,
                    static_cast<unsigned long long>(r.total), r.note.empty() ? "" : "   ", r.note.c_str());
    }
}

void print_box(const Json& box, const std::vector<Json>& got) {
    const long pid = need_num<long>(box, "pid");
    if (got.empty()) {
        std::printf("box %s (pid %ld): no statistics\n", need_str(box, "box").c_str(), pid);
        return;
    }
    const Json& last = got.back();
    const Json& now = member(last, "stats");
    const Json* before = got.size() > 1 ? &member(got.front(), "stats") : nullptr;
    const double s = num_or<double>(last, "after_s");
    std::printf("box %s (pid %ld): %s, health %s\n", need_str(box, "box").c_str(), pid, need_str(last, "state").c_str(),
                str_or(now, "box_health").c_str());
    for (const auto& h : list_of(now, "health"))
        if (need_str(h, "health") != "ok")
            std::printf("  %s: %s: %s\n", need_str(h, "block").c_str(), need_str(h, "health").c_str(),
                        need_str(h, "message").c_str());
    const auto none = [](const Json&) { return std::string(); };
    print_rows("inputs (received)", rows(now, before, s, "ports", "received", port_of, [](const Json& r) {
                   return counted(r, {{"dropped", "dropped"}, {"discarded", "discarded"}, {"expired", "expired"}});
               }));
    print_rows("outputs (sent)", rows(now, before, s, "outputs", "sent", port_of, none));
    const auto topic = [](const Json& r) { return need_str(r, "topic"); };
    const auto lost = [](const Json& r) {
        return counted(
            r, {{"lost", "lost"}, {"failed", "failed"}, {"dropped", "dropped"}, {"not_active", "box not active"}});
    };
    print_rows("to other boxes", rows(now, before, s, "remote_out", "sent", topic, lost));
    print_rows("from other boxes", rows(now, before, s, "remote_in", "received", topic, lost));
    print_rows("from ROS", rows(now, before, s, "ros_in", "received", topic, [](const Json& r) {
                   return counted(r, {{"zero_stamp", "stamp 0"},
                                      {"dropped", "dropped"},
                                      {"not_active", "box not active"},
                                      {"qos_incompatible", "QoS does not fit"}});
               }));
    print_rows("to ROS", rows(now, before, s, "ros_out", "sent", topic, [](const Json& r) {
                   return counted(r, {{"failed", "failed"}, {"qos_incompatible", "QoS does not fit"}});
               }));
    print_rows(
        "calls", rows(now, before, s, "calls", "sent", port_of, [](const Json& r) {
            return counted(
                r, {{"failed", "failed"}, {"timeouts", "timed out"}, {"unavailable", "no server"}, {"busy", "busy"}});
        }));
}

// ---- taps ----

// What the statistics say of the tap of an item that can be tapped; null: it was never on
const Json* tap_state(const Json& stats, const std::string& kind, const std::string& name) {
    for (const auto& t : list_of(stats, "taps")) {
        const std::string block = need_str(t, "block"), port = need_str(t, "port");
        const bool tree = starts_with(port, "_key/") || port == "_trace" || port == "_tree_info" ||
                          port == "_checkpoint";
        if (kind == "output"  ? !tree && !port.empty() && block + "." + port == name
            : kind == "trace" ? port == "_trace" && block == name
            : kind == "key"   ? starts_with(port, "_key/") && block + "/" + port.substr(5) == name
                              : port.empty() && block == name)
            return &t;
    }
    return nullptr;
}

bool on_off(const std::string& v, std::optional<bool>& out) {
    if (v != "on" && v != "off") return false;
    out = v == "on";
    return true;
}

}  // namespace

int ps(int argc, char** argv) {
    bool json = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else return bad_argument("ps", a);
    }
    std::string error;
    const auto r = running(error);
    if (!r) {
        std::fprintf(stderr, "fw ps: %s\n", error.c_str());
        return 1;
    }
    if (json) {
        std::printf("%s\n", Json{{"boxes", r->boxes}}.dump().c_str());
        return 0;
    }
    if (r->boxes.empty()) std::printf("no graph runs\n");
    for (const auto& g : graphs_of(r->boxes)) {
        std::printf("%s\n", g.c_str());
        for (const auto& b : boxes_of(r->boxes, g)) {
            const auto& launch = member(b, "launch_pid");
            std::printf("  %-20s pid %-8ld %s\n", need_str(b, "box").c_str(), need_num<long>(b, "pid"),
                        launch.is_null() ? "not started by fw launch" : ("fw launch " + launch.dump()).c_str());
        }
    }
    return 0;
}

int stop(int argc, char** argv) {
    std::string named;
    bool wait = true;
    double timeout = 60;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--no-wait") wait = false;
        else if (a == "--timeout" && i + 1 < argc) {
            if (!fw::detail::parse_param(argv[++i], timeout) || !(timeout > 0))
                return bad_usage("stop", std::string("--timeout ") + argv[i] + ": it takes seconds");
        } else if (named.empty() && !a.empty() && a[0] != '-') named = a;
        else return bad_argument("stop", a);
    }
    std::string error;
    auto r = running(error);
    if (!r) {
        std::fprintf(stderr, "fw stop: %s\n", error.c_str());
        return 1;
    }
    const std::string graph = which_graph("stop", named, r->boxes);
    if (graph.empty()) return 1;
    std::set<long> launches;
    for (const auto& b : boxes_of(r->boxes, graph)) {
        const auto& launch = member(b, "launch_pid");
        if (!launch.is_number_integer()) {
            std::fprintf(stderr,
                         "fw stop: box '%s' (pid %ld) was not started by fw launch: stop it where it was started, "
                         "nothing was stopped\n",
                         need_str(b, "box").c_str(), need_num<long>(b, "pid"));
            return 1;
        }
        launches.insert(launch.get<long>());
    }
    for (const long pid : launches)
        if (!is_fw_launch(pid)) {
            std::fprintf(stderr,
                         "fw stop: process %ld that started this graph is not fw launch any more; stop its boxes "
                         "yourself, nothing was stopped\n",
                         pid);
            return 1;
        }
    for (const long pid : launches)
        if (::kill(static_cast<pid_t>(pid), SIGINT) != 0 && errno != ESRCH) {
            std::fprintf(stderr, "fw stop: could not stop fw launch %ld: %s\n", pid, std::strerror(errno));
            return 1;
        }
    if (!wait) {
        std::printf("stopping %s\n", graph.c_str());
        return 0;
    }
    // fw launch ends after its boxes did, each within its stop_timeout
    const auto deadline = Clock::now() +
                          std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(timeout));
    const auto alive = [&] { return std::any_of(launches.begin(), launches.end(), is_fw_launch); };
    while (alive()) {
        if (Clock::now() > deadline) {
            std::fprintf(stderr, "fw stop: %s was asked to stop and still runs after %g s\n", graph.c_str(), timeout);
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::printf("stopped %s\n", graph.c_str());
    return 0;
}

int stats(int argc, char** argv) {
    std::string named, box;
    bool json = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--box" && i + 1 < argc) box = argv[++i];
        else if (named.empty() && !a.empty() && a[0] != '-') named = a;
        else return bad_argument("stats", a);
    }
    std::string error;
    std::unique_ptr<fw::AgentConnection> c;
    const auto r = subscribe(c, error);
    if (!r) {
        std::fprintf(stderr, "fw stats: %s\n", error.c_str());
        return 1;
    }
    const std::string graph = which_graph("stats", named, r->boxes);
    if (graph.empty()) return 1;
    auto boxes = boxes_of(r->boxes, graph);
    if (!box.empty()) {
        std::string there;
        for (const auto& b : boxes) there += (there.empty() ? "" : ", ") + need_str(b, "box");
        boxes.erase(
            std::remove_if(boxes.begin(), boxes.end(), [&](const Json& b) { return need_str(b, "box") != box; }),
            boxes.end());
        if (boxes.empty()) {
            std::fprintf(stderr, "fw stats: no box '%s' runs; there is: %s\n", box.c_str(), there.c_str());
            return 1;
        }
    }
    const auto got = samples(*c, boxes, 2, error);  // two: a rate is what came between them
    if (json) {
        Json out{{"graph", graph}, {"boxes", Json::array()}};
        for (const auto& b : boxes) {
            const auto it = got.find(need_num<long>(b, "pid"));
            if (it == got.end() || it->second.empty()) continue;
            const auto& g = it->second;
            out["boxes"].push_back({{"box", need_str(b, "box")},
                                    {"pid", it->first},
                                    {"state", need_str(g.back(), "state")},
                                    {"seconds", num_or<double>(g.back(), "after_s")},
                                    {"before", g.size() > 1 ? member(g.front(), "stats") : Json()},
                                    {"stats", member(g.back(), "stats")}});
        }
        std::printf("%s\n", out.dump().c_str());
    } else {
        std::printf("%s\n", graph.c_str());
        for (const auto& b : boxes) {
            const auto it = got.find(need_num<long>(b, "pid"));
            print_box(b, it == got.end() ? std::vector<Json>() : it->second);
        }
    }
    if (error.empty()) return 0;
    std::fprintf(stderr, "fw stats: %s\n", error.c_str());
    return 1;
}

int tap(int argc, char** argv) {
    std::string named, kind, name;
    std::optional<bool> record, publish;
    std::optional<fw::Duration> period;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        const bool value = i + 1 < argc;
        if ((a == "--output" || a == "--trace" || a == "--key" || a == "--resource") && value) {
            if (!kind.empty()) return bad_usage("tap", "one of --output, --trace, --key and --resource at a time");
            kind = a.substr(2);
            name = argv[++i];
        } else if (a == "--record" && value) {
            if (!on_off(argv[++i], record)) return bad_usage("tap", "--record is on or off");
        } else if (a == "--publish" && value) {
            if (!on_off(argv[++i], publish)) return bad_usage("tap", "--publish is on or off");
        } else if (a == "--period" && value) {
            period = fw::parse_duration(argv[++i]);
            if (!period || *period <= fw::Duration::zero())
                return bad_usage("tap", std::string("--period ") + argv[i] + ": it takes a time such as 500ms or 5s");
        } else if (named.empty() && !a.empty() && a[0] != '-') named = a;
        else return bad_argument("tap", a);
    }
    const bool change = record || publish;
    if (change && kind.empty()) return bad_usage("tap", "say what to tap: --output, --trace, --key or --resource");
    if (!change && !kind.empty()) return bad_usage("tap", "say what to change: --record on|off, --publish on|off");
    if (period && kind != "resource") return bad_usage("tap", "--period goes with --resource");
    std::string error;
    std::unique_ptr<fw::AgentConnection> c;
    const auto r = subscribe(c, error);
    if (!r) {
        std::fprintf(stderr, "fw tap: %s\n", error.c_str());
        return 1;
    }
    const std::string graph = which_graph("tap", named, r->boxes);
    if (graph.empty()) return 1;
    const auto boxes = boxes_of(r->boxes, graph);
    if (!change) {
        const auto got = samples(*c, boxes, 1, error);
        std::printf("%s\n", graph.c_str());
        for (const auto& b : boxes) {
            const auto it = got.find(need_num<long>(b, "pid"));
            std::printf("box %s\n", need_str(b, "box").c_str());
            if (member(b, "tappable").empty()) std::printf("  nothing to tap\n");
            for (const auto& t : list_of(b, "tappable")) {
                const std::string k = need_str(t, "kind"), n = need_str(t, "name");
                const Json* now = it == got.end() || it->second.empty()
                                      ? nullptr
                                      : tap_state(member(it->second.back(), "stats"), k, n);
                std::string state;
                if (now && need_bool(*now, "record")) state = "record";
                if (now && need_bool(*now, "publish")) state += std::string(state.empty() ? "" : ", ") + "publish";
                std::printf("  --%-9s %-32s %-32s %s\n", k.c_str(), n.c_str(), need_str(t, "type").c_str(),
                            state.empty() ? "-" : state.c_str());
            }
        }
        if (error.empty()) return 0;
        std::fprintf(stderr, "fw tap: %s\n", error.c_str());
        return 1;
    }
    // The box that has it. An item has one name in all boxes of a graph
    const Json* holder = nullptr;
    for (const auto& b : boxes)
        for (const auto& t : list_of(b, "tappable"))
            if (need_str(t, "kind") == kind && need_str(t, "name") == name) holder = &b;
    if (!holder) {
        std::fprintf(stderr,
                     "fw tap: nothing called '%s' can be tapped as %s %s (its type must have a .msg or a VIEW); fw tap "
                     "%s lists what can\n",
                     name.c_str(), kind == "output" ? "an" : "a", kind.c_str(), graph.c_str());
        return 1;
    }
    // The agent sets both switches: the one not named stays as the box has it
    const auto got = samples(*c, {*holder}, 1, error);
    const long pid = need_num<long>(*holder, "pid");
    const auto it = got.find(pid);
    if (it == got.end() || it->second.empty()) {
        std::fprintf(stderr, "fw tap: %s\n", error.empty() ? "the box stopped" : error.c_str());
        return 1;
    }
    const Json* now = tap_state(member(it->second.back(), "stats"), kind, name);
    const bool rec = record.value_or(now && need_bool(*now, "record"));
    const bool pub = publish.value_or(now && need_bool(*now, "publish"));
    Json request{{"op", "tap"}, {"pid", pid}, {kind, name}, {"record", rec}, {"publish", pub}};
    if (period) request["period_s"] = std::chrono::duration<double>(*period).count();
    std::optional<Json> answer;
    if (c->send(request.dump())) answer = answer_of(*c, error);
    if (!answer || !need_bool(*answer, "ok")) {
        std::fprintf(stderr, "fw tap: %s\n", answer ? need_str(*answer, "error").c_str() : error.c_str());
        return 1;
    }
    std::printf("%s %s: record %s, publish %s (until the graph stops; taps: in the graph file keeps it)\n",
                kind.c_str(), name.c_str(), rec ? "on" : "off", pub ? "on" : "off");
    return 0;
}

int crashes(int argc, char** argv) {
    std::string named;
    bool json = false, clear = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--clear") clear = true;
        else if (named.empty() && !a.empty() && a[0] != '-') named = a;
        else return bad_argument("crashes", a);
    }
    if (clear && named.empty()) return bad_usage("crashes", "name the graph whose records --clear takes out");
    const std::string graph = named.empty() ? "" : canonical(named);
    std::string error;
    // The records are in a file that only the agent reads and writes: this starts it when it is not there
    if (clear) {
        const auto r = agent_request(Json{{"op", "clear_crashes"}, {"graph", graph}}.dump(), error);
        if (!r || !need_bool(*r, "ok")) {
            std::fprintf(stderr, "fw crashes: %s\n", r ? str_or(*r, "error").c_str() : error.c_str());
            return 1;
        }
        std::printf("cleared the crash records of %s\n", graph.c_str());
        return 0;
    }
    const auto r = agent_request("{\"op\":\"subscribe\"}", error);
    if (!r) {
        std::fprintf(stderr, "fw crashes: %s\n", error.c_str());
        return 1;
    }
    Json mine = Json::array();
    for (const auto& x : list_of(*r, "crashes"))
        if (graph.empty() || need_str(x, "graph") == graph) mine.push_back(x);
    if (json) {
        std::printf("%s\n", Json{{"crashes", mine}}.dump().c_str());
        return 0;
    }
    if (mine.empty()) std::printf("no crash is recorded\n");
    for (const auto& x : mine) {
        const std::time_t t = need_num<long>(x, "time");
        std::tm local{};
        ::localtime_r(&t, &local);
        std::ostringstream when;
        when << std::put_time(&local, "%F %T");
        std::printf("%s  box %s (pid %ld)  %s\n", when.str().c_str(), need_str(x, "box").c_str(),
                    need_num<long>(x, "pid"), need_str(x, "graph").c_str());
    }
    return 0;
}

// ---- fw build ----

namespace {
// Where colcon builds the project: the nearest folder above it that colcon built before, else the project itself,
// which is a workspace of one package
fs::path workspace_of(const fs::path& root) {
    std::error_code ec;
    for (fs::path d = root;; d = d.parent_path()) {
        if (fs::exists(d / "install" / "setup.bash", ec)) return d;
        if (d == d.root_path() || d.empty()) return root;
    }
}
}  // namespace

int build(int argc, char** argv) {
    std::string root, workspace;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--workspace" && i + 1 < argc) workspace = argv[++i];
        else return bad_argument("build", a);
    }
    root = root.empty() ? project_root_from(fs::current_path()) : fs::absolute(root).lexically_normal().string();
    const std::string pkg = root.empty() ? "" : package_name(root);
    if (pkg.empty()) {
        std::fprintf(stderr, "fw build: no package.xml with a <name> in %s; run it in the project or give --root\n",
                     root.empty() ? "this folder or above" : root.c_str());
        return 1;
    }
    const fs::path in = workspace.empty() ? workspace_of(root) : fs::absolute(workspace).lexically_normal();
    std::error_code ec;
    fs::current_path(in, ec);
    if (ec) {
        std::fprintf(stderr, "fw build: %s: %s\n", in.c_str(), ec.message().c_str());
        return 1;
    }
    std::printf("$ cd %s && colcon build --packages-select %s\n", in.c_str(), pkg.c_str());
    std::fflush(stdout);
    // In place of this process: a signal to stop the build is colcon's, and so is the exit code
    ::execlp("colcon", "colcon", "build", "--packages-select", pkg.c_str(), static_cast<char*>(nullptr));
    std::fprintf(stderr, "fw build: %s\n",
                 errno == ENOENT ? "colcon is not on the PATH: source ROS's setup script" : std::strerror(errno));
    return 127;
}
}  // namespace fw_cli
