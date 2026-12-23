// The fixture of the viewer's tests: a recording written as TapRecorder writes it, a cut-off copy of
// it, and what fw bt trace --json says of both at several times; the viewer's TS rebuild must say the same.
//
// replay.mcap is the fw editor's: a tree of real tree files (written next to it), a SubTree, a key tap.
// sensors.mcap is the panels': images, point clouds, a nested message, a json channel.
//
//   gen_viewer_fixture <msg dir> <out dir>           write front.mcap, front.mcap.partial, replay.mcap and its
//                                                    tree files, sensors.mcap, expected.json
//   gen_viewer_fixture --check <msg dir> <out dir>   the committed files are what this writes now, and expected.json
//                                                    is still what fw bt trace says of them

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <mcap/reader.hpp>
#include <mcap/writer.hpp>

#include "fw/bt_msgs.hpp"
#include "fw/descriptor.hpp"
#include "../src/rec.hpp"
#include "../src/sha256.hpp"

namespace fs = std::filesystem;
using fw::bt::Status;
using R = fw::BtCheckpoint::Reason;

namespace {

constexpr std::int64_t kT0 = 1762862400LL * 1000000000LL;  // 2025-11-11 12:00:00 UTC
constexpr std::int64_t kMs = 1000000;
const auto I = Status::IDLE, RUN = Status::RUNNING, OK = Status::SUCCESS, NO = Status::FAILURE, SKIP = Status::SKIPPED;

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

template <class T>
std::vector<std::uint8_t> cdr(const fw::WireCodec* codec, const T& v) {
    std::vector<std::uint8_t> out;
    codec->to_cdr(
        &v, nullptr,
        [](void* ctx, const std::uint8_t* d, std::size_t n) {
            auto* o = static_cast<std::vector<std::uint8_t>*>(ctx);
            o->insert(o->end(), d, d + n);
        },
        &out);
    return out;
}

// CDR of std_msgs/msg/Int32
std::vector<std::uint8_t> int32_cdr(std::int32_t v) {
    std::vector<std::uint8_t> o{0, 1, 0, 0};
    const auto* b = reinterpret_cast<const std::uint8_t*>(&v);
    o.insert(o.end(), b, b + 4);
    return o;
}

// CDR of fw_test/msg/Value: float64 data, string note (little endian, as rmw writes it)
std::vector<std::uint8_t> value_cdr(double v, const std::string& note) {
    std::vector<std::uint8_t> o{0, 1, 0, 0};
    auto put = [&](const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);
        o.insert(o.end(), b, b + n);
    };
    put(&v, 8);  // offset 0 of the body: aligned
    const std::uint32_t len = static_cast<std::uint32_t>(note.size() + 1);
    put(&len, 4);
    put(note.c_str(), len);
    return o;
}

struct Writer {
    mcap::McapWriter w;
    std::string msg_dir;
    std::map<std::string, mcap::SchemaId> schemas;
    std::map<std::string, mcap::ChannelId> chans;
    std::uint32_t seq = 0;
    std::string box;
    std::string tree = "trees/t.tree.yaml", tree_sha = "1111";
    std::vector<std::string> paths{"main", "main/a", "main/b"}, kinds{"Sequence", "a", "b"};
    std::vector<std::int32_t> parents{-1, 0, 0};

    // The other recordings' own run, box and attachments
    Writer(const std::string& path, const std::string& msgs, const std::string& box_,
           const std::map<std::string, std::string>& meta, const std::vector<std::pair<std::string, std::string>>& att)
        : msg_dir(msgs), box(box_) {
        mcap::McapWriterOptions o("ros2");
        o.compression = mcap::Compression::Zstd;
        if (!w.open(path, o).ok()) throw std::runtime_error("cannot write " + path);
        mcap::Metadata m;
        m.name = "fw_run";
        m.metadata = {meta.begin(), meta.end()};
        (void)w.write(m);
        for (const auto& [name, data] : att) attach(name, data);
    }

