#include "fw/graph_file.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include <yaml-cpp/yaml.h>

#include "sha256.hpp"

namespace fw {
namespace {

namespace fs = std::filesystem;

std::size_t edit_distance(const std::string& a, const std::string& b) {
    std::vector<std::size_t> row(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) row[j] = j;
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diag = row[0];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diag + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diag = up;
        }
    }
    return row[b.size()];
}

class Parser {
public:
    explicit Parser(std::string path) : path_(std::move(path)) {}

    GraphFileResult run(const std::string& text) {
        GraphFile gf;
        gf.path = path_;
        gf.sha256 = internal::sha256_hex(text);
        YAML::Node root;
        try {
            root = YAML::Load(text);
        } catch (const YAML::ParserException& e) {
            error_at(e.mark, e.msg);
            return finish(std::move(gf));
        }
        if (!root.IsMap()) {
            error(root, "the graph file is a YAML mapping (version, ros_distro, boxes, edges, taps)");
            return finish(std::move(gf));
        }
        gf.project_root = root_ = find_project_root();
        if (gf.project_root.empty())
            result_.errors.push_back(path_ + ": no package.xml in this folder or above; a graph file lives in a "
                                     "project's graphs/ folder (§5 project structure)");

        bool has_version = false, has_distro = false, has_boxes = false;
        for (const auto& [k, v] : entries(root, "the graph",
                                          {"version", "ros_distro", "use_sim_time", "mode", "cores", "boxes", "edges",
                                           "taps", "resources"})) {
            if (k == "version") {
                has_version = true;
                if (auto n = integer(v, "version")) {
                    gf.version = static_cast<int>(*n);
                    if (*n != 1) error(v, "version " + std::to_string(*n) + " is not supported; this fw reads version 1");
                }
            } else if (k == "ros_distro") {
                has_distro = true;
                if (auto s = scalar(v, "ros_distro")) gf.ros_distro = *s;
            } else if (k == "use_sim_time") {
                if (auto b = boolean(v, "use_sim_time")) gf.use_sim_time = gf.spec.use_sim_time = *b;
            } else if (k == "mode") {
                if (auto s = choice(v, "mode", {"service", "job"})) {
                    gf.mode = *s;
                    gf.spec.mode = *s == "job" ? Mode::job : Mode::service;
                }
            } else if (k == "cores") {
                if (auto n = integer(v, "cores", 1)) gf.spec.cores = static_cast<std::size_t>(*n);
            } else if (k == "boxes") {
                has_boxes = true;
                boxes(v, gf.spec);
            } else if (k == "edges") {
                edges(v, gf.spec);
            } else if (k == "taps") {
                taps(v, gf.spec);
            } else if (k == "resources") {
                error(v, "resources arrive with the filesystem layer (M4)");
            }
        }
        if (!has_version) error(root, "version is required (version: 1)");
        if (!has_distro) error(root, "ros_distro is required (e.g. ros_distro: humble)");
        if (!has_boxes) error(root, "boxes is required: every block belongs to a declared box");

        // tap_dir is relative to the project root
        if (!gf.project_root.empty())
            for (auto& [name, box] : gf.spec.boxes)
                if (!box.tap_dir.empty() && fs::path(box.tap_dir).is_relative())
                    box.tap_dir = (fs::path(gf.project_root) / box.tap_dir).lexically_normal().string();
        return finish(std::move(gf));
    }

private:
    std::string path_;
    GraphFileResult result_;
    std::set<std::string> block_names_;
    std::string root_;  // the project root, for data URIs

    GraphFileResult finish(GraphFile gf) {
        if (result_.errors.empty()) result_.graph = std::move(gf);
        return std::move(result_);
    }

    std::string where(const YAML::Mark& m) const {
        if (m.line < 0) return path_;
        return path_ + ":" + std::to_string(m.line + 1) + ":" + std::to_string(m.column + 1);
    }
    void error_at(const YAML::Mark& m, const std::string& msg) { result_.errors.push_back(where(m) + ": " + msg); }
    void error(const YAML::Node& n, const std::string& msg) { error_at(n.Mark(), msg); }
    void warning(const YAML::Node& n, const std::string& msg) { result_.warnings.push_back(where(n.Mark()) + ": " + msg); }

