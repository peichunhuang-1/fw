// Built-in writer plugins: out:// (.mcap appends, .yaml keeps the latest, .partial until closed,
// {box} / {start}), state:// (the value of the last run, never this run's writes), write confirmation with
// fw::WriteFile<T>, one writer per file, load-time errors
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <geometry_msgs/msg/point.hpp>
#include <mcap/reader.hpp>
#include <rclcpp/serialization.hpp>
#include <rclcpp/serialized_message.hpp>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/ros/fs_writers.hpp"
#include "fw/write_file.hpp"

using namespace std::chrono_literals;
using geometry_msgs::msg::Point;

namespace {

std::mutex mu;
std::vector<std::string> seen;
void note(std::string s) {
    std::lock_guard<std::mutex> lk(mu);
    seen.push_back(std::move(s));
}
std::vector<std::string> notes() {
    std::lock_guard<std::mutex> lk(mu);
    return seen;
}
void clear() {
    std::lock_guard<std::mutex> lk(mu);
    seen.clear();
}

void five(fw::DriverContext& ctx) {
    for (int k = 1; k <= 5; ++k) ctx.emit("n", k, fw::Time{k * 1'000'000'000LL});
    ctx.eos();
}
void to_point(const int& k, Point& p) { p.x = k; }
struct Local {  // an in-process type
    int v = 0;
};
void to_local(const int& k, Local& l) { l.v = k; }

// Reads the state of the last run (latest, optional: none on the first run)
struct Resume {
    void on_x(const int& x, fw::Optional<const Point&> last) {
        note("x" + std::to_string(x) + " last " +
             (last ? std::to_string(static_cast<int>(last->x)) : std::string("none")));
    }
};

// Saves with write confirmation
struct Saver {
    void on_x(fw::Context& ctx, const int& k) {
        Point p;
        p.x = k;
        ctx.call("save", fw::WriteFile<Point>::Request{p});
    }
    void on_saved(const fw::Reply<fw::WriteFile<Point>>& r) {
        if (!r.ok()) {
            note("failed " + r.error());
            return;
        }
        std::error_code ec;
        note("saved " + r.response().path + (std::filesystem::exists(r.response().path, ec) ? " exists" : " missing"));
    }
};

// Only PERIOD, in a box without a trigger source: never ends; with and without ON_EOS
struct PeriodPoint {
    void on_tick(Point& p) { p.x = 1; }
};
struct PeriodPointEos {
    void on_tick(Point& p) { p.x = 1; }
    void on_eos() {}
};
}  // namespace

FW_REGISTER_TYPE(Local, "test/Local")
FW_REGISTER_DRIVER(five, OUTPUTS(("n", int)));
FW_REGISTER_ALGORITHM(to_point, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", Point)));
FW_REGISTER_ALGORITHM(to_local, INPUTS(("x", int, trigger, QUEUE(16, drop_oldest))), OUTPUTS(("y", Local)));
FW_REGISTER_ALGORITHM_CLASS(Resume, INPUTS(("last", Point, latest)),
                            ON(("x", int, trigger), &Resume::on_x, USES("last")));
FW_REGISTER_ALGORITHM_CLASS(PeriodPoint, OUTPUTS(("y", Point)), ON_PERIOD(1s, &PeriodPoint::on_tick, EMITS("y")));
FW_REGISTER_ALGORITHM_CLASS(PeriodPointEos, OUTPUTS(("y", Point)), ON_PERIOD(1s, &PeriodPointEos::on_tick, EMITS("y")),
                            ON_EOS(&PeriodPointEos::on_eos));
FW_REGISTER_ALGORITHM_CLASS(Saver, ON(("x", int, trigger), &Saver::on_x, USES("save")),
                            CALLS(("save", fw::WriteFile<Point>, TIMEOUT(5s)), &Saver::on_saved));

namespace {

namespace fs = std::filesystem;

struct Project {
    fs::path root = fs::temp_directory_path() / ("fw_writers_test_" + std::to_string(getpid()));
    Project() { fs::create_directories(root); }
    ~Project() { fs::remove_all(root); }
};

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 5000ms) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return f();
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v)
        if (s.find(part) != std::string::npos) return true;
    std::printf("  missing: %s\n", part.c_str());
    for (const auto& s : v) std::printf("    have: %s\n", s.c_str());
    return false;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// A job graph: five -> to_point -> <uri>
fw::GraphSpec job(const Project& p, const std::string& uri) {
    fw::GraphSpec g;
    g.root = p.root.string();
    g.mode = fw::Mode::job;
    g.add("d", "five").add("r", "to_point").connect("d.n", "r.x").connect("r.y", uri);
    return g;
}

void run_job(const fw::GraphSpec& g) {
    fw::Container c(g);
    CHECK(c.validate().ok());
    for (const auto& e : c.validate().errors) std::printf("  error: %s\n", e.c_str());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(wait_until([&] { return c.eos_done(); }));
    c.shutdown();
}

}  // namespace

TEST_CASE(mcap_appends_every_message) {
    Project p;
    const fs::path file = p.root / "out" / "runs" / "pts-box.mcap";
    {
        auto g = job(p, "out://runs/pts-{box}.mcap");
        fw::Container c(g);
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        CHECK(wait_until([&] { return c.eos_done(); }));
        CHECK(fs::exists(file) && !fs::exists(file.string() + ".partial"));  // closed at ON_EOS
        c.shutdown();
    }
    mcap::McapReader reader;
    CHECK(reader.open(file.string()).ok());
    CHECK(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
    CHECK(reader.channels().size() == 1);
    for (const auto& [id, ch] : reader.channels()) {
        const auto schema = reader.schema(ch->schemaId);
        CHECK(ch->topic == "r.y" && ch->messageEncoding == "cdr" && schema &&
              schema->name == "geometry_msgs/msg/Point");
    }
    int n = 0;
    rclcpp::Serialization<Point> ser;
    for (const auto& view : reader.readMessages()) {
        ++n;
        rclcpp::SerializedMessage sm(view.message.dataSize);
        std::memcpy(sm.get_rcl_serialized_message().buffer, view.message.data, view.message.dataSize);
        sm.get_rcl_serialized_message().buffer_length = view.message.dataSize;
        Point pt;
        ser.deserialize_message(&sm, &pt);
        CHECK(pt.x == n && view.message.publishTime == static_cast<mcap::Timestamp>(n) * 1'000'000'000ULL &&
              view.message.sequence == static_cast<std::uint32_t>(n));
    }
    CHECK(n == 5);
}

TEST_CASE(yaml_keeps_the_latest) {
    Project p;
    run_job(job(p, "out://last.yaml"));
    const std::string text = read_file(p.root / "out" / "last.yaml");
    CHECK(text.find("x: 5") != std::string::npos && text.find("x: 4") == std::string::npos);
    CHECK(!fs::exists(p.root / "out" / "last.yaml.partial"));
}

TEST_CASE(state_is_the_last_runs_value) {
    Project p;
    auto graph = [&] {
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("r", "to_point")
            .add("u", "Resume")
            .connect("r.y", "state://last_point")
            .connect("state://last_point", "u.last");
        return g;
    };
    for (int run = 1; run <= 2; ++run) {
        clear();
        fw::Container c(graph());
        CHECK(c.validate().ok());
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        c.push("u.x", fw::make_msg(0, fw::Time{1}));
        CHECK(wait_until([] { return notes().size() == 1; }));
        CHECK(notes()[0] == (run == 1 ? "x0 last none" : "x0 last 3"));  // run 2: what run 1 left
        for (int k = 1; k <= 3; ++k) c.push("r.x", fw::make_msg(k, fw::Time{k}));
        CHECK(c.wait_quiescent(3s));
        c.push("u.x", fw::make_msg(1, fw::Time{10}));  // this run's writes are not sent back
        CHECK(wait_until([] { return notes().size() == 2; }));
        CHECK(notes()[1] == (run == 1 ? "x1 last none" : "x1 last 3"));
        for (const auto& h : c.stats().health)  // writes merged into the latest state: COALESCE, not a drop
            if (h.block == "state://last_point") CHECK(h.health == fw::Health::ok);
        c.shutdown();
    }
    const std::string text = read_file(p.root / "state" / "last_point");
    CHECK(text.rfind("fw-state 1 geometry_msgs/msg/Point\n", 0) == 0);
    {  // another type in the file: degraded, no value
        std::ofstream(p.root / "state" / "last_point") << "fw-state 1 std_msgs/msg/Int32\nxxxx";
        clear();
        fw::Container c(graph());
        CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
        c.push("u.x", fw::make_msg(0, fw::Time{1}));
        CHECK(wait_until([] { return notes().size() == 1; }));
        CHECK(notes()[0] == "x0 last none");
        bool degraded = false;
        for (const auto& h : c.stats().health)
            if (h.block == "state://last_point" && h.health == fw::Health::degraded &&
                h.message.find("expected 'fw-state 1 geometry_msgs/msg/Point'") != std::string::npos)
                degraded = true;
        CHECK(degraded);
        c.shutdown();
    }
}

TEST_CASE(write_confirmation) {
    clear();
    Project p;
    fw::GraphSpec g;
    g.root = p.root.string();
    g.add("s", "Saver").connect("s.save", "out://saved.yaml:save");
    fw::Container c(g);
    for (const auto& e : c.validate().errors) std::printf("  error: %s\n", e.c_str());
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("s.x", fw::make_msg(7, fw::Time{1}));
    CHECK(wait_until([] { return notes().size() == 1; }));
    CHECK(notes()[0] == "saved " + (p.root / "out" / "saved.yaml").string() + " exists");  // on disk when answered
    CHECK(read_file(p.root / "out" / "saved.yaml").find("x: 7") != std::string::npos);
    c.shutdown();
}

// A writer's "ON_EOS is never called" only when no block on its chain is reported already
TEST_CASE(writer_on_eos_warning) {
    Project p;
    auto warnings = [](const fw::GraphSpec& g) {
        const auto r = fw::Container(g).validate();
        for (const auto& e : r.errors) std::printf("  error: %s\n", e.c_str());
        CHECK(r.ok());
        std::vector<std::string> w;
        for (const auto& s : r.warnings)
            if (s.find("ON_EOS is never called") != std::string::npos) w.push_back(s);
        return w;
    };
    {  // alone: the writers are the only sign that the job never ends
        fw::GraphSpec g;
        g.root = p.root.string();
        g.mode = fw::Mode::job;
        g.add("t", "PeriodPoint").connect("t.y", "out://a.mcap").connect("t.y", "state://s");
        const auto w = warnings(g);
        CHECK(w.size() == 2);
        CHECK(has(
            w, "'out://a.mcap' (out:geometry_msgs/msg/Point): ON_EOS is never called: out://a.mcap (ends) waits for "));
        CHECK(has(w, "'state://s' (state:geometry_msgs/msg/Point): ON_EOS is never called: "));
    }
    {  // behind a block reported already: only that block
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("t", "PeriodPointEos").connect("t.y", "out://a.mcap").connect("t.y", "state://s");
        const auto w = warnings(g);
        CHECK(w.size() == 1);
        CHECK(has(
            w,
            "'t' (PeriodPointEos): ON_EOS is never called: t (ends) waits for box 'box' (it has no trigger source)"));
    }
}

TEST_CASE(load_errors) {
    Project p;
    auto errors = [&](fw::GraphSpec g) {
        g.root = p.root.string();
        fw::Container::Options o;
        if (g.boxes.size() > 1) o.box = g.boxes.begin()->first;  // the checks cover the whole graph
        return fw::Container(g, o).validate().errors;
    };
    {
        fw::GraphSpec g;
        g.add("r", "to_point").connect("r.y", "out://a.txt");
        CHECK(
            has(errors(g), "out://: " + (p.root / "out" / "a.txt").string() + ": the format is the extension, .mcap"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "to_local").connect("r.y", "out://a.yaml");
        CHECK(has(errors(g), "out:// serializes what it writes, and test/Local has no .msg form"));
    }
    {
        fw::GraphSpec g;
        g.add("r", "to_local").add("u", "Resume").connect("r.y", "state://s");
        CHECK(has(errors(g), "state:// serializes what it writes, and test/Local has no .msg form"));
    }
    {  // one URI written from two boxes: two writers of one file
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "to_point", "a")
            .add("q", "to_point", "b")
            .connect("r.y", "out://same.yaml")
            .connect("q.y", "out://same.yaml");
        CHECK(has(errors(g), "both write " + (p.root / "out" / "same.yaml").string() + "; a file has one writer"));
        g.root = p.root.string();
        fw::Container::Options opts;
        opts.box = "a";
        bool marked = false;
        for (const auto& d :
             fw::Container(g, opts).validate().diagnostics)  // the two connections, as the graph writes them
            if (d.where.rule == "file_writer")
                marked = d.where.edges == std::vector<std::pair<std::string, std::string>>{{"r.y", "out://same.yaml"},
                                                                                           {"q.y", "out://same.yaml"}};
        CHECK(marked);
    }
    {  // {box} makes them two files
        fw::GraphSpec g;
        g.box("a");
        g.box("b");
        g.add("r", "to_point", "a")
            .add("q", "to_point", "b")
            .connect("r.y", "out://{box}.yaml")
            .connect("q.y", "out://{box}.yaml");
        CHECK(errors(g).empty());
    }
    {  // two URIs, one file through a symlink
        fs::create_directories(p.root / "out" / "real");
        std::error_code ec;
        fs::create_directory_symlink(p.root / "out" / "real", p.root / "out" / "link", ec);
        fw::GraphSpec g;
        g.add("r", "to_point")
            .add("q", "to_point")
            .connect("r.y", "out://real/x.yaml")
            .connect("q.y", "out://link/x.yaml");
        CHECK(has(errors(g), "; a file has one writer"));
    }
}

int main() {
    fw::ros::register_fs_writers();
    return fwtest::run_all();
}