    Writer(const std::string& path, const std::string& msgs) : msg_dir(msgs), box("front") {
        mcap::McapWriterOptions o("ros2");
        o.compression = mcap::Compression::Zstd;
        o.chunkSize = 600;  // several chunks, and a cut through one of them
        if (!w.open(path, o).ok()) throw std::runtime_error("cannot write " + path);
        mcap::Metadata m;
        m.name = "fw_run";
        m.metadata = {{"run_id", "0a1b2c3d4e5f60718293a4b5c6d7e8f9"},
                      {"session", "20251111-120000_demo"},
                      {"box", "front"},
                      {"fw_version", "0.1.0"},
                      {"abi", "9/arm64"},
                      {"sim_time", "false"},
                      {"git_commit", "1d02f1c0000000000000000000000000000000ab"},
                      {"git_dirty", "true"},
                      {"graph_sha256", "0000"},
                      {"tree_sha256", "1111"},
                      {"manifest_sha256", "2222"}};
        (void)w.write(m);
        attach("graph/demo.graph.yaml", "version: 1\nboxes:\n  front: { blocks: [nav, dock, odom] }\n");
        attach("trees/trees/t.tree.yaml", "version: 1\nroot:\n  Sequence:\n    name: main\n    children: [a, b]\n");
    }
    void attach(const std::string& name, const std::string& data) {
        mcap::Attachment a;
        a.name = name;
        a.mediaType = "application/yaml";
        a.logTime = a.createTime = 0;  // mcap leaves them unset: the fixture must come out the same every time
        a.data = reinterpret_cast<const std::byte*>(data.data());
        a.dataSize = data.size();
        (void)w.write(a);
    }
    void put(const std::string& block, const std::string& port, const std::string& type, std::int64_t stamp,
             const std::vector<std::uint8_t>& data) {
        const std::string topic = "/fw/tap/" + box + "/" + block + "/" + port;
        auto c = chans.find(topic);
        if (c == chans.end()) {
            auto s = schemas.find(type);
            if (s == schemas.end()) {
                const std::string name = type.substr(type.rfind('/') + 1);
                const std::string def = type.rfind("fw_msgs/", 0) == 0 ? read_text(fs::path(msg_dir) / (name + ".msg"))
                                        : type == "std_msgs/msg/Int32" ? "int32 data\n"
                                                                       : "float64 data\nstring note\n";
                mcap::Schema sc(type, "ros2msg", def);
                w.addSchema(sc);
                s = schemas.emplace(type, sc.id).first;
            }
            mcap::Channel ch(
                topic, "cdr", s->second,
                {{"fw_tap", "1"}, {"fw_box", box}, {"fw_block", block}, {"fw_port", port}, {"fw_type", type}});
            w.addChannel(ch);
            c = chans.emplace(topic, ch.id).first;
        }
        mcap::Message m;
        m.channelId = c->second;
        m.sequence = ++seq;
        m.logTime = m.publishTime = static_cast<mcap::Timestamp>(stamp);
        m.data = reinterpret_cast<const std::byte*>(data.data());
        m.dataSize = data.size();
        (void)w.write(m);
    }
    void info(const std::string& block, std::int64_t stamp) {
        fw::BtTreeInfo i;
        i.block = block;
        i.tree = tree;
        i.sha256 = tree_sha;
        i.path = paths;
        i.kind = kinds;
        i.parent = parents;
        put(block, "_tree_info", "fw_msgs/msg/BtTreeInfo", stamp, cdr(fw::detail::bt_tree_info_codec(), i));
    }
    void trace(const std::string& block, std::uint64_t s, std::int64_t stamp,
               std::vector<std::pair<std::uint32_t, Status>> changes, std::vector<std::uint32_t> ticked) {
        fw::BtTrace t;
        t.tick_seq = s;
        t.stamp = fw::Time{stamp};
        for (const auto& [n, st] : changes) {
            t.node.push_back(n);
            t.status.push_back(st);
        }
        t.ticked = std::move(ticked);
        put(block, "_trace", "fw_msgs/msg/BtTrace", stamp, cdr(fw::detail::bt_trace_codec(), t));
    }
    void checkpoint(const std::string& block, R r, std::uint64_t s, std::int64_t stamp, std::vector<Status> status,
                    std::vector<Status> result, std::vector<std::uint64_t> last, std::uint64_t root_since) {
        fw::BtCheckpoint c;
        c.reason = r;
        c.tick_seq = s;
        c.stamp = fw::Time{stamp};
        c.status = std::move(status);
        c.result = std::move(result);
        c.last_tick = std::move(last);
        c.root_since = root_since;
        put(block, "_checkpoint", "fw_msgs/msg/BtCheckpoint", stamp, cdr(fw::detail::bt_checkpoint_codec(), c));
    }
    void status(const std::string& block, Status result, std::uint64_t s, std::uint64_t ticks, std::int64_t stamp) {
        fw::BtStatus v;
        v.result = result;
        v.tick_seq = s;
        v.root_ticks = ticks;
        put(block, "status", "fw_msgs/msg/BtStatus", stamp, cdr(fw::detail::bt_status_codec(), v));
    }
};

