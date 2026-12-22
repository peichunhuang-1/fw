// The disk–RAM working set: fw::WorkingSetLoader in a plugin loads the tiles its focus asks for in
// the background, marks what is not in memory, keeps max_tiles (LRU of the tiles not wanted), writes changed tiles
// back (.partial, rename) and flushes at cleanup; snapshots keep evicted tiles alive. A plugin's PARAMS port is fed
// from config:// (URI -> URI), and ONE_INSTANCE allows one instance per file in the graph.
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/param_file.hpp"

using namespace std::chrono_literals;

struct WsParams {
    int max_tiles = 0;
    int batch = 16;
};
FW_PARAMS(WsParams, FIELD(max_tiles), FIELD(batch, DEFAULT(16)))

struct Edit {
    int key = 0;
    int value = 0;
    bool erase = false;
};
FW_REGISTER_TYPE(Edit, "test/Edit");

using MapWS = fw::WorkingSet<int, int>;
FW_REGISTER_TYPE(MapWS, "test/MapWS");

namespace {

std::atomic<int> want_n{3};  // the focus k wants k, k+1, ... (want_n keys)
std::atomic<int> param_max{-1};
std::mutex mu;
std::vector<MapWS> snaps;
std::vector<fw::WorkingSetLoader<int, int>::Stats> stats_seen;

int read_tile(std::istream& is) {
    int v = 0;
    if (!(is >> v)) throw std::runtime_error("not a number");
    return v;
}
void write_tile(const int& v, std::ostream& os) { os << v; }

struct MapPlugin {
    fw::WorkingSetLoader<int, int> ws;
    void on_configure(fw::PluginContext& ctx) {
        fw::WorkingSetLoader<int, int>::Options o;
        const auto p = ctx.params<WsParams>();
        param_max = p->max_tiles;
        o.max_tiles = static_cast<std::size_t>(p->max_tiles);
        o.batch = static_cast<std::size_t>(p->batch);
        o.file = [](const int& k) { return "t/" + std::to_string(k) + ".tile"; };
        o.read = &read_tile;
        o.write = &write_tile;
        ws.start(ctx, "map", std::move(o));
    }
    void on_focus(fw::PluginContext&, const int& k) {
        std::vector<int> keys;
        for (int i = 0; i < want_n; ++i) keys.push_back(k + i);
        ws.want(std::move(keys));
    }
    void on_edit(fw::PluginContext&, const Edit& e) {
        if (e.erase) ws.erase(e.key);
        else ws.apply(e.key, e.value);
    }
    void on_eos(fw::PluginContext&) { ws.flush(); }
    void on_cleanup(fw::PluginContext&) {
        {
            std::lock_guard<std::mutex> lk(mu);
            stats_seen.push_back(ws.stats());
        }
        ws.stop();
    }
};

}  // namespace

// A source plugin with only PARAMS (and DEFAULTs for all of them)
struct Plain {
    int max_tiles = 0;
};
FW_PARAMS(Plain, FIELD(max_tiles, DEFAULT(7)))

namespace {

struct Vocab {
    void on_configure(fw::PluginContext& ctx) {
        param_max = ctx.params<Plain>()->max_tiles;
        ctx.emit("v", 1);
    }
};
struct NoParams {
    void on_configure(fw::PluginContext& ctx) { ctx.emit("v", 1); }
};

void fwd(const int& x, int& y) { y = x; }
void fwd_edit(const Edit& x, Edit& y) { y = x; }
void look(const MapWS& m) {
    std::lock_guard<std::mutex> lk(mu);
    snaps.push_back(m);
}
void take(const int&) {}

}  // namespace

FW_REGISTER_FS_PLUGIN(MapPlugin, PREFIX("maps"), ONE_INSTANCE, PARAMS(WsParams),
                      ON(("focus", int, trigger, QUEUE(1, drop_oldest), COALESCE), &MapPlugin::on_focus),
                      ON(("edits", Edit, trigger, QUEUE(64, drop_newest)), &MapPlugin::on_edit),
                      ON_EOS(&MapPlugin::on_eos), OUTPUTS(("map", MapWS)), ON_CONFIGURE(&MapPlugin::on_configure),
                      ON_CLEANUP(&MapPlugin::on_cleanup));