    std::string find_project_root() const {
        std::error_code ec;
        fs::path dir = fs::absolute(fs::path(path_), ec).parent_path();
        for (; !dir.empty(); dir = dir.parent_path()) {
            if (fs::exists(dir / "package.xml", ec)) return dir.lexically_normal().string();
            if (dir == dir.root_path()) break;
        }
        return {};
    }

    // The entries of a mapping, in file order; unknown and repeated keys are reported and skipped
    std::vector<std::pair<std::string, YAML::Node>> entries(const YAML::Node& map, const std::string& what,
                                                            const std::vector<std::string>& known) {
        std::vector<std::pair<std::string, YAML::Node>> r;
        if (!map.IsMap()) {
            error(map, what + " is a mapping");
            return r;
        }
        std::set<std::string> seen;
        for (const auto& kv : map) {
            const std::string k = kv.first.Scalar();
            if (std::find(known.begin(), known.end(), k) == known.end()) {
                std::string hint;
                std::size_t best = 3;
                for (const auto& c : known)
                    if (auto d = edit_distance(k, c); d < best) {
                        best = d;
                        hint = c;
                    }
                error(kv.first, "unknown key '" + k + "' in " + what + (hint.empty() ? "" : " (did you mean '" + hint + "'?)"));
                continue;
            }
            if (!seen.insert(k).second) {
                error(kv.first, "'" + k + "' appears twice in " + what);
                continue;
            }
            r.emplace_back(k, kv.second);
        }
        return r;
    }