// nav: two activates, a lost trace, a root completing, a stamp going back; dock: its tap opened while running;
// odom: an ordinary tap at 20 Hz
void write_fixture(const std::string& path, const std::string& msgs) {
    Writer f(path, msgs);
    auto at = [](int ms) { return kT0 + ms * kMs; };
    int odom = 0;
    auto odom_until = [&](int ms) {
        for (; odom <= ms; odom += 50)
            f.put("odom", "out", "fw_test/msg/Value", at(odom), value_cdr(odom / 1000.0, "v" + std::to_string(odom)));
    };
    // Segment 1 of nav
    f.info("nav", at(0));
    f.checkpoint("nav", R::activate, 0, at(0), {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
    f.trace("nav", 1, at(100), {{0, RUN}, {1, RUN}}, {0, 1});
    odom_until(150);
    f.trace("nav", 2, at(200), {}, {0, 1});
    f.trace("nav", 3, at(300), {{1, OK}, {2, RUN}}, {0, 1, 2});
    f.trace("dock", 41, at(320), {{1, OK}}, {0, 1});  // before dock's tap-on checkpoint: unknown
    f.checkpoint("dock", R::tap_on, 41, at(320), {RUN, OK, I}, {RUN, OK, I}, {41, 41, 0}, 40);
    odom_until(350);
    f.trace("nav", 4, at(400), {{2, OK}, {0, OK}, {0, I}, {1, I}, {2, I}}, {0, 2});  // the root completes
    f.status("nav", OK, 4, 4, at(400));
    f.trace("dock", 42, at(420), {{2, RUN}}, {0, 2});
    f.trace("nav", 5, at(500), {{0, RUN}, {1, SKIP}, {0, SKIP}, {0, I}}, {0, 1});
    f.checkpoint("nav", R::period, 5, at(500), {I, I, I}, {SKIP, SKIP, OK}, {5, 5, 4}, 0);
    odom_until(550);
    f.trace("nav", 6, at(600), {{0, RUN}, {1, RUN}}, {0, 1});
    // Tick 7 is lost
    f.trace("nav", 8, at(800), {{1, NO}, {0, NO}, {0, I}, {1, I}}, {0, 1});
    f.trace("dock", 43, at(820), {{2, OK}, {0, OK}, {0, I}, {1, I}, {2, I}}, {0, 2});
    f.trace("nav", 9, at(900), {{0, RUN}, {1, RUN}}, {0, 1});
    f.checkpoint("nav", R::resync, 9, at(900), {RUN, RUN, I}, {RUN, RUN, OK}, {9, 9, 4}, 9);
    odom_until(950);
    f.trace("nav", 10, at(1000), {}, {0, 1});
    // Segment 2: activate again; its tick 3 is stamped before tick 2 (the clocks of two tick sources)
    f.info("nav", at(1500));
    f.checkpoint("nav", R::activate, 0, at(1500), {I, I, I}, {I, I, I}, {0, 0, 0}, 0);
    odom_until(1550);
    f.trace("nav", 1, at(1600), {{0, RUN}, {1, OK}, {2, RUN}}, {0, 1, 2});
    f.trace("nav", 2, at(1700), {}, {0, 2});
    f.trace("nav", 3, at(1650), {{2, OK}, {0, OK}, {0, I}, {1, I}, {2, I}}, {0, 2});
    f.status("nav", OK, 3, 3, at(1650));
    odom_until(1750);
    f.trace("nav", 4, at(1800), {{0, RUN}, {1, RUN}}, {0, 1});
    f.checkpoint("nav", R::period, 4, at(1800), {RUN, RUN, I}, {RUN, RUN, OK}, {4, 4, 3}, 4);
    f.trace("nav", 5, at(1900), {{1, NO}, {0, NO}}, {0, 1});
    f.status("nav", NO, 5, 2, at(1900));
    odom_until(2000);
    f.w.close();
}

// The fw editor's replay: nav runs replay_root, whose SubTree s runs replay_sub; the key goal is tapped
const char* const kReplayRoot = R"(version: 1
blackboard:
  goal: { type: fw/int32, init: 0 }
root:
  Sequence:
    name: main
    children:
      - AlwaysSuccess: { name: ok }
      - SubTree: { tree: trees/replay_sub.tree.yaml, name: s, x: "{goal}" }
)";
const char* const kReplaySub = R"(version: 1
inputs:
  x: { type: fw/int32 }
root:
  Sequence:
    name: inner
    children:
      - AlwaysFailure: { name: no }
)";

