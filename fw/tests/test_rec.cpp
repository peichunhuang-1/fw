// fw rec and fw bt trace: fixture recordings written as the recorder writes them

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <mcap/writer.hpp>

#include "check.hpp"
#include "fw/bt_msgs.hpp"
#include "fw/descriptor.hpp"
#include "../src/rec.hpp"
#include "../src/sha256.hpp"

namespace fs = std::filesystem;
using fw::bt::Status;

namespace {

// One recording: the fw_run metadata and attachments first, then messages (as TapRecorder writes them)
struct Fixture {
    mcap::McapWriter w;
    std::map<std::string, mcap::ChannelId> chans;
    std::uint32_t seq = 0;
    explicit Fixture(const std::string& path, const std::map<std::string, std::string>& run = {},
                     const std::vector<std::pair<std::string, std::string>>& attachments = {}) {
        mcap::McapWriterOptions o("ros2");
        o.chunkSize = 256;
        CHECK(w.open(path, o).ok());
        if (!run.empty()) {
            mcap::Metadata m;
            m.name = "fw_run";
            for (const auto& [k, v] : run) m.metadata[k] = v;
            CHECK(w.write(m).ok());
        }
        for (const auto& [n, d] : attachments) {
            mcap::Attachment a;
            a.name = n;
            a.mediaType = "application/yaml";
            a.data = reinterpret_cast<const std::byte*>(d.data());
            a.dataSize = d.size();
            CHECK(w.write(a).ok());
        }
    }
    void put(const std::string& port, std::int64_t stamp, const std::vector<std::uint8_t>& data) {
        const std::string topic = "/fw/tap/box/nav/" + port;
        auto c = chans.find(topic);
        if (c == chans.end()) {
            mcap::Schema s("fw_msgs/msg/X", "ros2msg", "");
            w.addSchema(s);
            mcap::Channel ch(topic, "cdr", s.id, {{"fw_box", "box"}, {"fw_block", "nav"}, {"fw_port", port}});
            w.addChannel(ch);
            c = chans.emplace(topic, ch.id).first;
        }
        mcap::Message m;
        m.channelId = c->second;
        m.sequence = ++seq;
        m.logTime = m.publishTime = static_cast<mcap::Timestamp>(stamp);
        m.data = reinterpret_cast<const std::byte*>(data.data());
        m.dataSize = data.size();
        CHECK(w.write(m).ok());
    }
    void info() {
        fw::BtTreeInfo i;
        i.block = "nav";
        i.tree = "trees/t.tree.yaml";
        i.path = {"main", "main/a", "main/b"};
        i.kind = {"Sequence", "a", "b"};
        i.parent = {-1, 0, 0};
        put("_tree_info", 0, fw::to_cdr(*fw::detail::bt_tree_info_codec(), &i));
    }
    void trace(std::uint64_t seq_, std::int64_t stamp, std::vector<std::pair<std::uint32_t, Status>> changes,
               std::vector<std::uint32_t> ticked) {
        fw::BtTrace t;
        t.tick_seq = seq_;
        t.stamp = fw::Time{stamp};
        for (const auto& [n, s] : changes) {
            t.node.push_back(n);
            t.status.push_back(s);
        }
        t.ticked = std::move(ticked);
        put("_trace", stamp, fw::to_cdr(*fw::detail::bt_trace_codec(), &t));
    }
    void checkpoint(fw::BtCheckpoint::Reason r, std::uint64_t seq_, std::int64_t stamp, std::vector<Status> status,
                    std::vector<Status> result, std::vector<std::uint64_t> last, std::uint64_t root_since) {
        fw::BtCheckpoint c;
        c.reason = r;
        c.tick_seq = seq_;
        c.stamp = fw::Time{stamp};
        c.status = std::move(status);
        c.result = std::move(result);
        c.last_tick = std::move(last);
        c.root_since = root_since;
        put("_checkpoint", stamp, fw::to_cdr(*fw::detail::bt_checkpoint_codec(), &c));
    }
    void close() { w.close(); }
};

constexpr std::int64_t kS = 1000000000;
using R = fw::BtCheckpoint::Reason;
const auto I = Status::IDLE, RUN = Status::RUNNING, OK = Status::SUCCESS, NO = Status::FAILURE, SK = Status::SKIPPED;

fs::path scratch() {
    static const fs::path p = fs::temp_directory_path() / ("fw_test_rec_" + std::to_string(::getpid()));
    return p;
}

// What a function prints on stdout
std::string captured(const std::function<int()>& f, int* code = nullptr) {
    std::fflush(stdout);
    const fs::path out = scratch() / "stdout.txt";
    const int saved = ::dup(1);
    const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ::dup2(fd, 1);
    ::close(fd);
    const int c = f();
    std::fflush(stdout);
    ::dup2(saved, 1);
    ::close(saved);
    if (code) *code = c;
    std::ifstream in(out);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int rec(const std::string& root, std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    return fw::rec::rec_command(static_cast<int>(argv.size()), argv.data(), root);
}

bool has(const std::string& text, const std::string& part) {
    if (text.find(part) != std::string::npos) return true;
    std::printf("    missing '%s' in:\n%s\n", part.c_str(), text.c_str());
    return false;
}

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

}  // namespace

// The executor's rules on a ticked node's result, a missing trace, and checkpoints compared on the way
TEST_CASE(rebuilds_from_checkpoints_and_traces) {
    fs::create_directories(scratch());
    const std::string path = (scratch() / "rules.mcap").string();
    {
        Fixture f(path);
        f.info();
        f.checkpoint(R::activate, 0, 50 * kS, {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
        f.trace(1, 100 * kS, {{0, RUN}, {1, OK}, {2, RUN}}, {0, 1, 2});
        // 2 completes, then the root, then the reset: the last non-IDLE status set is what each returned
        f.trace(2, 101 * kS, {{2, OK}, {0, OK}, {0, I}, {1, I}, {2, I}}, {0, 2});
        // All skipped: the root set itself RUNNING before ticking its child, and is reset when the round is over
        f.trace(3, 102 * kS, {{0, RUN}, {1, SK}, {0, SK}, {0, I}}, {0, 1});
        f.checkpoint(R::period, 3, 102 * kS, {I, I, I}, {SK, SK, OK}, {3, 3, 2}, 0);
        // A RUNNING node ticked again, with no change: RUNNING
        f.trace(4, 103 * kS, {{0, RUN}, {1, RUN}}, {0, 1});
        f.trace(5, 104 * kS, {}, {0, 1});
        f.checkpoint(R::period, 5, 104 * kS, {RUN, RUN, I}, {RUN, RUN, OK}, {5, 5, 2}, 4);
        // Tick 6 is lost: 7 is not applied until the next checkpoint
        f.trace(7, 106 * kS, {{1, NO}}, {0, 1});
        f.trace(8, 107 * kS, {}, {0});
        f.checkpoint(R::resync, 8, 107 * kS, {RUN, NO, I}, {RUN, NO, OK}, {8, 7, 2}, 4);
        f.trace(9, 108 * kS, {{0, NO}, {0, I}, {1, I}}, {0});
        // A checkpoint that does not agree is counted
        f.checkpoint(R::period, 9, 108 * kS, {I, I, I}, {OK, NO, OK}, {9, 7, 2}, 0);
        f.close();
    }
    std::string err;
    auto at = [&](std::optional<double> s) {
        auto v = fw::rec::trace_at(path, "", s, &err);
        CHECK(v.size() == 1);
        return v.empty() ? fw::rec::TreeState{} : v[0];
    };
    auto s = at(2.0);  // after tick 3, the origin being tick 1
    CHECK(s.known && s.tick_seq == 3 && s.checked == 1 && s.mismatched == 0);
    CHECK((s.result == std::vector<Status>{SK, SK, OK}) && (s.last_tick == std::vector<std::uint64_t>{3, 3, 2}));
    CHECK(s.path.size() == 3 && s.kind[0] == "Sequence" && s.tree == "trees/t.tree.yaml" && s.box == "box");
    CHECK((s.ticked == std::vector<bool>{true, true, false}) && s.segment == 1 && s.segments == 1);
    s = at(0.0);
    CHECK(s.tick_seq == 1 && s.root_since == 1 && (s.status == std::vector<Status>{RUN, OK, RUN}));
    s = at(4.0);
    CHECK(s.known && s.tick_seq == 5 && s.root_since == 4 && s.checked == 2 && s.mismatched == 0);
    s = at(6.5);  // in the gap
    CHECK(!s.known && s.gap_after == 5 && s.tick_seq == 7);
    s = at(std::nullopt);
    CHECK(s.known && s.tick_seq == 9 && s.checked == 3 && s.mismatched == 1 && s.root_since == 0);
    {
        // A SKIPPED entry: what the node returned, its status unchanged (a decorator RUNNING before its child)
        const std::string p2 = (scratch() / "skipped.mcap").string();
        {
            Fixture f(p2);
            f.info();
            f.checkpoint(R::activate, 0, 50 * kS, {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
            f.trace(1, 100 * kS, {{0, RUN}, {1, RUN}, {1, SK}, {2, OK}, {0, OK}, {0, I}, {1, I}, {2, I}}, {0, 1, 2});
            f.checkpoint(R::period, 1, 100 * kS, {I, I, I}, {OK, SK, OK}, {1, 1, 1}, 0);
            f.trace(2, 101 * kS, {{1, RUN}, {1, SK}}, {0, 1});
            f.close();
        }
        auto v = fw::rec::trace_at(p2, "", 0.0, &err);
        CHECK(v.size() == 1 && v[0].checked == 1 && v[0].mismatched == 0);
        CHECK(v.size() == 1 && (v[0].result == std::vector<Status>{OK, SK, OK}));
        v = fw::rec::trace_at(p2, "", std::nullopt, &err);
        CHECK(v.size() == 1 && (v[0].status == std::vector<Status>{I, RUN, I}) && v[0].result[1] == SK);
    }
    CHECK((s.result == std::vector<Status>{OK, NO, OK}));  // the checkpoint's: it is what the executor kept
    // The command: text and JSON
    std::vector<std::string> args{path, "--at", "2"};
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    int code = -1;
    const std::string text = captured([&] { return fw::rec::bt_trace_command(3, argv.data()); }, &code);
    CHECK(code == 0 && has(text, "box/nav  tick 3") && has(text, "activate 1 of 1") && has(text, "main") &&
          has(text, "  a") && has(text, "SKIPPED"));
    args = {path, "--at", "6.5", "--json"};
    argv.clear();
    for (auto& a : args) argv.push_back(a.data());
    const std::string json = captured([&] { return fw::rec::bt_trace_command(4, argv.data()); }, &code);
    CHECK(code == 0 && has(json, "\"known\":false") && has(json, "\"gap_after\":5") &&
          has(json, "\"path\":\"main/a\""));
    // A trace before any checkpoint (a tap opened while running): unknown until the tap-on checkpoint
    const std::string late = (scratch() / "late.mcap").string();
    {
        Fixture f(late);
        f.trace(41, 10 * kS, {{1, OK}}, {0, 1});
        f.checkpoint(R::tap_on, 41, 10 * kS, {RUN, OK, I}, {RUN, OK, I}, {41, 41, 0}, 40);
        f.trace(42, 11 * kS, {{2, RUN}}, {0, 2});
        f.close();
    }
    auto v = fw::rec::trace_at(late, "", 0.0, &err);
    CHECK(v.size() == 1 && v[0].tick_seq == 41 && v[0].known);  // the checkpoint after the trace of its tick
    v = fw::rec::trace_at(late, "", std::nullopt, &err);
    CHECK(v.size() == 1 && v[0].known && v[0].tick_seq == 42 && v[0].root_since == 40 && v[0].path.empty());
    CHECK(fw::rec::trace_at(late, "other", std::nullopt, &err).empty() && has(err, "no trace of block 'other'"));
    // Two activates: a time picks its segment
    const std::string two = (scratch() / "two.mcap").string();
    {
        Fixture f(two);
        f.info();
        f.checkpoint(R::activate, 0, 1 * kS, {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
        f.trace(1, 1 * kS, {{0, RUN}}, {0});
        f.info();
        f.checkpoint(R::activate, 0, 5 * kS, {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
        f.trace(1, 6 * kS, {{0, OK}, {0, I}}, {0});
        f.trace(2, 7 * kS, {}, {0});
        f.close();
    }
    v = fw::rec::trace_at(two, "", 2.0, &err);
    CHECK(v.size() == 1 && v[0].segment == 1 && v[0].segments == 2 && v[0].status[0] == RUN);
    v = fw::rec::trace_at(two, "", 5.5, &err);
    CHECK(v.size() == 1 && v[0].segment == 2 && v[0].tick_seq == 1 && v[0].result[0] == OK);
}

// The summary of a complete file; the head of a cut-off one; the writer's lock; recover
TEST_CASE(files_partials_locks_and_recover) {
    fs::create_directories(scratch());
    const std::string full = (scratch() / "box-0123abcd.mcap").string();
    const std::map<std::string, std::string> run{{"run_id", "0123abcd00000000"}, {"box", "box"}, {"session", "s"}};
    {
        Fixture f(full, run, {{"graph/g.graph.yaml", "version: 1\n"}, {"trees/t.tree.yaml", "root: x\n"}});
        f.info();
        f.checkpoint(R::activate, 0, kS, {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
        for (int k = 1; k <= 300; ++k) f.trace(k, kS + k * 1000000LL, {{1, k % 2 ? OK : RUN}}, {0, 1});
        f.close();
    }
    auto fi = fw::rec::read_file(full, true);
    CHECK(fi.error.empty() && fi.summary && !fi.partial && fi.messages == 302 && fi.run.at("box") == "box");
    CHECK(fi.attachments.size() == 2 && fi.attachments[0].name == "graph/g.graph.yaml" &&
          fi.attachments[0].data == "version: 1\n");
    CHECK(fi.channels["/fw/tap/box/nav/_trace"] == 300 && fi.start_ns == 0 && fi.end_ns == kS + 300 * 1000000LL);
    // Cut off: the first part of the file, as a crash leaves it
    const std::string partial = (scratch() / "box-0123abcd-2.mcap.partial").string();
    {
        std::ifstream in(full, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::ofstream(partial, std::ios::binary) << bytes.substr(0, bytes.size() * 6 / 10);
    }
    fi = fw::rec::read_file(partial, false);
    CHECK(fi.error.empty() && fi.partial && !fi.summary && !fi.recording && fi.run.at("run_id") == "0123abcd00000000");
    CHECK(fi.attachments.size() == 2 && fi.attachments[1].name == "trees/t.tree.yaml" &&
          fi.attachments[1].data.empty());
    // A writer holds it
    const int fd = ::open(partial.c_str(), O_RDONLY);
    CHECK(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0);
    CHECK(fw::rec::locked(partial) && fw::rec::read_file(partial, false).recording);
    auto r = fw::rec::recover(partial);
    CHECK(has(r.error, "still being recorded") && fs::exists(partial));
    ::close(fd);
    CHECK(!fw::rec::locked(partial));
    r = fw::rec::recover(partial);
    CHECK(r.error.empty() && r.messages > 50 && r.messages < 302 && r.dropped_bytes > 0 && !fs::exists(partial));
    fi = fw::rec::read_file(r.out, true);
    CHECK(fi.summary && fi.messages == r.messages && fi.run.at("box") == "box" && fi.attachments.size() == 2 &&
          fi.attachments[1].data == "root: x\n");
    std::string err;
    auto v = fw::rec::trace_at(r.out, "", std::nullopt, &err);
    CHECK(v.size() == 1 && v[0].known && v[0].tick_seq == r.messages - 2);
    CHECK(has(fw::rec::recover(r.out).error, "not a .partial"));
}

// fw rec topics: each topic with its type and count, what an mcap driver cannot play said as the driver says it, a file
// cut short read through; a file that cannot be read leaves the others
TEST_CASE(topics_of_files) {
    fs::create_directories(scratch());
    const std::string bag = (scratch() / "bag.mcap").string();
    {
        Fixture f(bag);
        auto channel = [&](const std::string& topic, const std::string& type, const std::string& encoding,
                           const mcap::KeyValueMap& meta, int messages) {
            mcap::Schema s(type, "ros2msg", "");
            f.w.addSchema(s);
            mcap::Channel ch(topic, encoding, s.id, meta);
            f.w.addChannel(ch);
            f.chans[topic] = ch.id;
            const std::uint8_t byte = 0;
            for (int k = 0; k < messages; ++k) {
                mcap::Message m;
                m.channelId = ch.id;
                m.logTime = m.publishTime = static_cast<mcap::Timestamp>(k);
                m.data = reinterpret_cast<const std::byte*>(&byte);
                m.dataSize = 1;
                CHECK(f.w.write(m).ok());
            }
        };
        channel("/scan", "sensor_msgs/msg/LaserScan", "cdr", {}, 3);
        channel("/scan", "sensor_msgs/msg/LaserScan", "cdr", {}, 2);
        channel("/imu", "sensor_msgs/msg/Imu", "cdr", {{"fw_tap", "1"}, {"fw_type", "sensor_msgs/msg/Imu"}}, 1);
        channel("/grid", "nav_msgs/msg/OccupancyGrid", "cdr",
                {{"fw_tap", "1"}, {"fw_type", "p/Grid"}, {"fw_view", "1"}}, 1);
        channel("/box", "fw_msgs/msg/Envelope", "cdr", {}, 1);
        channel("/web", "Pose", "json", {}, 1);
        f.close();
    }
    std::string err;
    auto t = fw::rec::topics_of(bag, &err);
    CHECK(err.empty() && t.size() == 5 && t[0].topic == "/box" && t[0].envelope && t[0].unplayable.empty());
    CHECK(t[1].topic == "/grid" && t[1].unplayable ==
                                       "is a tap of p/Grid recorded through its VIEW "
                                       "(nav_msgs/msg/OccupancyGrid), which cannot be turned back into it");
    CHECK(t[2].topic == "/imu" && t[2].type == "sensor_msgs/msg/Imu" && t[2].unplayable.empty() && !t[2].envelope);
    CHECK(t[3].topic == "/scan" && t[3].messages == 5 && t[4].topic == "/web" && t[4].unplayable == "is json, not cdr");
    // Without its summary: the same, counted from the messages
    const std::string cut = (scratch() / "cut.mcap.partial").string();
    {
        std::ifstream in(bag, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::ofstream(cut, std::ios::binary) << bytes.substr(0, bytes.size() - 60);
    }
    t = fw::rec::topics_of(cut, &err);
    CHECK(err.empty() && t.size() == 5 && t[3].messages == 5);

    const std::string none = (scratch() / "none.mcap").string();
    int code = -1;
    std::string out = captured([&] { return rec("", {"topics", bag, none, "--json"}); }, &code);
    CHECK(code == 1 &&
          has(out,
              "{\"topic\":\"/scan\",\"type\":\"sensor_msgs/msg/LaserScan\",\"messages\":5,"
              "\"envelope\":false,\"unplayable\":null}") &&
          has(out, "\"unplayable\":\"is json, not cdr\"") && has(out, "\"error\":null") &&
          has(out, "none.mcap\",\"error\":\"") && has(out, "\"topics\":[]}]"));
    out = captured([&] { return rec("", {"topics", bag}); }, &code);
    CHECK(code == 0 && has(out, "TOPIC") && has(out, "sensor_msgs/msg/LaserScan") &&
          has(out, "an mcap driver cannot play /web: it is json, not cdr"));
    CHECK(rec("", {"topics"}) == 2);
}

// fw rec list / show / note / rm / prune / recover on a project
TEST_CASE(sessions_on_a_project) {
    const fs::path root = scratch() / "project";
    fs::remove_all(root);
    write(root / "package.xml", "<package/>");
    const std::string graph = "version: 1\nboxes: {}\n", tree = "version: 1\nroot: x\n";
    write(root / "graphs" / "g.graph.yaml", graph);
    write(root / "graphs" / "trees" / "t.tree.yaml", tree + "# edited since\n");
    const fs::path runs = root / "out" / "runs";
    auto session = [&](const std::string& id, const std::string& box, const std::string& name, bool cut) {
        const fs::path p = runs / id / name;
        fs::create_directories(p.parent_path());
        Fixture f(p.string(),
                  {{"run_id", "ab"},
                   {"box", box},
                   {"session", id},
                   {"git_commit", "0123456789abcdef"},
                   {"git_dirty", "true"}},
                  {{"graph/g.graph.yaml", graph}, {"trees/trees/t.tree.yaml", tree}});
        f.info();
        for (int k = 1; k <= 100; ++k) f.trace(k, k * kS, {}, {0});
        f.close();
        if (!cut) return p;
        std::ifstream in(p, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        fs::remove(p);
        std::ofstream(p.string() + ".partial", std::ios::binary) << bytes.substr(0, bytes.size() / 2);
        return fs::path(p.string() + ".partial");
    };
    session("20261110-080000_g", "front", "front-aa.mcap", false);
    session("20261110-080000_g", "front", "front-aa-2.mcap", false);
    session("20261110-080000_g", "back", "back-bb.mcap", false);
    const fs::path cut = session("20261111-090000_g", "front", "front-cc.mcap", true);
    fs::create_directories(runs / "20261111-100000_g");  // empty: not listed
    write(root / "out" / "maps" / "old.mcap", "not an mcap");
    int code = -1;
    std::string out = captured([&] { return rec(root.string(), {"list"}); }, &code);
    CHECK(code == 0 && has(out, "20261110-080000_g") && has(out, "back,front×2") && has(out, "01234567*") &&
          has(out, "done,changed") && has(out, "interrupted") && has(out, "fw rec recover 20261111-090000_g") &&
          has(out, "without a session") && has(out, "out/maps/old.mcap") && out.find("100000_g") == std::string::npos);
    CHECK(out.find("20261111-090000_g") < out.find("20261110-080000_g"));  // newest first
    out = captured([&] { return rec(root.string(), {"list", "--since", "2026-11-11", "--json"}); });
    CHECK(has(out, "\"session\":\"20261111-090000_g\"") && out.find("20261110-080000_g") == std::string::npos &&
          has(out, "\"state\":\"interrupted\""));
    CHECK(captured([&] { return rec(root.string(), {"list", "--graph", "other"}); }).find("20261110") ==
          std::string::npos);
    // show: by a unique prefix; an ambiguous one lists the candidates
    out = captured([&] { return rec(root.string(), {"show", "20261110"}); }, &code);
    CHECK(code == 0 && has(out, "session  20261110-080000_g") && has(out, "front-aa-2.mcap") &&
          has(out, "graph/g.graph.yaml") && has(out, "same") && has(out, "graphs/trees/t.tree.yaml") &&
          !has(out, "trees/trees/") && has(out, "changed") && has(out, "/fw/tap/box/nav/_trace") &&
          has(out, "with uncommitted changes"));
    CHECK(rec(root.string(), {"show", "2026111"}) == 1);
    CHECK(rec(root.string(), {"show", "nothing"}) == 1);
    // note: appended
    CHECK(rec(root.string(), {"note", "20261110-080000", "first", "try"}) == 0);
    CHECK(rec(root.string(), {"note", "20261110-080000", "second"}) == 0);
    std::ifstream nf(runs / "20261110-080000_g" / "notes.md");
    std::stringstream ns;
    ns << nf.rdbuf();
    CHECK(has(ns.str(), " first try\n- ") && has(ns.str(), " second\n"));
    CHECK(has(captured([&] { return rec(root.string(), {"list"}); }), "first try"));
    // A recording session is never removed; without --yes nothing is
    const int fd = ::open(cut.c_str(), O_RDONLY);
    CHECK(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0);
    out = captured([&] { return rec(root.string(), {"prune", "--older-than", "0s", "--yes"}); }, &code);
    CHECK(code == 1 && has(out, "skip 20261111-090000_g: still recording") && fs::exists(cut) &&
          !fs::exists(runs / "20261110-080000_g"));
    CHECK(rec(root.string(), {"recover", "20261111"}) == 1 && fs::exists(cut));
    ::close(fd);
    session("20261109-080000_g", "front", "front-dd.mcap", false);
    out = captured([&] { return rec(root.string(), {"prune", "--keep", "1"}); }, &code);
    CHECK(code == 0 && has(out, "would remove") && has(out, "20261109-080000_g") && has(out, "add --yes") &&
          fs::exists(runs / "20261109-080000_g"));
    out = captured([&] { return rec(root.string(), {"prune", "--keep", "1", "--json"}); }, &code);
    CHECK(code == 0 && has(out, "{\"fw_rec_prune\":1,\"sessions\":[{\"session\":\"20261109-080000_g\",\"dir\":") &&
          has(out, "\"graph\":\"g\",\"size\":") && has(out, "\"recording\":false}]}") &&
          !has(out, "20261111-090000_g"));
    CHECK(rec(root.string(), {"prune", "--keep", "0", "--json", "--yes"}) == 2 &&
          fs::exists(runs / "20261109-080000_g"));
    out = captured([&] { return rec(root.string(), {"recover", "20261111"}); }, &code);
    CHECK(code == 0 && has(out, "recovered") && !fs::exists(cut) &&
          fs::exists(runs / "20261111-090000_g" / "front-cc.mcap"));
    out = captured([&] { return rec(root.string(), {"rm", "20261109", "--yes"}); }, &code);
    CHECK(code == 0 && has(out, "front-dd.mcap") && !fs::exists(runs / "20261109-080000_g"));
    CHECK(rec(root.string(), {"prune"}) == 2 && rec("", {"list"}) == 2);
    fs::remove_all(scratch());
}

int main() { return fwtest::run_all(); }