    std::optional<std::string> scalar(const YAML::Node& n, const std::string& what) {
        if (!n.IsScalar()) {
            error(n, what + " is a single value");
            return std::nullopt;
        }
        return n.Scalar();
    }
    std::optional<long long> integer(const YAML::Node& n, const std::string& what, std::optional<long long> min = {},
                                     std::optional<long long> max = {}) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        long long v = 0;
        std::size_t used = 0;
        try {
            v = std::stoll(*s, &used);
        } catch (const std::exception&) {
            used = 0;
        }
        if (used == 0 || used != s->size()) {
            error(n, what + " is an integer, not '" + *s + "'");
            return std::nullopt;
        }
        if ((min && v < *min) || (max && v > *max)) {
            error(n, what + " must be " + (min && max ? std::to_string(*min) + " .. " + std::to_string(*max)
                                           : min ? "at least " + std::to_string(*min) : "at most " + std::to_string(*max)));
            return std::nullopt;
        }
        return v;
    }
    std::optional<bool> boolean(const YAML::Node& n, const std::string& what) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        if (*s == "true") return true;
        if (*s == "false") return false;
        error(n, what + " is true or false, not '" + *s + "'");
        return std::nullopt;
    }
    std::optional<std::string> choice(const YAML::Node& n, const std::string& what, const std::vector<std::string>& options) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        if (std::find(options.begin(), options.end(), *s) != options.end()) return s;
        std::string list;
        for (const auto& o : options) list += (list.empty() ? "" : ", ") + o;
        error(n, what + " is one of " + list + ", not '" + *s + "'");
        return std::nullopt;
    }
    std::optional<Duration> duration(const YAML::Node& n, const std::string& what) {
        auto s = scalar(n, what);
        if (!s) return std::nullopt;
        if (auto d = parse_duration(*s)) return d;
        error(n, what + " is a duration with a unit (ns, us, ms, s, m, h), e.g. 500ms, not '" + *s + "'");
        return std::nullopt;
    }

    // ---- boxes ----
    void boxes(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsMap() || n.size() == 0) {
            error(n, "boxes maps box names to their settings, and declares at least one box");
            return;
        }
        for (const auto& [name, v] : entries(n, "boxes", all_keys(n))) {
            BoxSpec& box = g.box(name);
            const std::string what = "box '" + name + "'";
            for (const auto& [k, x] : entries(v, what,
                                              {"blocks", "workers", "priority", "stop_timeout", "eos_timeout", "stats_window",
                                               "detection_min_samples", "tap_dir", "tap_queue", "on_crash",
                                               "restart_backoff", "max_restarts", "restart_window", "resources"})) {
                const std::string kw = what + " " + k;
                if (k == "blocks") blocks(x, name, g);
                else if (k == "workers") { if (auto i = integer(x, kw, 1)) box.workers = static_cast<std::size_t>(*i); }
                else if (k == "priority") priority(x, what, box.priority);
                else if (k == "stop_timeout") { if (auto d = duration(x, kw)) box.stop_timeout = *d; }
                else if (k == "eos_timeout") { if (auto d = duration(x, kw)) box.eos_timeout = *d; }
                else if (k == "stats_window") { if (auto d = duration(x, kw)) box.stats_window = *d; }
                else if (k == "detection_min_samples") { if (auto i = integer(x, kw, 1)) box.detection_min_samples = static_cast<std::size_t>(*i); }
                else if (k == "tap_dir") { if (auto s = scalar(x, kw)) box.tap_dir = *s; }
                else if (k == "tap_queue") { if (auto i = integer(x, kw, 1)) box.tap_queue = static_cast<std::size_t>(*i); }
                else if (k == "on_crash") {
                    if (auto s = choice(x, kw, {"report", "restart"}); s && *s == "restart")
                        warning(x, what + ": on_crash: restart is carried out by fw_agent (M4); until then a crashed box is not restarted");
                }
                else if (k == "restart_backoff" || k == "restart_window") duration(x, kw);
                else if (k == "max_restarts") integer(x, kw, 0);
                else if (k == "resources") error(x, "resources arrive with the filesystem layer (M4)");
            }
        }
    }

    static std::vector<std::string> all_keys(const YAML::Node& map) {
        std::vector<std::string> r;
        if (map.IsMap())
            for (const auto& kv : map) r.push_back(kv.first.Scalar());
        return r;
    }

    void priority(const YAML::Node& n, const std::string& what, BoxPriority& p) {
        const std::string pw = what + " priority";
        for (const auto& [k, x] : entries(n, pw, {"nice", "realtime", "cpus", "lock_memory"})) {
            if (k == "nice") { if (auto i = integer(x, pw + " nice", -20, 19)) p.nice = static_cast<int>(*i); }
            else if (k == "realtime") { if (auto i = integer(x, pw + " realtime", 1, 99)) p.realtime = static_cast<int>(*i); }
            else if (k == "lock_memory") { if (auto b = boolean(x, pw + " lock_memory")) p.lock_memory = *b; }
            else if (k == "cpus") {
                if (!x.IsSequence()) {
                    error(x, pw + " cpus is a list of CPU numbers, e.g. [2, 3]");
                    continue;
                }
                for (const auto& c : x)
                    if (auto i = integer(c, pw + " cpus", 0)) p.cpus.push_back(static_cast<int>(*i));
            }
        }
        if (p.nice && p.realtime) error(n, pw + " sets both nice and realtime; choose one");
    }

    // ---- blocks ----
    void blocks(const YAML::Node& n, const std::string& box, GraphSpec& g) {
        for (const auto& [name, v] : entries(n, "box '" + box + "' blocks", all_keys(n))) {
            const std::string what = "block '" + name + "'";
            if (!block_names_.insert(name).second) {
                error(v, what + " is declared twice; block names are unique in the whole graph");
                continue;
            }
            GraphSpec::Block b;
            b.name = name;
            b.box = box;
            const auto items = entries(v, what, {"algorithm", "driver", "ros", "transport", "threads", "queue",
                                                 "max_wait", "topics", "service", "params", "file", "on_error",
                                                 "restart_backoff", "max_restarts", "restart_window", "input_timeout"});
            int kinds = 0;
            for (const auto& [k, x] : items) {
                if (k == "algorithm" || k == "driver" || k == "ros" || k == "transport") {
                    ++kinds;
                    if (k == "transport") {
                        error(x, "transport blocks arrive with M7");
                        continue;
                    }
                    if (auto s = scalar(x, what + " " + k)) {
                        b.kind = k;
                        b.type = *s;
                    }
                } else if (k == "threads") {
                    if (auto i = integer(x, what + " threads", 1)) b.threads = static_cast<std::size_t>(*i);
                } else if (k == "queue") {
                    queue(x, what, b);
                } else if (k == "max_wait") {
                    for (const auto& [port, w] : entries(x, what + " max_wait", all_keys(x))) {
                        if (w.IsScalar() && w.Scalar() == "unbounded") {
                            b.max_wait[port] = MaxWait{true, {}};
                        } else if (auto d = duration(w, what + " max_wait '" + port + "'")) {
                            b.max_wait[port] = MaxWait{false, *d};
                        }
                    }
                } else if (k == "params" || k == "file") {
                    continue;  // driver bindings: below, once the kind is known
                } else if (k == "on_error") {
                    if (auto o = choice(x, what + " on_error", {"report", "restart", "stop_box"}))
                        b.on_error = *o == "report" ? OnError::report : *o == "restart" ? OnError::restart : OnError::stop_box;
                } else if (k == "restart_backoff") {
                    if (auto d = duration(x, what + " restart_backoff")) b.restart_backoff = *d;
                } else if (k == "restart_window") {
                    if (auto d = duration(x, what + " restart_window")) b.restart_window = *d;
                } else if (k == "max_restarts") {
                    if (auto i = integer(x, what + " max_restarts", 1)) b.max_restarts = static_cast<std::size_t>(*i);
                } else if (k == "input_timeout") {
                    for (const auto& [port, t] : entries(x, what + " input_timeout", all_keys(x)))
                        if (auto d = duration(t, what + " input_timeout '" + port + "'")) b.input_timeout[port] = *d;
                }
            }
            if (kinds != 1) {
                error(v, what + " names its kind once: algorithm: <type>, driver: <type> or ros: <type>");
                continue;
            }
            for (const auto& [k, x] : items) {
                if (k == "file" || k == "params") {  // an mcap driver's data and play settings (§4.7)
                    if (b.kind != "driver") {
                        error(x, what + ": " + k + (k == "params" ? " arrive with the filesystem layer (M4)"
                                                                    : " is the data of an mcap driver (driver: <type>)"));
                        continue;
                    }
                    if (k == "params") {
                        if (auto u = scalar(x, what + " params")) b.params = uri_path(x, *u, "cfg://", "config");
                    } else if (x.IsSequence()) {
                        for (const auto& f : x)
                            if (auto u = scalar(f, what + " file")) b.files.push_back(uri_path(f, *u, "bags://", "bags"));
                    } else if (auto u = scalar(x, what + " file")) {
                        b.files.push_back(uri_path(x, *u, "bags://", "bags"));
                    }
                    continue;
                }
                if (k != "topics" && k != "service") continue;
                if (k == "topics" && b.kind == "driver") {  // an mcap driver: port -> topic (§4.7)
                    for (const auto& [port, t] : entries(x, what + " topics", all_keys(x)))
                        if (auto s2 = scalar(t, what + " topics '" + port + "'")) b.ros[port].topic = *s2;
                    continue;
                }
                if (b.kind != "ros") {
                    error(x, what + ": " + k + " binds the ports of ROS boundary blocks (ros: <type>)");
                    continue;
                }
                if (k == "topics") topics(x, what, b);
                else service(x, what, b);
            }
            g.blocks.push_back(std::move(b));
        }
    }

    void queue(const YAML::Node& n, const std::string& what, GraphSpec::Block& b) {
        for (const auto& [port, q] : entries(n, what + " queue", all_keys(n))) {
            const std::string qw = what + " queue '" + port + "'";
            QueueOverride o;
            if (q.IsScalar()) {
                auto d = integer(q, qw, 1);
                if (!d) continue;
                o.depth = static_cast<std::size_t>(*d);
            } else {
                bool has_depth = false;
                for (const auto& [k, x] : entries(q, qw, {"depth", "policy"})) {
                    if (k == "depth") {
                        if (auto d = integer(x, qw + " depth", 1)) {
                            o.depth = static_cast<std::size_t>(*d);
                            has_depth = true;
                        }
                    } else if (auto p = choice(x, qw + " policy", {"drop_oldest", "drop_newest"})) {
                        o.policy = *p == "drop_oldest" ? QueuePolicy::drop_oldest : QueuePolicy::drop_newest;
                    }
                }
                if (!has_depth) {
                    error(q, qw + " needs a depth");
                    continue;
                }
            }
            b.queue[port] = o;
        }
    }

    void topics(const YAML::Node& n, const std::string& what, GraphSpec::Block& b) {
        for (const auto& [port, t] : entries(n, what + " topics", all_keys(n))) {
            const std::string tw = what + " topics '" + port + "'";
            RosPort rp;
            if (t.IsScalar()) {
                rp.topic = t.Scalar();
            } else {
                for (const auto& [k, x] : entries(t, tw, {"topic", "stamp", "qos", "static"})) {
                    if (k == "topic") {
                        if (auto s = scalar(x, tw + " topic")) rp.topic = *s;
                    } else if (k == "static") {
                        if (auto s = boolean(x, tw + " static")) rp.static_ = *s;
                    } else if (k == "stamp") {
                        static const std::vector<std::pair<std::string, RosStamp>> stamps = {
                            {"header", RosStamp::header},     {"header_or_receive", RosStamp::header_or_receive},
                            {"receive", RosStamp::receive},   {"envelope", RosStamp::envelope},
                            {"message", RosStamp::message}};
                        std::vector<std::string> names;
                        for (const auto& s : stamps) names.push_back(s.first);
                        if (auto s = choice(x, tw + " stamp", names))
                            for (const auto& [sn, sv] : stamps)
                                if (sn == *s) rp.stamp = sv;
                    } else {
                        for (const auto& [qk, qx] : entries(x, tw + " qos", {"reliability", "depth", "durability"})) {
                            if (qk == "reliability") {
                                if (auto s = choice(qx, tw + " qos reliability", {"reliable", "best_effort"}))
                                    rp.qos.reliability = *s == "reliable" ? Reliability::reliable : Reliability::best_effort;
                            } else if (qk == "depth") {
                                if (auto d = integer(qx, tw + " qos depth", 1)) rp.qos.depth = static_cast<std::size_t>(*d);
                            } else if (auto s = choice(qx, tw + " qos durability", {"volatile", "transient_local"})) {
                                rp.qos.durability = *s == "volatile" ? Durability::volatile_ : Durability::transient_local;
                            }
                        }
                    }
                }
            }
            b.ros[port] = rp;
        }
    }

    void service(const YAML::Node& n, const std::string& what, GraphSpec::Block& b) {
        const std::string sw = what + " service";
        bool has_name = false;
        for (const auto& [k, x] : entries(n, sw, {"name", "timeout", "max_inflight"})) {
            if (k == "name") {
                if (auto s = scalar(x, sw + " name")) {
                    b.service.name = *s;
                    has_name = true;
                }
            } else if (k == "timeout") {
                if (auto d = duration(x, sw + " timeout")) b.service.timeout = *d;
            } else if (auto i = integer(x, sw + " max_inflight", 1)) {
                b.service.max_inflight = static_cast<std::size_t>(*i);
            }
        }
        if (!has_name && n.IsMap()) error(n, sw + " needs a name");
    }

    // A data URI as a path under the project root (§5 project structure): prefix:// -> <root>/<folder>/
    std::string uri_path(const YAML::Node& at, const std::string& uri, const std::string& prefix, const std::string& folder) {
        if (uri.rfind(prefix, 0) != 0) {
            error(at, "'" + uri + "' is not a " + prefix + " URI (other data URIs arrive with the filesystem layer, M4)");
            return {};
        }
        const std::string rel = uri.substr(prefix.size());
        if (rel.empty() || rel.find("..") != std::string::npos || rel.front() == '/') {
            error(at, "'" + uri + "' must name a file inside the project's " + folder + "/ folder");
            return {};
        }
        if (root_.empty()) return {};  // reported: no project root
        return (fs::path(root_) / folder / rel).lexically_normal().string();
    }

    // ---- edges ----
    bool port_ref(const YAML::Node& at, const std::string& ref, const std::string& what) {
        if (ref.find("://") != std::string::npos) {
            error(at, what + ": connections from data sources (" + ref + ") arrive with the filesystem layer (M4)");
            return false;
        }
        const auto dot = ref.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 == ref.size() || ref.find('.', dot + 1) != std::string::npos) {
            error(at, what + ": '" + ref + "' is not block.port");
            return false;
        }
        return true;
    }

    static std::string trim(std::string s) {
        const auto b = s.find_first_not_of(" \t");
        if (b == std::string::npos) return {};
        const auto e = s.find_last_not_of(" \t");
        return s.substr(b, e - b + 1);
    }

    void edges(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsSequence()) {
            error(n, "edges is a list: '- a.out -> b.in', '- a.out -> [b.in, c.in]' or '- { from, to, qos }'");
            return;
        }
        for (const auto& e : n) {
            std::string from;
            std::vector<std::string> to;
            std::optional<QosOverride> qos;
            if (e.IsScalar()) {
                const std::string s = e.Scalar();
                const auto arrow = s.find("->");
                if (arrow == std::string::npos) {
                    error(e, "edge '" + s + "' is written 'a.out -> b.in'");
                    continue;
                }
                from = trim(s.substr(0, arrow));
                std::string rhs = trim(s.substr(arrow + 2));
                if (!rhs.empty() && rhs.front() == '[') {
                    if (rhs.back() != ']') {
                        error(e, "edge '" + s + "': a list of targets is written [b.in, c.in]");
                        continue;
                    }
                    std::stringstream ss(rhs.substr(1, rhs.size() - 2));
                    for (std::string item; std::getline(ss, item, ',');) to.push_back(trim(item));
                } else {
                    to.push_back(rhs);
                }
            } else {
                bool has_from = false, has_to = false;
                for (const auto& [k, x] : entries(e, "an edge", {"from", "to", "qos"})) {
                    if (k == "from") {
                        if (auto s = scalar(x, "edge from")) {
                            from = *s;
                            has_from = true;
                        }
                    } else if (k == "to") {
                        has_to = true;
                        if (x.IsSequence()) {
                            for (const auto& t : x)
                                if (auto s = scalar(t, "edge to")) to.push_back(*s);
                        } else if (auto s = scalar(x, "edge to")) {
                            to.push_back(*s);
                        }
                    } else {
                        QosOverride q;
                        for (const auto& [qk, qx] : entries(x, "edge qos", {"reliability", "depth"})) {
                            if (qk == "reliability") {
                                if (auto s = choice(qx, "edge qos reliability", {"reliable", "best_effort"}))
                                    q.reliability = *s == "reliable" ? Reliability::reliable : Reliability::best_effort;
                            } else if (auto d = integer(qx, "edge qos depth", 1)) {
                                q.depth = static_cast<std::size_t>(*d);
                            }
                        }
                        qos = q;
                    }
                }
                if (!has_from || !has_to) {
                    error(e, "an edge needs from and to");
                    continue;
                }
            }
            if (!port_ref(e, from, "edge")) continue;
            for (const auto& t : to)
                if (port_ref(e, t, "edge")) g.connect(from, t, qos);
        }
    }

    void taps(const YAML::Node& n, GraphSpec& g) {
        if (!n.IsSequence()) {
            error(n, "taps is a list of { output, record, publish }");
            return;
        }
        for (const auto& t : n) {
            TapSpec ts;
            bool has_output = false;
            for (const auto& [k, x] : entries(t, "a tap", {"output", "record", "publish"})) {
                if (k == "output") {
                    if (auto s = scalar(x, "tap output"); s && port_ref(x, *s, "tap output")) {
                        ts.output = *s;
                        has_output = true;
                    }
                } else if (k == "record") {
                    if (auto b = boolean(x, "tap record")) ts.record = *b;
                } else if (auto b = boolean(x, "tap publish")) {
                    ts.publish = *b;
                }
            }
            if (!has_output) {
                if (t.IsMap()) error(t, "a tap needs an output (block.port)");
                continue;
            }
            g.taps.push_back(ts);
        }
    }
};

}  // namespace

std::optional<Duration> parse_duration(const std::string& text) {
    std::size_t i = 0;
    while (i < text.size() && (std::isdigit(static_cast<unsigned char>(text[i])) || text[i] == '.')) ++i;
    if (i == 0 || i == text.size()) return std::nullopt;
    double v = 0;
    try {
        std::size_t used = 0;
        v = std::stod(text.substr(0, i), &used);
        if (used != i) return std::nullopt;
    } catch (const std::exception&) {
        return std::nullopt;
    }
    const std::string unit = text.substr(i);
    double scale = 0;
    if (unit == "ns") scale = 1;
    else if (unit == "us") scale = 1e3;
    else if (unit == "ms") scale = 1e6;
    else if (unit == "s") scale = 1e9;
    else if (unit == "m") scale = 60e9;
    else if (unit == "h") scale = 3600e9;
    else return std::nullopt;
    return Duration(static_cast<std::int64_t>(std::llround(v * scale)));
}

GraphFileResult parse_graph_text(const std::string& text, const std::string& path) { return Parser(path).run(text); }

GraphFileResult parse_graph_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        GraphFileResult r;
        r.errors.push_back(path + ": cannot read the graph file");
        return r;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return parse_graph_text(ss.str(), path);
}

}  // namespace fw