void write_replay(const std::string& path, const std::string& msgs) {
    const std::string root = kReplayRoot, sub = kReplaySub;
    const std::string graph =
        "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      nav: { tree: trees/replay_root.tree.yaml }\n";
    Writer f(path, msgs, "main",
             {{"run_id", "ffeeddccbbaa99887766554433221100"},
              {"session", "20251111-130000_replay"},
              {"box", "main"},
              {"fw_version", "0.1.0"},
              {"abi", "9/arm64"},
              {"sim_time", "false"}},
             {{"graph/replay.graph.yaml", graph},
              {"trees/trees/replay_root.tree.yaml", root},
              {"trees/trees/replay_sub.tree.yaml", sub}});  // as container.cpp names them
    f.tree = "trees/replay_root.tree.yaml";
    f.tree_sha = fw::internal::sha256_hex(root);
    f.paths = {"main", "ok", "s", "s/inner", "s/no"};
    f.kinds = {"Sequence", "AlwaysSuccess", "SubTree", "Sequence", "AlwaysFailure"};
    f.parents = {-1, 0, 0, 2, 3};
    auto at = [](int ms) { return kT0 + ms * kMs; };
    f.info("nav", at(0));
    f.checkpoint("nav", R::activate, 0, at(0), {I, I, I, I, I}, {I, I, I, I, I}, {0, 0, 0, 0, 0}, 0);
    f.put("nav", "_key/goal", "std_msgs/msg/Int32", at(0), int32_cdr(0));
    f.trace("nav", 1, at(100), {{1, OK}, {0, RUN}}, {0, 1});  // ok done, main waits a tick (a decorator's wake, say)
    f.trace("nav", 2, at(200), {{2, RUN}, {3, RUN}}, {0, 2, 3});
    f.put("nav", "_key/goal", "std_msgs/msg/Int32", at(250), int32_cdr(7));
    f.trace("nav", 3, at(300), {{4, NO}, {3, NO}, {2, NO}, {0, NO}, {0, I}, {1, I}, {2, I}, {3, I}, {4, I}},
            {0, 2, 3, 4});
    // Tick 4 is lost; tick 6's periodic checkpoint resumes
    f.trace("nav", 5, at(500), {{1, OK}, {0, RUN}}, {0, 1});
    f.trace("nav", 6, at(600), {}, {0, 1});
    f.checkpoint("nav", R::period, 6, at(600), {RUN, OK, I, I, I}, {RUN, OK, NO, NO, NO}, {6, 6, 3, 3, 3}, 5);
    f.trace("nav", 7, at(700), {{2, RUN}, {3, RUN}}, {0, 2, 3});
    f.w.close();
}

// sensors.mcap: what the viewer's panels draw, each schema's text in the file as rosbag2 writes it
constexpr const char* kSep = "================================================================================\n";
const std::string kHeaderDeps = std::string(kSep) +
                                "MSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n" + kSep +
                                "MSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";
const std::string kImageDef =
    "std_msgs/Header header\nuint32 height\nuint32 width\nstring encoding\nuint8 is_bigendian\n"
    "uint32 step\nuint8[] data\n" +
    kHeaderDeps;
const std::string kCompressedDef = "std_msgs/Header header\nstring format\nuint8[] data\n" + kHeaderDeps;
const std::string kCloudDef =
    "std_msgs/Header header\nuint32 height\nuint32 width\nsensor_msgs/PointField[] fields\n"
    "bool is_bigendian\nuint32 point_step\nuint32 row_step\nuint8[] data\nbool is_dense\n" +
    kHeaderDeps + kSep +
    "MSG: sensor_msgs/PointField\nuint8 INT8=1\nuint8 UINT8=2\nuint8 INT16=3\nuint8 UINT16=4\n"
    "uint8 INT32=5\nuint8 UINT32=6\nuint8 FLOAT32=7\nuint8 FLOAT64=8\nstring name\nuint32 offset\n"
    "uint8 datatype\nuint32 count\n";