FW_REGISTER_FS_PLUGIN(Vocab, PREFIX("vocab"), ONE_INSTANCE, PARAMS(Plain), OUTPUTS(("v", int, GUARANTEED)),
                      ON_CONFIGURE(&Vocab::on_configure));
FW_REGISTER_FS_PLUGIN(NoParams, PREFIX("plain"), OUTPUTS(("v", int, GUARANTEED)),
                      ON_CONFIGURE(&NoParams::on_configure));
FW_REGISTER_ALGORITHM(fwd, INPUTS(("x", int, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", int)));
FW_REGISTER_ALGORITHM(fwd_edit, INPUTS(("x", Edit, trigger, QUEUE(64, drop_oldest))), OUTPUTS(("y", Edit)));
FW_REGISTER_ALGORITHM(look, INPUTS(("m", MapWS, trigger, QUEUE(256, drop_oldest))), OUTPUTS());
FW_REGISTER_ALGORITHM(take, INPUTS(("v", int, trigger)), OUTPUTS());

namespace {

namespace fs = std::filesystem;

struct Project {
    fs::path root = fs::temp_directory_path() / ("fw_ws_test_" + std::to_string(getpid()));
    Project(int max_tiles = 3) {
        fs::create_directories(root / "maps" / "w" / "t");
        fs::create_directories(root / "config");
        std::ofstream(root / "config" / "ws.yaml") << "max_tiles: " << max_tiles << "\nbatch: 1\n";
        for (int k : {1, 2, 3, 4, 5, 6})
            std::ofstream(root / "maps" / "w" / "t" / (std::to_string(k) + ".tile")) << k * 10;
    }
    ~Project() { fs::remove_all(root); }
    std::string tile(int k) const {
        std::ifstream is(root / "maps" / "w" / "t" / (std::to_string(k) + ".tile"));
        std::string s;
        std::getline(is, s);
        return s;
    }
};

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 3000ms) {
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

std::vector<std::string> errors(const fw::GraphSpec& g) { return fw::Container(g).validate().errors; }

MapWS last_snap() {
    std::lock_guard<std::mutex> lk(mu);
    return snaps.empty() ? MapWS{} : snaps.back();
}
// The newest snapshot satisfies f
bool snap_is(const std::function<bool(const MapWS&)>& f) {
    return wait_until([&] {
        std::lock_guard<std::mutex> lk(mu);
        return !snaps.empty() && f(snaps.back());
    });
}

fw::Health health_of(const fw::Container& c, const std::string& block, std::string* message = nullptr) {
    for (const auto& h : c.stats().health)
        if (h.block == block) {
            if (message) *message = h.message;
            return h.health;
        }
    return fw::Health::ok;
}

void map_graph(fw::GraphSpec& g, const Project& p) {
    g.root = p.root.string();
    g.add("f", "fwd").add("e", "fwd_edit").add("l", "look");
    g.connect("f.y", "maps://w/:focus").connect("e.y", "maps://w/:edits").connect("maps://w/:map", "l.m");
    g.connect("config://ws.yaml", "maps://w/:params");
}

void reset() {
    std::lock_guard<std::mutex> lk(mu);
    snaps.clear();
    stats_seen.clear();
    want_n = 3;
}

}  // namespace

TEST_CASE(wanted_tiles_load_in_the_background_with_their_states) {
    reset();
    Project p(4);
    fs::remove(p.root / "maps" / "w" / "t" / "3.tile");                  // absent on disk
    std::ofstream(p.root / "maps" / "w" / "t" / "2.tile") << "garbage";  // cannot be read
    fw::GraphSpec g;
    map_graph(g, p);
    fw::Container c(g);
    const auto r = c.validate();
    for (const auto& e : r.errors) std::printf("  error: %s\n", e.c_str());
    CHECK(r.ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    CHECK(param_max == 4);  // from config://ws.yaml through the plugin's PARAMS port
    c.push("f.x", fw::make_msg(1, fw::Time{1}));
    CHECK(snap_is([](const MapWS& m) {
        return m.state(1) == fw::TileState::loaded && m.state(2) == fw::TileState::failed &&
               m.state(3) == fw::TileState::absent;
    }));
    const MapWS m = last_snap();
    CHECK(m.find(1) && *m.find(1) == 10 && !m.find(2) && !m.find(3) && m.size() == 1);
    CHECK(m.state(4) == fw::TileState::outside);
    std::string why;
    CHECK(health_of(c, "maps://w/", &why) == fw::Health::degraded &&
          why.find("cannot read tile file") != std::string::npos);
    c.shutdown();
}

TEST_CASE(max_tiles_evicts_the_least_recently_wanted_and_snapshots_keep_tiles) {
    reset();
    Project p(3);
    fw::GraphSpec g;
    map_graph(g, p);
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("f.x", fw::make_msg(1, fw::Time{1}));  // 1 2 3
    CHECK(snap_is([](const MapWS& m) { return m.size() == 3; }));
    const MapWS held = last_snap();
    c.push("f.x", fw::make_msg(4, fw::Time{2}));  // 4 5 6: all three evicted
    CHECK(snap_is([](const MapWS& m) { return m.size() == 3 && m.find(4) && m.find(5) && m.find(6); }));
    CHECK(last_snap().state(1) == fw::TileState::outside);
    CHECK(held.find(1) && *held.find(1) == 10 && held.find(3) && *held.find(3) == 30);  // still there for its holder
    c.push("f.x", fw::make_msg(2, fw::Time{3}));  // 2 3 4: 4 is kept, then 5 and 6 go (6 was wanted last, but both)
    CHECK(snap_is([](const MapWS& m) { return m.size() == 3 && m.find(2) && m.find(3) && m.find(4); }));
    // More wanted than max_tiles: the first ones load, the rest are outside, degraded
    want_n = 5;
    c.push("f.x", fw::make_msg(1, fw::Time{4}));
    CHECK(snap_is([](const MapWS& m) { return m.find(1) && m.find(2) && m.find(3) && m.size() == 3; }));
    CHECK(last_snap().state(4) == fw::TileState::outside);
    std::string why;
    CHECK(wait_until([&] { return health_of(c, "maps://w/", &why) == fw::Health::degraded; }));
    CHECK(why.find("max_tiles (3)") != std::string::npos);
    want_n = 2;
    c.push("f.x", fw::make_msg(1, fw::Time{5}));
    CHECK(wait_until([&] { return health_of(c, "maps://w/") == fw::Health::ok; }));
    c.shutdown();
    std::lock_guard<std::mutex> lk(mu);
    CHECK(stats_seen.size() == 1 && stats_seen[0].evictions >= 4 && stats_seen[0].loads >= 7);
}

TEST_CASE(edits_are_written_back_and_flushed_at_cleanup) {
    reset();
    Project p(2);
    fw::GraphSpec g;
    map_graph(g, p);
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    want_n = 2;
    c.push("f.x", fw::make_msg(1, fw::Time{1}));  // 1 2
    CHECK(snap_is([](const MapWS& m) { return m.size() == 2; }));
    c.push("e.x", fw::make_msg(Edit{1, 11}, fw::Time{2}));       // in memory: replaced whole
    c.push("e.x", fw::make_msg(Edit{9, 99}, fw::Time{3}));       // a new tile, not wanted
    c.push("e.x", fw::make_msg(Edit{2, 0, true}, fw::Time{4}));  // erased: its file goes
    CHECK(snap_is([](const MapWS& m) {
        return m.find(1) && *m.find(1) == 11 && !m.find(2) && m.state(2) == fw::TileState::absent;
    }));
    CHECK(
        wait_until([&] { return p.tile(1) == "11" && p.tile(9) == "99" && !fs::exists(p.root / "maps/w/t/2.tile"); }));
    // Evicting a changed tile writes it first
    c.push("e.x", fw::make_msg(Edit{9, 98}, fw::Time{5}));
    c.push("f.x", fw::make_msg(4, fw::Time{6}));  // 4 5: 1 and 9 go
    CHECK(snap_is([](const MapWS& m) { return m.find(4) && m.find(5) && !m.find(9); }));
    CHECK(p.tile(9) == "98");
    c.push("e.x", fw::make_msg(Edit{4, 44}, fw::Time{7}));
    CHECK(snap_is([](const MapWS& m) { return m.find(4) && *m.find(4) == 44; }));
    CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);  // stop() flushes
    CHECK(p.tile(4) == "44");
    bool partial = false;
    for (const auto& e : fs::directory_iterator(p.root / "maps/w/t"))
        partial = partial || e.path().extension() == ".partial";
    CHECK(!partial);
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(stats_seen.size() == 1 && stats_seen[0].writes >= 4 && stats_seen[0].failures == 0);
    }
    c.shutdown();
}

TEST_CASE(a_failing_write_does_not_hold_up_the_others_and_is_tried_again) {
    reset();
    Project p(4);
    fs::create_directories(p.root / "maps/w/t/7.tile/x");  // a folder where tile 7 goes: its rename fails
    fw::GraphSpec g;
    map_graph(g, p);
    fw::Container c(g);
    CHECK(c.validate().ok());
    CHECK(c.configure() == fw::Result::ok && c.activate() == fw::Result::ok);
    c.push("e.x", fw::make_msg(Edit{7, 70}, fw::Time{1}));
    c.push("e.x", fw::make_msg(Edit{8, 80}, fw::Time{2}));
    CHECK(wait_until([&] { return p.tile(8) == "80"; }));  // written although 7 failed (or fails) first
    std::string why;
    CHECK(wait_until([&] { return health_of(c, "maps://w/", &why) == fw::Health::degraded; }));
    CHECK(why.find("cannot write tile file") != std::string::npos);
    fs::remove_all(p.root / "maps/w/t/7.tile");
    CHECK(wait_until([&] { return p.tile(7) == "70"; }));  // tried again a second later
    CHECK(c.deactivate() == fw::Result::ok && c.cleanup() == fw::Result::ok);
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(stats_seen.size() == 1 && stats_seen[0].failures >= 1 && stats_seen[0].dirty == 0);
    }
    c.shutdown();
}

TEST_CASE(plugin_params_connections_and_one_instance) {
    Project p;
    {  // unconnected PARAMS with DEFAULTs everywhere
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("t", "take").connect("vocab://v.bin", "t.v");
        fw::Container c(g);
        CHECK(c.validate().ok());
        param_max = -1;
        CHECK(c.configure() == fw::Result::ok);
        CHECK(param_max == 7);
        c.shutdown();
    }
    {  // a field without DEFAULT: the PARAMS port must be connected
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("l", "look").connect("maps://w/:map", "l.m");
        CHECK(has(errors(g), "max_tiles"));
    }
    {
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("t", "take").connect("plain://v.bin", "t.v").connect("config://ws.yaml", "plain://v.bin");
        CHECK(has(errors(g), "plugin 'NoParams' declares no PARAMS"));
    }
    {
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("t", "take").connect("config://ws.yaml", "vocab://other.bin");
        CHECK(has(errors(g), "vocab://other.bin is connected to no block"));
    }
    {
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("l", "look").connect("maps://w/:map", "l.m").connect("config://ws.yaml", "maps://w/:focus");
        CHECK(has(errors(g), "one URI feeds another only into its PARAMS port (maps://w/:params)"));
    }
    {  // ONE_INSTANCE: two boxes
        fw::GraphSpec g;
        g.root = p.root.string();
        g.box("a");
        g.box("b");
        g.add("t1", "take", "a").add("t2", "take", "b");
        g.connect("vocab://v.bin", "t1.v").connect("vocab://v.bin", "t2.v");
        CHECK(has(errors(g), "plugin 'Vocab' is ONE_INSTANCE, but 'vocab://v.bin@a' and 'vocab://v.bin@b' both open"));
    }
    {  // ... two URIs reaching one file through a symlink
        fs::create_directories(p.root / "vocab");
        std::ofstream(p.root / "vocab" / "v.bin") << "x";
        fs::create_symlink(p.root / "vocab" / "v.bin", p.root / "vocab" / "link.bin");
        fw::GraphSpec g;
        g.root = p.root.string();
        g.add("t1", "take").add("t2", "take");
        g.connect("vocab://v.bin", "t1.v").connect("vocab://link.bin", "t2.v");
        CHECK(has(errors(g), "is ONE_INSTANCE, but"));
    }
    {  // one URI per box for a plugin without ONE_INSTANCE is fine
        fw::GraphSpec g;
        g.root = p.root.string();
        g.box("a");
        g.box("b");
        g.add("t1", "take", "a").add("t2", "take", "b");
        g.connect("plain://v.bin", "t1.v").connect("plain://v.bin", "t2.v");
        for (const auto& x : errors(g)) CHECK(x.find("choose the one this container runs") != std::string::npos);
    }
}

int main() {
    fw::register_config_source();  // the graphs here are built in code
    return fwtest::run_all();
}