const std::string kPoseDef =
    "std_msgs/Header header\ngeometry_msgs/PoseWithCovariance pose\n" + kHeaderDeps + kSep +
    "MSG: geometry_msgs/PoseWithCovariance\ngeometry_msgs/Pose pose\nfloat64[36] covariance\n" + kSep +
    "MSG: geometry_msgs/Pose\ngeometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n" + kSep +
    "MSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n" + kSep +
    "MSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

// A 4x2 RGB png: red 0, 60, 120, 180 across, green 0 then 120 down, blue 200
const std::uint8_t kPng[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
                             0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xf0,
                             0xca, 0xea, 0x34, 0x00, 0x00, 0x00, 0x1f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x05, 0xc1,
                             0x01, 0x01, 0x00, 0x00, 0x08, 0x83, 0x30, 0x82, 0x19, 0x8c, 0x60, 0x0f, 0x41, 0x2c, 0x37,
                             0xa0, 0x23, 0x69, 0x04, 0x76, 0xa6, 0xcd, 0x1e, 0x77, 0xa2, 0x0a, 0xf1, 0x50, 0x6e, 0x51,
                             0xb2, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

// Little-endian CDR, aligned from the body's start (after the 4-byte encapsulation header)
struct Cdr {
    std::vector<std::uint8_t> o{0, 1, 0, 0};
    void align(std::size_t n) {
        while ((o.size() - 4) % n) o.push_back(0);
    }
    template <class T>
    Cdr& num(T v) {
        align(sizeof(T));
        const auto* b = reinterpret_cast<const std::uint8_t*>(&v);
        o.insert(o.end(), b, b + sizeof(T));
        return *this;
    }
    Cdr& str(const std::string& s) {
        num(static_cast<std::uint32_t>(s.size() + 1));
        o.insert(o.end(), s.begin(), s.end());
        o.push_back(0);
        return *this;
    }
    Cdr& bytes(const std::vector<std::uint8_t>& b) {
        num(static_cast<std::uint32_t>(b.size()));
        o.insert(o.end(), b.begin(), b.end());
        return *this;
    }
    Cdr& header(std::int64_t stamp, const std::string& frame) {
        num(static_cast<std::int32_t>(stamp / 1000000000)).num(static_cast<std::uint32_t>(stamp % 1000000000));
        return str(frame);
    }
};

template <class T>
void put_le(std::vector<std::uint8_t>& o, T v) {
    const auto* b = reinterpret_cast<const std::uint8_t*>(&v);
    o.insert(o.end(), b, b + sizeof(T));
}

void write_sensors(const std::string& path) {
    mcap::McapWriter w;
    mcap::McapWriterOptions opt("ros2");
    opt.compression = mcap::Compression::Zstd;
    if (!w.open(path, opt).ok()) throw std::runtime_error("cannot write " + path);
    // The graph it ran: the viewer finds the project's layout file next to it
    const std::string graph = "version: 1\nboxes:\n  sense: { blocks: [cam, lidar] }\n";
    mcap::Attachment att;
    att.name = "graph/sensors.graph.yaml";
    att.mediaType = "application/yaml";
    att.logTime = att.createTime = 0;
    att.data = reinterpret_cast<const std::byte*>(graph.data());
    att.dataSize = graph.size();
    (void)w.write(att);
    std::map<std::string, mcap::ChannelId> chans;
    std::uint32_t seq = 0;
    auto channel = [&](const std::string& topic, const std::string& type, const std::string& enc,
                       const std::string& schema_enc, const std::string& def) {
        mcap::Schema sc(type, schema_enc, def);
        w.addSchema(sc);
        mcap::Channel ch(topic, enc, sc.id);
        w.addChannel(ch);
        chans[topic] = ch.id;
    };
    auto put = [&](const std::string& topic, std::int64_t t, const std::vector<std::uint8_t>& data) {
        mcap::Message m;
        m.channelId = chans.at(topic);
        m.sequence = ++seq;
        m.logTime = m.publishTime = static_cast<mcap::Timestamp>(t);
        m.data = reinterpret_cast<const std::byte*>(data.data());
        m.dataSize = data.size();
        (void)w.write(m);
    };
    channel("/cam/rgb", "sensor_msgs/msg/Image", "cdr", "ros2msg", kImageDef);
    channel("/cam/depth", "sensor_msgs/msg/Image", "cdr", "ros2msg", kImageDef);
    channel("/cam/png", "sensor_msgs/msg/CompressedImage", "cdr", "ros2msg", kCompressedDef);
    channel("/lidar/points", "sensor_msgs/msg/PointCloud2", "cdr", "ros2msg", kCloudDef);
    channel("/lidar/points64", "sensor_msgs/msg/PointCloud2", "cdr", "ros2msg", kCloudDef);
    channel("/pose", "geometry_msgs/msg/PoseWithCovarianceStamped", "cdr", "ros2msg", kPoseDef);
    channel("/stats", "fw/stats", "json", "jsonschema", "");
    channel("/odd", "odd_msgs/msg/Thing", "cdr", "ros2msg", "");  // no definition in the file
    auto at = [](int ms) { return kT0 + ms * kMs; };
    for (int k = 0; k < 2; k++) {
        const std::int64_t t = at(500 * k);
        // rgb8 4x3: red rises across, green down, blue is the frame's number
        std::vector<std::uint8_t> rgb;
        for (int y = 0; y < 3; y++)
            for (int x = 0; x < 4; x++)
                rgb.insert(rgb.end(), {std::uint8_t(x * 80), std::uint8_t(y * 100), std::uint8_t(k * 255)});
        put("/cam/rgb", t,
            Cdr()
                .header(t, "cam")
                .num<std::uint32_t>(3)
                .num<std::uint32_t>(4)
                .str("rgb8")
                .num<std::uint8_t>(0)
                .num<std::uint32_t>(12)
                .bytes(rgb)
                .o);
        // mono16 4x3: 1000 .. 1000 + 11 * 100 (k = 1: doubled)
        std::vector<std::uint8_t> depth;
        for (int i = 0; i < 12; i++) put_le<std::uint16_t>(depth, std::uint16_t((1000 + i * 100) * (k + 1)));
        put("/cam/depth", t,
            Cdr()
                .header(t, "cam")
                .num<std::uint32_t>(3)
                .num<std::uint32_t>(4)
                .str("mono16")
                .num<std::uint8_t>(0)
                .num<std::uint32_t>(8)
                .bytes(depth)
                .o);
        put("/cam/png", t, Cdr().header(t, "cam").str("png").bytes({std::begin(kPng), std::end(kPng)}).o);
        // Clouds of 10 * (k + 1) points on a line, intensity = the point's number
        for (int wide : {4, 8}) {
            const int n = 10 * (k + 1);
            std::vector<std::uint8_t> data;
            for (int i = 0; i < n; i++) {
                if (wide == 4) {
                    put_le<float>(data, float(i)), put_le<float>(data, float(i) * 0.5f), put_le<float>(data, 1.0f);
                } else {
                    put_le<double>(data, double(i)), put_le<double>(data, double(i) * 0.5), put_le<double>(data, 1.0);
                }
                put_le<float>(data, float(i));
            }
            Cdr c;
            c.header(t, "lidar").num<std::uint32_t>(1).num<std::uint32_t>(n).num<std::uint32_t>(4);
            const std::uint8_t type = wide == 4 ? 7 : 8;
            int off = 0;
            for (const char* f : {"x", "y", "z"}) {
                c.str(f).num<std::uint32_t>(off).num<std::uint8_t>(type).num<std::uint32_t>(1);
                off += wide;
            }
            c.str("intensity").num<std::uint32_t>(off).num<std::uint8_t>(7).num<std::uint32_t>(1);
            const std::uint32_t step = off + 4;
            c.num<std::uint8_t>(0).num<std::uint32_t>(step).num<std::uint32_t>(step * n).bytes(data).num<std::uint8_t>(
                1);
            put(wide == 4 ? "/lidar/points" : "/lidar/points64", t, c.o);
        }
    }
    // /pose at 20 Hz for 1 s: x = i / 10, covariance[0] = i, covariance[35] = -i
    for (int i = 0; i <= 20; i++) {
        const std::int64_t t = at(50 * i);
        Cdr c;
        c.header(t, "map").num(i / 10.0).num(0.5).num(0.0).num(0.0).num(0.0).num(0.0).num(1.0);
        for (int j = 0; j < 36; j++) c.num(j == 0 ? double(i) : j == 35 ? -double(i) : 0.0);
        put("/pose", t, c.o);
    }
    for (int i = 0; i <= 10; i++) {
        const std::string j = "{\"box\":\"main\",\"cpu\":" + std::to_string(i * 5) +
                              ",\"blocks\":{\"nav\":{\"ticks\":" + std::to_string(i * 10) + "}}}";
        put("/stats", at(100 * i), {j.begin(), j.end()});
    }
    put("/odd", at(0), {0, 1, 0, 0, 1, 0, 0, 0});
    w.close();
}

// What fw bt trace --json prints
std::string bt_trace_json(const std::string& file, std::optional<double> at) {
    std::vector<std::string> args{file, "--json"};
    if (at) {
        char b[32];
        std::snprintf(b, sizeof b, "%g", *at);
        args.insert(args.end(), {"--at", b});
    }
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    std::fflush(stdout);
    const fs::path out = fs::temp_directory_path() / ("fw_gen_fixture_" + std::to_string(::getpid()));
    const int saved = ::dup(1);
    const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ::dup2(fd, 1);
    ::close(fd);
    const int code = fw::rec::bt_trace_command(static_cast<int>(argv.size()), argv.data());
    std::fflush(stdout);
    ::dup2(saved, 1);
    ::close(saved);
    std::string text = read_text(out);
    fs::remove(out);
    if (code != 0) throw std::runtime_error("fw bt trace failed on " + file);
    while (!text.empty() && text.back() == '\n') text.pop_back();
    return text;
}

std::string expected(const fs::path& dir) {
    const std::vector<std::optional<double>> times{std::nullopt, 0,    0.05, 0.1, 0.25, 0.3, 0.35, 0.65, 0.75,
                                                   0.8,          0.85, 1.4,  1.5, 1.55, 1.6, 1.65, 5};
    std::string o = "[\n";
    bool first = true;
    for (const char* name : {"front.mcap", "front.mcap.partial", "replay.mcap"})
        for (const auto& t : times) {
            char at[32] = "null";
            if (t) std::snprintf(at, sizeof at, "%g", *t);
            o += std::string(first ? "" : ",\n") + "{\"file\":\"" + name + "\",\"at\":" + at +
                 ",\"trees\":" + bt_trace_json((dir / name).string(), t) + "}";
            first = false;
        }
    return o + "\n]\n";
}

// Every file of the fixture, written into dir
void generate(const fs::path& dir, const std::string& msgs) {
    fs::create_directories(dir);
    const fs::path full = dir / "front.mcap";
    write_fixture(full.string(), msgs);
    // The cut-off copy: the summary and the last chunks gone, the tail of one chunk with them
    const std::string bytes = read_text(full);
    std::ofstream(dir / "front.mcap.partial", std::ios::binary) << bytes.substr(0, bytes.size() * 55 / 100);
    write_replay((dir / "replay.mcap").string(), msgs);
    write_sensors((dir / "sensors.mcap").string());
    std::ofstream(dir / "replay_root.tree.yaml", std::ios::binary) << kReplayRoot;
    std::ofstream(dir / "replay_sub.tree.yaml", std::ios::binary) << kReplaySub;
    std::ofstream(dir / "expected.json", std::ios::binary) << expected(dir);
}

// What a recording holds, in its order, decompressed: zstd of another version (Linux and macOS) writes other bytes
// for the same records, so the files themselves are not compared; the offsets in its indexes are left out with them
std::string contents(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    mcap::FileStreamReader src(in);
    mcap::TypedRecordReader r(src, sizeof(mcap::Magic));
    std::ostringstream o;
    auto bytes = [&](const void* p, std::size_t n) {
        o.write(static_cast<const char*>(p), static_cast<std::streamsize>(n));
    };
    r.onHeader = [&](const mcap::Header& h, mcap::ByteOffset) {
        o << "header " << h.profile << "|" << h.library << "\n";
    };
    r.onSchema = [&](const mcap::SchemaPtr sc, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        o << "schema " << sc->id << " " << sc->name << " " << sc->encoding << " " << sc->data.size() << "\n";
        bytes(sc->data.data(), sc->data.size());
    };
    r.onChannel = [&](const mcap::ChannelPtr c, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        o << "channel " << c->id << " " << c->topic << " " << c->schemaId << " " << c->messageEncoding;
        for (const auto& [k, v] : c->metadata) o << " " << k << "=" << v;
        o << "\n";
    };
    r.onMessage = [&](const mcap::Message& m, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        o << "message " << m.channelId << " " << m.sequence << " " << m.logTime << " " << m.publishTime << " "
          << m.dataSize << "\n";
        bytes(m.data, m.dataSize);
    };
    r.onAttachment = [&](const mcap::Attachment& a, mcap::ByteOffset) {
        o << "attachment " << a.name << " " << a.mediaType << " " << a.logTime << " " << a.createTime << " "
          << a.dataSize << "\n";
        bytes(a.data, a.dataSize);
    };
    r.onMetadata = [&](const mcap::Metadata& m, mcap::ByteOffset) {
        o << "metadata " << m.name;
        for (const auto& [k, v] : m.metadata) o << " " << k << "=" << v;
        o << "\n";
    };
    r.onStatistics = [&](const mcap::Statistics& st, mcap::ByteOffset) {
        o << "statistics " << st.messageCount << " " << st.schemaCount << " " << st.channelCount << " "
          << st.attachmentCount << " " << st.metadataCount << " " << st.messageStartTime << " " << st.messageEndTime
          << "\n";
    };
    while (r.next()) {}
    if (!r.status().ok()) throw std::runtime_error("cannot read " + file.string() + ": " + r.status().message);
    return o.str();
}

// The committed file against the one written now: the same content; the cut-off copy is the committed recording's
// first 55 %, as written
bool same(const fs::path& committed_dir, const fs::path& fresh_dir, const std::string& f) {
    const fs::path a = committed_dir / f;
    if (!fs::exists(a)) return false;
    if (f == "front.mcap.partial") {
        const std::string full = read_text(committed_dir / "front.mcap");
        return read_text(a) == full.substr(0, full.size() * 55 / 100);
    }
    if (fs::path(f).extension() == ".mcap") return contents(a) == contents(fresh_dir / f);
    return read_text(a) == read_text(fresh_dir / f);
}

const char* const kFixtureFiles[] = {"front.mcap",   "front.mcap.partial",    "replay.mcap",
                                     "sensors.mcap", "replay_root.tree.yaml", "replay_sub.tree.yaml",
                                     "expected.json"};

}  // namespace

int main(int argc, char** argv) {
    const bool check = argc == 4 && std::string(argv[1]) == "--check";
    if (argc != 3 && !check) {
        std::fprintf(stderr, "usage: gen_viewer_fixture [--check] <fw_msgs/msg dir> <out dir>\n");
        return 2;
    }
    const std::string msgs = argv[check ? 2 : 1];
    const fs::path dir = argv[check ? 3 : 2];
    try {
        if (check) {
            // The committed recording, read by today's fw bt trace
            const std::string want = read_text(dir / "expected.json"), got = expected(dir);
            if (want != got) {
                std::fprintf(stderr,
                             "fw/viewer/test/fixtures/expected.json is not what fw bt trace says of the fixture "
                             "now; regenerate it with gen_viewer_fixture and check the difference:\n%s\n",
                             got.c_str());
                return 1;
            }
            // The committed files hold what the generator writes today (a message definition changed, the
            // generator changed), so a fixture nobody regenerated shows here
            const fs::path fresh = fs::temp_directory_path() / ("fw_viewer_fixture_" + std::to_string(::getpid()));
            generate(fresh, msgs);
            std::vector<std::string> stale;
            for (const char* f : kFixtureFiles)
                if (!same(dir, fresh, f)) stale.emplace_back(f);
            fs::remove_all(fresh);
            if (!stale.empty()) {
                std::string list;
                for (const auto& f : stale) list += " " + f;
                std::fprintf(stderr,
                             "fw/viewer/test/fixtures is not what gen_viewer_fixture writes now:%s; regenerate it "
                             "(gen_viewer_fixture <fw_msgs/msg dir> fw/viewer/test/fixtures) and check the "
                             "difference\n",
                             list.c_str());
                return 1;
            }
            std::printf("fixture: up to date, and expected.json agrees with fw bt trace\n");
            return 0;
        }
        generate(dir, msgs);
        std::printf(
            "wrote %s: front.mcap, front.mcap.partial, replay.mcap, sensors.mcap, the tree files, expected.json\n",
            dir.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "gen_viewer_fixture: %s\n", e.what());
        return 1;
    }
    return 0;
}
