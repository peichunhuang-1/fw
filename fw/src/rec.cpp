// fw rec and fw bt trace: recordings read from the mcap files alone (self-describing)

#include "rec.hpp"

#include <limits>
#include <charconv>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <unordered_map>

#include <mcap/internal.hpp>
#include <mcap/mcap.hpp>

#include "fw/bt_msgs.hpp"
#include "fw/descriptor.hpp"
#include "fw/runtime_dir.hpp"
#include "fw/sim_protocol.hpp"
#include "cli_usage.hpp"
#include "mcap_channels.hpp"
#include "sha256.hpp"
#include "text.hpp"
#include "write_text.hpp"

namespace fw::rec {
namespace fs = std::filesystem;
using bt::Status;

namespace {

using internal::bad_argument;
using internal::bad_usage;
using internal::ends_with;
using internal::json_string;
using internal::read_text;
using internal::starts_with;

struct FileCloser {
    void operator()(std::FILE* f) const {
        if (f) std::fclose(f);
    }
};

std::string attachment_data(const mcap::Attachment& a) {
    return std::string(reinterpret_cast<const char*>(a.data), a.dataSize);
}

}  // namespace

// ---- one file ----

FileInfo read_file(const std::string& path, bool with_attachments) {
    FileInfo fi;
    fi.path = path;
    fi.partial = ends_with(path, ".partial");
    std::error_code ec;
    fi.size = fs::file_size(path, ec);
    if (fi.partial) fi.recording = locked(path);
    std::unique_ptr<std::FILE, FileCloser> f(std::fopen(path.c_str(), "rb"));
    if (!f) {
        fi.error = std::string("cannot open: ") + std::strerror(errno);
        return fi;
    }
    mcap::FileReader r(f.get());
    auto take_metadata = [&](const mcap::Record& rec) {
        mcap::Metadata m;
        if (mcap::McapReader::ParseMetadata(rec, &m).ok() && m.name == "fw_run")
            for (const auto& [k, v] : m.metadata) fi.run[k] = v;
    };
    auto take_attachment = [&](const mcap::Record& rec) {
        mcap::Attachment a;
        if (!mcap::McapReader::ParseAttachment(rec, &a).ok()) return;
        fi.attachments.push_back({a.name, with_attachments ? attachment_data(a) : std::string()});
    };
    mcap::Footer footer;
    const std::uint64_t size = r.size();
    if (!fi.partial && size >= mcap::internal::MinHeaderLength + mcap::internal::FooterLength &&
        mcap::McapReader::ReadFooter(r, size - mcap::internal::FooterLength, &footer).ok() && footer.summaryStart) {
        const std::uint64_t end = footer.summaryOffsetStart ? footer.summaryOffsetStart
                                                            : size - mcap::internal::FooterLength;
        std::unordered_map<mcap::ChannelId, std::string> topics;
        std::optional<mcap::Statistics> stats;
        std::vector<mcap::MetadataIndex> metas;
        std::vector<mcap::AttachmentIndex> atts;
        for (std::uint64_t off = footer.summaryStart; off < end;) {
            mcap::Record rec;
            if (!mcap::McapReader::ReadRecord(r, off, &rec).ok()) break;
            switch (rec.opcode) {
                case mcap::OpCode::Channel: {
                    mcap::Channel c;
                    if (mcap::McapReader::ParseChannel(rec, &c).ok()) topics[c.id] = c.topic;
                    break;
                }
                case mcap::OpCode::Statistics: {
                    mcap::Statistics s;
                    if (mcap::McapReader::ParseStatistics(rec, &s).ok()) stats = s;
                    break;
                }
                case mcap::OpCode::MetadataIndex: {
                    mcap::MetadataIndex m;
                    if (mcap::McapReader::ParseMetadataIndex(rec, &m).ok()) metas.push_back(m);
                    break;
                }
                case mcap::OpCode::AttachmentIndex: {
                    mcap::AttachmentIndex a;
                    if (mcap::McapReader::ParseAttachmentIndex(rec, &a).ok()) atts.push_back(a);
                    break;
                }
                default: break;
            }
            off += rec.recordSize();
        }
        for (const auto& m : metas) {
            mcap::Record rec;
            if (m.name == "fw_run" && mcap::McapReader::ReadRecord(r, m.offset, &rec).ok()) take_metadata(rec);
        }
        for (const auto& a : atts) {
            if (!with_attachments) {
                fi.attachments.push_back({a.name, {}});
                continue;
            }
            mcap::Record rec;
            if (mcap::McapReader::ReadRecord(r, a.offset, &rec).ok()) take_attachment(rec);
        }
        if (stats) {
            fi.summary = true;
            fi.start_ns = stats->messageStartTime;
            fi.end_ns = stats->messageEndTime;
            fi.messages = stats->messageCount;
            for (const auto& [id, n] : stats->channelMessageCounts) {
                auto t = topics.find(id);
                fi.channels[t == topics.end() ? "#" + std::to_string(id) : t->second] += n;
            }
        }
        return fi;
    }
    // No summary (a .partial, or a file cut short): the header, then the metadata and attachments the recorder writes
    // before any message
    for (std::uint64_t off = sizeof(mcap::Magic); off < size;) {
        mcap::Record rec;
        if (!mcap::McapReader::ReadRecord(r, off, &rec).ok()) break;
        if (rec.opcode == mcap::OpCode::Metadata) take_metadata(rec);
        else if (rec.opcode == mcap::OpCode::Attachment) take_attachment(rec);
        else if (rec.opcode != mcap::OpCode::Header) break;
        off += rec.recordSize();
    }
    return fi;
}

std::vector<Topic> topics_of(const std::string& path, std::string* error) {
    mcap::McapReader r;
    // Without a summary the whole file is read, as an mcap driver does
    auto st = r.open(path);
    if (st.ok()) st = r.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan);
    if (!st.ok()) {
        *error = st.message;
        return {};
    }
    // By topic and type: a file may have two channels of one
    std::map<std::pair<std::string, std::string>, Topic> found;
    for (const auto& [id, c] : r.channels()) {
        const auto schema = r.schema(c->schemaId);
        Topic& t = found[{c->topic, schema ? schema->name : std::string()}];
        t.topic = c->topic;
        t.type = schema ? schema->name : std::string();
        t.envelope = t.type == "fw_msgs/msg/Envelope";
        if (t.unplayable.empty()) t.unplayable = internal::unplayable(*c, t.type);
        if (const auto& stats = r.statistics()) {
            const auto n = stats->channelMessageCounts.find(id);
            if (n != stats->channelMessageCounts.end()) t.messages += n->second;
        }
    }
    std::vector<Topic> out;
    for (auto& [key, t] : found) out.push_back(std::move(t));
    return out;
}

bool locked(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool held = ::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(fd);
    return held;
}

// ---- recover ----

Recovered recover(const std::string& partial) {
    Recovered res;
    if (!ends_with(partial, ".partial")) {
        res.error = partial + " is not a .partial file";
        return res;
    }
    res.out = partial.substr(0, partial.size() - std::string(".partial").size());
    std::error_code ec;
    if (fs::exists(res.out, ec)) {
        res.error = res.out + " already exists";
        return res;
    }
    // Held for the whole recovery: no writer is still at it, and no second recover runs alongside
    const int fd = ::open(partial.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        res.error = "cannot open " + partial + ": " + std::strerror(errno);
        return res;
    }
    struct Fd {
        int fd;
        ~Fd() { ::close(fd); }
    } hold{fd};
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        res.error = partial + " is still being recorded";
        return res;
    }
    std::unique_ptr<std::FILE, FileCloser> f(std::fopen(partial.c_str(), "rb"));
    if (!f) {
        res.error = "cannot open " + partial + ": " + std::strerror(errno);
        return res;
    }
    mcap::FileReader r(f.get());
    const std::string tmp = res.out + ".recovering";
    mcap::McapWriter w;
    mcap::McapWriterOptions opts("ros2");
    opts.compression = mcap::Compression::Zstd;
    if (const auto st = w.open(tmp, opts); !st.ok()) {
        res.error = "cannot create " + tmp + ": " + st.message;
        return res;
    }
    std::unordered_map<mcap::SchemaId, mcap::SchemaId> schemas{{0, 0}};
    std::unordered_map<mcap::ChannelId, mcap::ChannelId> channels;
    std::string werr;
    auto check = [&](const mcap::Status& st) {
        if (!st.ok() && werr.empty()) werr = st.message;
    };
    mcap::TypedRecordReader tr(r, sizeof(mcap::Magic));
    tr.onSchema = [&](const mcap::SchemaPtr s, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        if (schemas.count(s->id)) return;  // every chunk repeats the ones it uses
        mcap::Schema n(s->name, s->encoding, s->data);
        w.addSchema(n);
        schemas[s->id] = n.id;
    };
    tr.onChannel = [&](const mcap::ChannelPtr c, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        if (channels.count(c->id)) return;
        auto s = schemas.find(c->schemaId);
        mcap::Channel n(c->topic, c->messageEncoding, s == schemas.end() ? 0 : s->second, c->metadata);
        w.addChannel(n);
        channels[c->id] = n.id;
    };
    tr.onMessage = [&](const mcap::Message& m, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        auto c = channels.find(m.channelId);
        if (c == channels.end()) return;
        mcap::Message n = m;
        n.channelId = c->second;
        check(w.write(n));
        ++res.messages;
    };
    tr.onMetadata = [&](const mcap::Metadata& m, mcap::ByteOffset) {
        mcap::Metadata n = m;
        check(w.write(n));
    };
    tr.onAttachment = [&](const mcap::Attachment& a, mcap::ByteOffset) {
        mcap::Attachment n = a;
        check(w.write(n));
    };
    std::uint64_t good = sizeof(mcap::Magic);
    while (tr.next()) {
        if (!tr.status().ok()) break;
        good = tr.offset();
    }
    w.close();
    if (!werr.empty()) {
        fs::remove(tmp, ec);
        res.error = "cannot write " + tmp + ": " + werr;
        return res;
    }
    res.dropped_bytes = r.size() > good ? r.size() - good : 0;
    fs::rename(tmp, res.out, ec);
    if (ec) {
        fs::remove(tmp, ec);
        res.error = "cannot rename to " + res.out;
        return res;
    }
    fs::remove(partial, ec);
    return res;
}

// ---- fw bt trace ----

namespace {

struct Event {
    enum class Kind { info, trace, checkpoint } kind = Kind::info;
    std::int64_t stamp = 0;
    std::shared_ptr<void> msg;
};

template <class T>
const T& as(const Event& e) {
    return *static_cast<const T*>(e.msg.get());
}

bool same_state(const TreeState& s, const BtCheckpoint& c) {
    return s.status == c.status && s.result == c.result && s.last_tick == c.last_tick && s.root_since == c.root_since;
}

void apply(TreeState& s, const BtCheckpoint& c) {
    // Sent at the end of the tick just applied: what that tick ticked stays shown
    if (!s.known || c.tick_seq != s.tick_seq || s.ticked.size() != c.status.size())
        s.ticked.assign(c.status.size(), false);
    s.tick_seq = c.tick_seq;
    s.stamp_ns = c.stamp.ns;
    s.status = c.status;
    s.result = c.result;
    s.last_tick = c.last_tick;
    s.root_since = c.root_since;
    s.known = true;
    s.gap_after = 0;
}

// The executor's rules (bt_exec.cpp): a ticked node returned the last non-IDLE status it was set to in the tick, a
// SKIPPED entry meaning it returned SKIPPED (its status unchanged); without one it returned the status it had
// (RUNNING again, say)
bool apply(TreeState& s, const BtTrace& t) {
    const std::size_t n = s.status.size();
    for (auto i : t.node)
        if (i >= n) return false;
    for (auto i : t.ticked)
        if (i >= n) return false;
    if (t.node.size() != t.status.size()) return false;
    const std::vector<Status> before = s.status;
    std::unordered_map<std::uint32_t, Status> set;
    for (std::size_t k = 0; k < t.node.size(); ++k) {
        if (t.status[k] != Status::SKIPPED) s.status[t.node[k]] = t.status[k];
        if (t.status[k] != Status::IDLE) set[t.node[k]] = t.status[k];
    }
    s.ticked.assign(n, false);
    for (auto i : t.ticked) {
        s.ticked[i] = true;
        s.last_tick[i] = t.tick_seq;
        auto it = set.find(i);
        s.result[i] = it != set.end() ? it->second : before[i];
    }
    if (n && s.status[0] == Status::RUNNING) {
        if (!s.root_since) s.root_since = t.tick_seq;
    } else {
        s.root_since = 0;
    }
    s.tick_seq = t.tick_seq;
    s.stamp_ns = t.stamp.ns;
    return true;
}

TreeState replay(const std::vector<Event>& ev, std::optional<double> at) {
    TreeState s;
    bool origin = false;
    for (const auto& e : ev)
        if (e.kind == Event::Kind::trace) {
            s.origin_ns = e.stamp;
            origin = true;
            break;
        }
    if (!origin)
        for (const auto& e : ev)
            if (e.kind == Event::Kind::checkpoint) {
                s.origin_ns = e.stamp;
                break;
            }
    // Segments: each activate starts one; what came before the first (a tap opened while running) is one too
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < ev.size(); ++i)
        if (ev[i].kind == Event::Kind::checkpoint && as<BtCheckpoint>(ev[i]).reason == BtCheckpoint::Reason::activate)
            starts.push_back(i);
    if (starts.empty() || starts[0] != 0) {
        bool before = false;  // anything but tree info before the first activate
        for (std::size_t i = 0; i < (starts.empty() ? ev.size() : starts[0]); ++i)
            if (ev[i].kind != Event::Kind::info) before = true;
        if (before || starts.empty()) starts.insert(starts.begin(), 0);
    }
    s.segments = static_cast<int>(starts.size());
    auto first_stamp = [&](std::size_t k) {
        const std::size_t end = k + 1 < starts.size() ? starts[k + 1] : ev.size();
        for (std::size_t i = starts[k]; i < end; ++i)
            if (ev[i].kind == Event::Kind::trace) return ev[i].stamp;
        for (std::size_t i = starts[k]; i < end; ++i)
            if (ev[i].kind == Event::Kind::checkpoint) return ev[i].stamp;
        return ev[starts[k]].stamp;
    };
    const std::int64_t target = at ? s.origin_ns + static_cast<std::int64_t>(*at * 1e9) : INT64_MAX;
    std::size_t seg = 0;
    for (std::size_t k = 0; k < starts.size(); ++k)
        if (!at || first_stamp(k) <= target) seg = k;
    s.segment = static_cast<int>(seg) + 1;
    const std::size_t begin = starts.empty() ? 0 : starts[seg];
    const std::size_t end = seg + 1 < starts.size() ? starts[seg + 1] : ev.size();
    std::size_t stop = end;
    for (std::size_t i = begin; i < end; ++i) {
        const auto& e = ev[i];
        if (e.kind == Event::Kind::checkpoint) {
            const auto& c = as<BtCheckpoint>(e);
            if (s.known && c.reason != BtCheckpoint::Reason::activate && c.tick_seq == s.tick_seq) {
                ++s.checked;
                if (!same_state(s, c)) ++s.mismatched;
            }
            apply(s, c);
        } else if (e.kind == Event::Kind::trace) {
            const auto& t = as<BtTrace>(e);
            if (t.stamp.ns > target) {
                stop = i;
                break;
            }
            if (s.known && t.tick_seq != s.tick_seq && t.tick_seq != s.tick_seq + 1) {
                s.known = false;  // a trace is missing: wait for the next checkpoint
                s.gap_after = s.tick_seq;
            }
            if (!s.known || !apply(s, t)) {
                if (s.known) s.gap_after = s.tick_seq;
                s.known = false;
                s.tick_seq = t.tick_seq;
                s.stamp_ns = t.stamp.ns;
            }
        }
    }
    // The tree: the last _tree_info before where the replay stopped (or the first, recorded later)
    const Event* info = nullptr;
    for (std::size_t i = 0; i < ev.size(); ++i)
        if (ev[i].kind == Event::Kind::info && (i < stop || !info)) info = &ev[i];
    if (info) {
        const auto& ti = as<BtTreeInfo>(*info);
        s.tree = ti.tree;
        s.tree_sha256 = ti.sha256;
        s.path = ti.path;
        s.kind = ti.kind;
        s.parent = ti.parent;
    }
    return s;
}

}  // namespace

std::vector<TreeState> trace_at(const std::string& path, const std::string& block, std::optional<double> at,
                                std::string* error) {
    std::unique_ptr<std::FILE, FileCloser> f(std::fopen(path.c_str(), "rb"));
    if (!f) {
        if (error) *error = "cannot open " + path + ": " + std::strerror(errno);
        return {};
    }
    mcap::FileReader r(f.get());
    struct Ch {
        std::string key, box, block;
        Event::Kind kind;
        const WireCodec* codec;
    };
    std::unordered_map<mcap::ChannelId, Ch> chans;
    std::map<std::string, std::vector<Event>> events;  // by box/block
    std::map<std::string, std::pair<std::string, std::string>> names;
    std::string err;
    mcap::TypedRecordReader tr(r, sizeof(mcap::Magic));
    tr.onChannel = [&](const mcap::ChannelPtr c, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        if (chans.count(c->id)) return;
        auto meta = [&](const char* k) {
            auto it = c->metadata.find(k);
            return it == c->metadata.end() ? std::string() : it->second;
        };
        Ch ch;
        if (ends_with(c->topic, "/_trace")) ch.kind = Event::Kind::trace, ch.codec = detail::bt_trace_codec();
        else if (ends_with(c->topic, "/_checkpoint"))
            ch.kind = Event::Kind::checkpoint, ch.codec = detail::bt_checkpoint_codec();
        else if (ends_with(c->topic, "/_tree_info"))
            ch.kind = Event::Kind::info, ch.codec = detail::bt_tree_info_codec();
        else return;
        ch.box = meta("fw_box");
        ch.block = meta("fw_block");
        if (ch.block.empty()) {  // /fw/tap/<box>/<block>/_x
            const auto slash = c->topic.rfind('/');
            const auto prev = c->topic.rfind('/', slash - 1);
            ch.block = c->topic.substr(prev + 1, slash - prev - 1);
        }
        if (!block.empty() && ch.block != block) return;
        ch.key = ch.box + "/" + ch.block;
        names[ch.key] = {ch.box, ch.block};
        chans[c->id] = ch;
    };
    tr.onMessage = [&](const mcap::Message& m, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
        auto c = chans.find(m.channelId);
        if (c == chans.end()) return;
        Event e;
        e.kind = c->second.kind;
        try {
            e.msg = c->second.codec->from_cdr(reinterpret_cast<const std::uint8_t*>(m.data), m.dataSize, nullptr);
        } catch (const std::exception& x) {
            if (err.empty()) err = "cannot decode a message on " + c->second.key + ": " + x.what();
            return;
        }
        if (e.kind == Event::Kind::trace) e.stamp = as<BtTrace>(e).stamp.ns;
        else if (e.kind == Event::Kind::checkpoint) e.stamp = as<BtCheckpoint>(e).stamp.ns;
        else e.stamp = static_cast<std::int64_t>(m.publishTime);
        events[c->second.key].push_back(std::move(e));
    };
    while (tr.next())
        if (!tr.status().ok()) break;  // a cut-off tail: what came before it
    std::vector<TreeState> out;
    for (const auto& [key, ev] : events) {
        if (std::none_of(ev.begin(), ev.end(), [](const Event& e) { return e.kind != Event::Kind::info; })) continue;
        TreeState s = replay(ev, at);
        s.box = names[key].first;
        s.block = names[key].second;
        out.push_back(std::move(s));
    }
    if (error) {
        if (!err.empty()) *error = err;
        else if (out.empty())
            *error = block.empty() ? "no behavior tree trace in " + path +
                                         " (record one with taps: [{ trace: <block>, record: true }])"
                                   : "no trace of block '" + block + "' in " + path;
    }
    return out;
}

// ---- the commands ----

namespace {

const char* status_name(Status s) { return bt::to_string(s); }

std::string fmt_stamp(std::int64_t ns) {
    char b[48];
    const bool neg = ns < 0;
    const std::uint64_t a = neg ? static_cast<std::uint64_t>(-(ns + 1)) + 1 : static_cast<std::uint64_t>(ns);
    std::snprintf(b, sizeof b, "%s%llu.%09llu", neg ? "-" : "", static_cast<unsigned long long>(a / 1000000000ULL),
                  static_cast<unsigned long long>(a % 1000000000ULL));
    return b;
}

std::string fmt_size(std::uint64_t n) {
    char b[32];
    if (n < 1000) std::snprintf(b, sizeof b, "%llu B", static_cast<unsigned long long>(n));
    else if (n < 1000000) std::snprintf(b, sizeof b, "%.1f KB", n / 1e3);
    else if (n < 1000000000) std::snprintf(b, sizeof b, "%.1f MB", n / 1e6);
    else std::snprintf(b, sizeof b, "%.2f GB", n / 1e9);
    return b;
}

std::string fmt_length(double s) {
    char b[32];
    if (s < 60) std::snprintf(b, sizeof b, "%.1fs", s);
    else if (s < 3600) std::snprintf(b, sizeof b, "%dm%02ds", static_cast<int>(s) / 60, static_cast<int>(s) % 60);
    else std::snprintf(b, sizeof b, "%dh%02dm", static_cast<int>(s) / 3600, static_cast<int>(s) / 60 % 60);
    return b;
}

std::string fmt_time(std::int64_t epoch, bool seconds = false) {
    const std::time_t t = static_cast<std::time_t>(epoch);
    std::tm tm{};
    localtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof b, seconds ? "%Y-%m-%d %H:%M:%S" : "%Y-%m-%d %H:%M", &tm);
    return b;
}

std::string iso_time(std::int64_t epoch) {
    const std::time_t t = static_cast<std::time_t>(epoch);
    std::tm tm{};
    localtime_r(&t, &tm);
    char b[40];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S%z", &tm);
    return b;
}

std::size_t width(const std::string& s) {  // code points (for ×)
    std::size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

std::string pad(const std::string& s, std::size_t w) { return s + std::string(w > width(s) ? w - width(s) : 0, ' '); }

void print_table(const std::vector<std::vector<std::string>>& rows) {
    std::vector<std::size_t> w;
    for (const auto& r : rows)
        for (std::size_t i = 0; i < r.size(); ++i) {
            if (w.size() <= i) w.push_back(0);
            w[i] = std::max(w[i], width(r[i]));
        }
    for (const auto& r : rows) {
        std::string line;
        for (std::size_t i = 0; i < r.size(); ++i) line += i + 1 < r.size() ? pad(r[i], w[i] + 2) : r[i];
        while (!line.empty() && line.back() == ' ') line.pop_back();
        std::printf("%s\n", line.c_str());
    }
}

// A time: 2026-11-10, 2026-11-10T08:00[:SS] (local), or a duration back from now: 30m, 2h, 3d, 1w
std::optional<std::int64_t> parse_when(const std::string& s) {
    if (!s.empty() && std::isdigit(static_cast<unsigned char>(s[0]))) {
        std::size_t n = 0;
        while (n < s.size() && std::isdigit(static_cast<unsigned char>(s[n]))) ++n;
        if (n + 1 == s.size()) {
            long long v = 0;
            const char u = s[n];
            const long long mul = u == 's'   ? 1
                                  : u == 'm' ? 60
                                  : u == 'h' ? 3600
                                  : u == 'd' ? 86400
                                  : u == 'w' ? 604800
                                             : 0;
            const auto [end, ec] = std::from_chars(s.data(), s.data() + n, v);
            if (mul && (ec != std::errc() || v > std::numeric_limits<long long>::max() / mul))
                return std::nullopt;  // too far back
            if (mul) return static_cast<std::int64_t>(std::time(nullptr)) - v * mul;
        }
    }
    std::tm tm{};
    int y, mo, d, h = 0, mi = 0, se = 0;
    char tail = 0;
    const int k = std::sscanf(s.c_str(), "%d-%d-%d%c%d:%d:%d", &y, &mo, &d, &tail, &h, &mi, &se);
    if (k == 3 || ((k == 6 || k == 7) && tail == 'T')) {
        tm.tm_year = y - 1900;
        tm.tm_mon = mo - 1;
        tm.tm_mday = d;
        tm.tm_hour = h;
        tm.tm_min = mi;
        tm.tm_sec = se;
        tm.tm_isdst = -1;
        const std::time_t t = std::mktime(&tm);
        if (t != static_cast<std::time_t>(-1)) return static_cast<std::int64_t>(t);
    }
    return std::nullopt;
}

std::string graph_name(const std::string& file) {
    fs::path p = fs::path(file).filename();
    while (p.has_extension() && (p.extension() == ".yaml" || p.extension() == ".yml" || p.extension() == ".graph"))
        p = p.stem();
    return p.string();
}

struct Session {
    std::string id, dir;
    std::string location, kind;  // the runtime folder it is in, and which (Place::kind)
    std::int64_t start = 0;      // epoch seconds
    std::string graph, graph_file;
    std::vector<FileInfo> files;  // the recordings with fw_run
    std::uint64_t size = 0;       // every file in the folder
    std::string notes;
    bool recording = false, interrupted = false, changed = false;
};

// A runtime folder that may hold recordings: its out/runs has the sessions
struct Place {
    std::string root;
    std::string kind;  // project, env (FW_RUNTIME_DIR), installed (~/.local/share/fw/<pkg>), given (--runtime-dir)
    fs::path runs() const { return fs::path(root) / "out" / "runs"; }
};

struct Project {
    std::string root;  // empty: none (fw rec --runtime-dir or --all away from a project)
    std::vector<Place> places;
    fs::path graphs() const { return fs::path(root) / "graphs"; }
    std::string where() const {  // the places, for a message
        std::string w;
        for (const auto& pl : places) w += (w.empty() ? "" : ", ") + pl.runs().string();
        return w;
    }
};

// A recording outside any session, and the runtime folder it is in
struct Loose {
    FileInfo file;
    std::string location;
};

// The project's current copy of a recorded graph file (graph/<file name>): graphs/<file>, else the first of that
// name under graphs/
fs::path current_graph(const Project& p, const std::string& file) {
    std::error_code ec;
    fs::path direct = p.graphs() / file;
    if (fs::is_regular_file(direct, ec)) return direct;
    for (fs::recursive_directory_iterator it(p.graphs(), ec), e; !ec && it != e; it.increment(ec))
        if (it->is_regular_file(ec) && it->path().filename() == file) return it->path();
    return {};
}

// same / changed / missing for one attachment against the project
std::string compare(const Project& p, const FileInfo::Attachment& a) {
    if (p.root.empty()) return {};  // no project to compare with
    fs::path cur;
    if (a.name.rfind("graph/", 0) == 0) cur = current_graph(p, a.name.substr(6));
    else if (a.name.rfind("trees/", 0) == 0) cur = p.graphs() / a.name.substr(6);
    else return {};
    std::string text;
    if (cur.empty() || !read_text(cur, text)) return "missing";
    return internal::sha256_hex(text) == internal::sha256_hex(a.data) ? "same" : "changed";
}

std::int64_t mtime(const fs::path& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 ? static_cast<std::int64_t>(st.st_mtime) : 0;
}

std::int64_t session_time(const std::string& id, const fs::path& dir) {
    std::tm tm{};
    int y, mo, d, h, mi, s;
    if (id.size() >= 15 && std::sscanf(id.c_str(), "%4d%2d%2d-%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) == 6) {
        tm.tm_year = y - 1900;
        tm.tm_mon = mo - 1;
        tm.tm_mday = d;
        tm.tm_hour = h;
        tm.tm_min = mi;
        tm.tm_sec = s;
        tm.tm_isdst = -1;
        const std::time_t t = std::mktime(&tm);
        if (t != static_cast<std::time_t>(-1)) return t;
    }
    return mtime(dir);
}

bool is_mcap(const fs::path& p) {
    const std::string n = p.filename().string();
    return ends_with(n, ".mcap") || ends_with(n, ".mcap.partial");
}

Session load_session(const Project& p, const fs::path& dir, std::vector<FileInfo>* unsessioned) {
    Session s;
    s.id = dir.filename().string();
    s.dir = dir.string();
    s.start = session_time(s.id, dir);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), e; !ec && it != e; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        s.size += it->file_size(ec);
        if (it->path().parent_path() != dir || !is_mcap(it->path())) continue;
        FileInfo fi = read_file(it->path().string(), true);
        if (fi.run.empty()) {
            if (unsessioned) unsessioned->push_back(std::move(fi));
            continue;
        }
        for (const auto& a : fi.attachments) {
            if (a.name.rfind("graph/", 0) == 0 && s.graph_file.empty()) s.graph_file = a.name.substr(6);
            const std::string c = compare(p, a);
            if (c == "changed" || c == "missing") s.changed = true;
        }
        if (fi.recording) s.recording = true;
        else if (fi.partial) s.interrupted = true;
        s.files.push_back(std::move(fi));
    }
    std::sort(s.files.begin(), s.files.end(), [](const FileInfo& a, const FileInfo& b) { return a.path < b.path; });
    read_text(dir / "notes.md", s.notes);  // none: no notes
    if (!s.graph_file.empty()) s.graph = graph_name(s.graph_file);
    else {  // YYYYmmdd-HHMMSS_<graph>[-n]
        const auto u = s.id.find('_');
        s.graph = u == std::string::npos ? std::string() : s.id.substr(u + 1);
    }
    // What fw rec mv kept of the folder's first name: before the recordings and the name
    std::string kept;
    if (read_text(dir / "session.yaml", kept)) {
        std::istringstream in(kept);
        for (std::string l; std::getline(in, l);) {
            const auto c = l.find(": ");
            if (c == std::string::npos) continue;
            const std::string k = l.substr(0, c), v = l.substr(c + 2);
            if (k == "graph" && !v.empty()) s.graph = v;
            else if (k == "start" && !v.empty() && std::all_of(v.begin(), v.end(), [](char ch) {
                         return std::isdigit(static_cast<unsigned char>(ch));
                     }))
                s.start = std::stoll(v);
        }
    }
    return s;
}

// Every place's sessions, newest first; loose: the recordings outside them
std::vector<Session> sessions(const Project& p, std::vector<Loose>* loose) {
    std::vector<Session> out;
    for (const auto& place : p.places) {
        std::vector<FileInfo> files;
        std::vector<FileInfo>* unsessioned = loose ? &files : nullptr;
        std::error_code ec;
        for (fs::directory_iterator it(place.runs(), ec), e; !ec && it != e; it.increment(ec)) {
            if (!it->is_directory(ec)) {
                if (unsessioned && is_mcap(it->path())) unsessioned->push_back(read_file(it->path().string(), false));
                continue;
            }
            if (fs::is_empty(it->path(), ec)) continue;  // a launch that recorded nothing
            out.push_back(load_session(p, it->path(), unsessioned));
            out.back().location = place.root;
            out.back().kind = place.kind;
        }
        if (unsessioned) {  // out/ outside runs/
            const fs::path outdir = fs::path(place.root) / "out";
            for (fs::recursive_directory_iterator it(outdir, ec), e; !ec && it != e; it.increment(ec)) {
                if (it->path() == place.runs()) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (it->is_regular_file(ec) && is_mcap(it->path()))
                    unsessioned->push_back(read_file(it->path().string(), false));
            }
            for (auto& f : files) loose->push_back({std::move(f), place.root});
        }
    }
    std::sort(out.begin(), out.end(),
              [](const Session& a, const Session& b) { return a.start != b.start ? a.start > b.start : a.id > b.id; });
    return out;
}

std::string state_of(const Session& s) { return s.recording ? "recording" : s.interrupted ? "interrupted" : "done"; }
std::string state_of(const FileInfo& f) { return f.recording ? "recording" : f.partial ? "interrupted" : "done"; }

std::string first_line(const std::string& notes) {
    std::istringstream in(notes);
    std::string l;
    while (std::getline(in, l)) {
        if (l.rfind("- ", 0) == 0) {
            // - YYYY-mm-dd HH:MM <text>
            l = l.size() > 19 ? l.substr(19) : l.substr(2);
        }
        if (!l.empty()) return l;
    }
    return {};
}

std::string git_of(const Session& s) {
    for (const auto& f : s.files) {
        auto c = f.run.find("git_commit");
        if (c == f.run.end() || c->second.empty()) continue;
        auto d = f.run.find("git_dirty");
        return c->second.substr(0, 8) + (d != f.run.end() && d->second == "true" ? "*" : "");
    }
    return {};
}

std::map<std::string, int> boxes_of(const Session& s) {
    std::map<std::string, int> b;
    for (const auto& f : s.files) ++b[f.run.count("box") ? f.run.at("box") : "?"];
    return b;
}

std::pair<std::uint64_t, std::uint64_t> span_of(const Session& s) {
    std::uint64_t a = 0, b = 0;
    for (const auto& f : s.files)
        if (f.summary && f.messages) {
            if (!a || f.start_ns < a) a = f.start_ns;
            b = std::max<std::uint64_t>(b, f.end_ns);
        }
    return {a, b};
}

// A session by its full name or a unique prefix
// In every place: the same name in two places is told apart by --runtime-dir
std::optional<Session> find_session(const Project& p, const std::string& arg) {
    std::vector<std::pair<const Place*, fs::path>> exact, prefixed;
    for (const auto& place : p.places) {
        std::error_code ec;
        for (fs::directory_iterator it(place.runs(), ec), e; !ec && it != e; it.increment(ec)) {
            if (!it->is_directory(ec) || fs::is_empty(it->path(), ec)) continue;  // as fw rec list
            const std::string n = it->path().filename().string();
            if (n == arg) exact.emplace_back(&place, it->path());
            else if (n.rfind(arg, 0) == 0) prefixed.emplace_back(&place, it->path());
        }
    }
    const auto& hits = exact.empty() ? prefixed : exact;
    if (hits.empty()) {
        std::fprintf(stderr, "fw rec: no session '%s' under %s\n", arg.c_str(), p.where().c_str());
        return std::nullopt;
    }
    if (hits.size() > 1) {
        std::vector<std::string> names;
        for (const auto& [place, dir] : hits) names.push_back(dir.string());
        std::sort(names.begin(), names.end());
        std::fprintf(stderr, "fw rec: '%s' matches %zu sessions; give more of the name%s:\n", arg.c_str(), hits.size(),
                     p.places.size() > 1 ? ", or the place with --runtime-dir" : "");
        for (const auto& n : names) std::fprintf(stderr, "  %s\n", n.c_str());
        return std::nullopt;
    }
    Session s = load_session(p, hits[0].second, nullptr);
    s.location = hits[0].first->root;
    s.kind = hits[0].first->kind;
    return s;
}

int rec_list(const Project& p, const std::string& graph, std::optional<std::int64_t> since, bool json) {
    std::vector<Loose> loose;
    auto all = sessions(p, &loose);
    std::vector<const Session*> shown;
    for (const auto& s : all)
        if ((graph.empty() || s.graph == graph) && (!since || s.start >= *since)) shown.push_back(&s);
    if (json) {
        std::string o = "{\"sessions\":[";
        for (std::size_t i = 0; i < shown.size(); ++i) {
            const Session& s = *shown[i];
            const auto [a, b] = span_of(s);
            o += i ? "," : "";
            o += "{\"session\":" + json_string(s.id) + ",\"dir\":" + json_string(s.dir) +
                 ",\"location\":" + json_string(s.location) + ",\"location_kind\":" + json_string(s.kind) +
                 ",\"start\":" + json_string(iso_time(s.start)) + ",\"graph\":" + json_string(s.graph) + ",\"boxes\":{";
            bool first = true;
            for (const auto& [box, n] : boxes_of(s)) {
                o += (first ? "" : ",") + json_string(box) + ":" + std::to_string(n);
                first = false;
            }
            o += "},\"length_s\":" + std::to_string(b > a ? (b - a) / 1e9 : 0.0) +
                 ",\"size\":" + std::to_string(s.size) + ",\"git\":" + json_string(git_of(s)) +
                 ",\"state\":" + json_string(state_of(s)) + ",\"changed\":" + (s.changed ? "true" : "false") +
                 ",\"note\":" + json_string(first_line(s.notes)) + "}";
        }
        o += "],\"unsessioned\":[";
        for (std::size_t i = 0; i < loose.size(); ++i)
            o += std::string(i ? "," : "") + "{\"path\":" + json_string(loose[i].file.path) +
                 ",\"location\":" + json_string(loose[i].location) +
                 ",\"time\":" + json_string(iso_time(mtime(loose[i].file.path))) +
                 ",\"size\":" + std::to_string(loose[i].file.size) + "}";
        o += "],\"locations\":[";
        for (std::size_t i = 0; i < p.places.size(); ++i)
            o += std::string(i ? "," : "") + "{\"path\":" + json_string(p.places[i].root) +
                 ",\"kind\":" + json_string(p.places[i].kind) +
                 ",\"runs\":" + json_string(p.places[i].runs().string()) + "}";
        std::printf("%s]}\n", o.c_str());
        return 0;
    }
    if (shown.empty() && loose.empty()) {
        std::printf("no recordings under %s\n", p.where().c_str());
        return 0;
    }
    // Where each is, when it is not the project's own
    const bool elsewhere = std::any_of(shown.begin(), shown.end(),
                                       [](const Session* s) { return s->kind != "project"; });
    std::vector<std::vector<std::string>> rows{
        {"SESSION", "START", "GRAPH", "BOXES", "LENGTH", "SIZE", "GIT", "STATE", "NOTE"}};
    if (elsewhere) rows[0].push_back("IN");
    for (const Session* s : shown) {
        const auto [a, b] = span_of(*s);
        std::string boxes;
        for (const auto& [box, n] : boxes_of(*s))
            boxes += (boxes.empty() ? "" : ",") + box + (n > 1 ? "×" + std::to_string(n) : "");
        std::string state = state_of(*s);
        if (s->changed) state += ",changed";
        rows.push_back({s->id, fmt_time(s->start), s->graph, boxes.empty() ? "-" : boxes,
                        b > a ? fmt_length((b - a) / 1e9) : "-", fmt_size(s->size),
                        git_of(*s).empty() ? "-" : git_of(*s), state, first_line(s->notes)});
        if (elsewhere) {  // the note column is not the last any more: an empty one reads as a dash
            if (rows.back()[8].empty()) rows.back()[8] = "-";
            rows.back().push_back(s->kind == "project" ? "project" : s->location);
        }
    }
    print_table(rows);
    for (const Session* s : shown)
        if (s->interrupted && !s->recording)
            std::printf("  %s was cut off: fw rec recover %s\n", s->id.c_str(), s->id.c_str());
    if (!loose.empty()) {
        std::printf("\nwithout a session:\n");
        std::error_code ec;
        for (const auto& l : loose)
            std::printf("  %s  %s  %s\n", fmt_time(mtime(l.file.path)).c_str(),
                        fs::relative(l.file.path, l.location, ec).string().c_str(), fmt_size(l.file.size).c_str());
    }
    return 0;
}

int rec_show(const Project& p, const std::string& arg, bool json) {
    auto s = find_session(p, arg);
    if (!s) return 1;
    const FileInfo* any = s->files.empty() ? nullptr : &s->files[0];
    auto run = [&](const char* k) {
        if (!any) return std::string();
        auto it = any->run.find(k);
        return it == any->run.end() ? std::string() : it->second;
    };
    // The graph and trees, once each (every box of the session carries them)
    std::map<std::string, std::string> recorded;  // attachment name -> same / changed / missing
    for (const auto& f : s->files)
        for (const auto& a : f.attachments)
            if (!recorded.count(a.name) && (a.name.rfind("graph/", 0) == 0 || a.name.rfind("trees/", 0) == 0))
                recorded[a.name] = compare(p, a);
    if (json) {
        std::string o = "{\"session\":" + json_string(s->id) + ",\"dir\":" + json_string(s->dir) +
                        ",\"location\":" + json_string(s->location) + ",\"location_kind\":" + json_string(s->kind) +
                        ",\"start\":" + json_string(iso_time(s->start)) + ",\"graph\":" + json_string(s->graph) +
                        ",\"state\":" + json_string(state_of(*s)) +
                        ",\"git_commit\":" + json_string(run("git_commit")) +
                        ",\"git_dirty\":" + json_string(run("git_dirty")) +
                        ",\"fw_version\":" + json_string(run("fw_version")) + ",\"abi\":" + json_string(run("abi")) +
                        ",\"files\":[";
        for (std::size_t i = 0; i < s->files.size(); ++i) {
            const auto& f = s->files[i];
            o += std::string(i ? "," : "") + "{\"path\":" + json_string(f.path) +
                 ",\"box\":" + json_string(f.run.count("box") ? f.run.at("box") : "") +
                 ",\"run_id\":" + json_string(f.run.count("run_id") ? f.run.at("run_id") : "") +
                 ",\"size\":" + std::to_string(f.size) + ",\"state\":" + json_string(state_of(f)) +
                 ",\"start_ns\":" + std::to_string(f.start_ns) + ",\"end_ns\":" + std::to_string(f.end_ns) +
                 ",\"channels\":{";
            bool first = true;
            for (const auto& [t, n] : f.channels) {
                o += (first ? "" : ",") + json_string(t) + ":" + std::to_string(n);
                first = false;
            }
            o += "}}";
        }
        o += "],\"sources\":{";
        bool first = true;
        for (const auto& [n, c] : recorded) {
            o += (first ? "" : ",") + json_string(n) + ":" + json_string(c);
            first = false;
        }
        std::printf("%s},\"notes\":%s}\n", o.c_str(), json_string(s->notes).c_str());
        return 0;
    }
    std::printf("session  %s\n", s->id.c_str());
    std::printf("in       %s\n", s->dir.c_str());
    std::printf("started  %s\n", fmt_time(s->start, true).c_str());
    std::printf("graph    %s\n", s->graph.c_str());
    std::printf("state    %s\n", state_of(*s).c_str());
    if (!run("git_commit").empty())
        std::printf("git      %s%s\n", run("git_commit").c_str(),
                    run("git_dirty") == "true" ? " (with uncommitted changes)" : "");
    if (any)
        std::printf("fw       %s, ABI %s%s\n", run("fw_version").c_str(), run("abi").c_str(),
                    run("sim_time") == "true" ? ", sim time" : "");
    std::printf("size     %s\n", fmt_size(s->size).c_str());
    std::printf("\nrecordings:\n");
    if (s->files.empty()) std::printf("  (none)\n");
    for (const auto& f : s->files) {
        std::string len = f.summary && f.end_ns > f.start_ns ? fmt_length((f.end_ns - f.start_ns) / 1e9) : "-";
        std::printf("  %s  box %s  run %s  %s  %s  %s\n", fs::path(f.path).filename().c_str(),
                    f.run.count("box") ? f.run.at("box").c_str() : "?",
                    f.run.count("run_id") ? f.run.at("run_id").c_str() : "?", fmt_size(f.size).c_str(), len.c_str(),
                    state_of(f).c_str());
        for (const auto& [t, n] : f.channels)
            std::printf("      %-48s %llu\n", t.c_str(), static_cast<unsigned long long>(n));
        if (f.partial && !f.recording) std::printf("      cut off: fw rec recover %s\n", s->id.c_str());
    }
    if (!recorded.empty()) {
        std::printf("\ngraph and trees (against the project now):\n");
        for (const auto& [n, c] : recorded) {  // a tree as its path in the project (trees/<x> is graphs/<x>)
            const std::string shown = n.rfind("trees/", 0) == 0 ? "graphs/" + n.substr(6) : n;
            std::printf("  %-48s %s\n", shown.c_str(), c.c_str());
        }
    }
    if (!s->notes.empty()) std::printf("\nnotes:\n%s%s", s->notes.c_str(), s->notes.back() == '\n' ? "" : "\n");
    return 0;
}

// Lists what removing these sessions frees; with yes, removes them
int remove_sessions(const std::vector<Session>& gone, bool yes) {
    std::uint64_t total = 0;
    int skipped = 0;
    for (const auto& s : gone) {
        if (s.recording) {
            std::printf("skip %s: still recording\n", s.id.c_str());
            ++skipped;
            continue;
        }
        std::printf("%s %s  (%s)\n", yes ? "remove" : "would remove", s.dir.c_str(), fmt_size(s.size).c_str());
        std::error_code ec;
        for (fs::recursive_directory_iterator it(s.dir, ec), e; !ec && it != e; it.increment(ec))
            if (it->is_regular_file(ec)) std::printf("  %s\n", fs::relative(it->path(), s.dir, ec).c_str());
        total += s.size;
    }
    if (gone.size() == static_cast<std::size_t>(skipped)) {
        if (gone.empty()) std::printf("nothing to remove\n");
        return skipped ? 1 : 0;
    }
    if (!yes) {
        std::printf("%s in all; nothing removed: add --yes to remove\n", fmt_size(total).c_str());
        return 0;
    }
    int failed = 0;
    for (const auto& s : gone) {
        if (s.recording) continue;
        std::error_code ec;
        fs::remove_all(s.dir, ec);
        if (ec) {
            std::fprintf(stderr, "fw rec: cannot remove %s: %s\n", s.dir.c_str(), ec.message().c_str());
            ++failed;
        }
    }
    std::printf("removed %s\n", fmt_size(total).c_str());
    return failed || skipped ? 1 : 0;
}

// What fw rec prune --json would remove; nothing is removed
void list_gone(const std::vector<Session>& gone) {
    std::string out;
    for (const auto& s : gone)
        out += std::string(out.empty() ? "" : ",") + "{\"session\":" + json_string(s.id) +
               ",\"dir\":" + json_string(s.dir) + ",\"graph\":" + json_string(s.graph) +
               ",\"size\":" + std::to_string(s.size) + ",\"recording\":" + (s.recording ? "true" : "false") + "}";
    std::printf("{\"fw_rec_prune\":1,\"sessions\":[%s]}\n", out.c_str());
}

int rec_prune(const Project& p, std::optional<std::int64_t> older, std::optional<long> keep, const std::string& graph,
              bool yes, bool json) {
    auto all = sessions(p, nullptr);  // newest first
    std::vector<Session> gone;
    long kept = 0;
    for (auto& s : all) {
        if (!graph.empty() && s.graph != graph) continue;
        bool drop = false;
        if (keep) drop = kept++ >= *keep;
        if (older && s.start < *older) drop = true;
        if (drop) gone.push_back(std::move(s));
    }
    if (json) {
        list_gone(gone);
        return 0;
    }
    return remove_sessions(gone, yes);
}

int rec_recover(const Project& p, const std::string& arg) {
    auto s = find_session(p, arg);
    if (!s) return 1;
    int failed = 0, done = 0;
    for (const auto& f : s->files) {
        if (!f.partial) continue;
        if (f.recording) {
            std::fprintf(stderr, "fw rec: %s is still being recorded\n", f.path.c_str());
            ++failed;
            continue;
        }
        const auto r = recover(f.path);
        if (!r.error.empty()) {
            std::fprintf(stderr, "fw rec: %s\n", r.error.c_str());
            ++failed;
            continue;
        }
        ++done;
        std::printf("recovered %s: %llu messages, %llu bytes of the cut-off tail dropped\n", r.out.c_str(),
                    static_cast<unsigned long long>(r.messages), static_cast<unsigned long long>(r.dropped_bytes));
    }
    if (!done && !failed) std::printf("nothing to recover in %s\n", s->id.c_str());
    return failed ? 1 : 0;
}

int rec_note(const Project& p, const std::string& arg, const std::string& text) {
    auto s = find_session(p, arg);
    if (!s) return 1;
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M", &tm);
    std::string one = text;
    std::replace(one.begin(), one.end(), '\n', ' ');
    std::ofstream f(fs::path(s->dir) / "notes.md", std::ios::app | std::ios::binary);
    f << "- " << stamp << " " << one << "\n";
    if (!f.flush()) {
        std::fprintf(stderr, "fw rec: cannot write %s/notes.md\n", s->dir.c_str());
        return 1;
    }
    return 0;
}

// A session's new name, in the same place. Before the first rename, what its name told (the
// graph, the start) is kept in session.yaml, which fw rec reads before the recordings and the name.
int rec_mv(const Project& p, const std::string& arg, const std::string& to) {
    if (to.empty() || to[0] == '.' || to.find_first_of("/\\") != std::string::npos) {
        std::fprintf(stderr, "fw rec mv: '%s' is no folder name (no /, not starting with .)\n", to.c_str());
        return 2;
    }
    auto s = find_session(p, arg);
    if (!s) return 1;
    if (s->recording) {
        std::fprintf(stderr, "fw rec mv: %s is still being recorded; rename it once its graph stops\n", s->id.c_str());
        return 1;
    }
    const fs::path from = s->dir, dest = fs::path(s->dir).parent_path() / to;
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        std::fprintf(stderr, "fw rec mv: %s is there already\n", dest.c_str());
        return 1;
    }
    if (!fs::exists(from / "session.yaml", ec)) {
        const auto why = internal::write_text(
            from / "session.yaml", "# kept by fw rec mv: what the session's first name told\ngraph: " + s->graph +
                                       "\nstart: " + std::to_string(s->start) + "\n");
        if (!why.empty()) {
            std::fprintf(stderr, "fw rec mv: %s\n", why.c_str());
            return 1;
        }
    }
    fs::rename(from, dest, ec);
    if (ec) {
        std::fprintf(stderr, "fw rec mv: cannot rename %s: %s\n", from.c_str(), ec.message().c_str());
        return 1;
    }
    std::printf("renamed %s to %s\n", s->id.c_str(), dest.c_str());
    return 0;
}

// What the files have on each topic: the names an mcap driver's topics: takes. They may be anywhere, not only
// recordings fw made
int rec_topics(const std::vector<std::string>& files, bool json) {
    bool failed = false;
    std::string o = "[";
    for (std::size_t i = 0; i < files.size(); ++i) {
        std::string error;
        const auto topics = topics_of(files[i], &error);
        if (!error.empty()) {
            failed = true;
            std::fprintf(stderr, "fw rec topics: cannot read %s: %s\n", files[i].c_str(), error.c_str());
        }
        if (json) {
            o += std::string(i ? "," : "") + "{\"file\":" + json_string(files[i]) +
                 ",\"error\":" + (error.empty() ? "null" : json_string(error)) + ",\"topics\":[";
            for (std::size_t k = 0; k < topics.size(); ++k) {
                const auto& t = topics[k];
                o += std::string(k ? "," : "") + "{\"topic\":" + json_string(t.topic) +
                     ",\"type\":" + json_string(t.type) + ",\"messages\":" + std::to_string(t.messages) +
                     ",\"envelope\":" + (t.envelope ? "true" : "false") +
                     ",\"unplayable\":" + (t.unplayable.empty() ? "null" : json_string(t.unplayable)) + "}";
            }
            o += "]}";
            continue;
        }
        if (!error.empty()) continue;
        if (files.size() > 1) std::printf("%s%s\n", i ? "\n" : "", files[i].c_str());
        std::vector<std::vector<std::string>> rows{{"TOPIC", "TYPE", "MESSAGES"}};
        for (const auto& t : topics) rows.push_back({t.topic, t.type, std::to_string(t.messages)});
        print_table(rows);
        for (const auto& t : topics)
            if (!t.unplayable.empty())
                std::printf("  an mcap driver cannot play %s: it %s\n", t.topic.c_str(), t.unplayable.c_str());
    }
    if (json) std::printf("%s]\n", o.c_str());
    return failed ? 1 : 0;
}

}  // namespace

const char* const kRecUsage =
    "fw rec list [--graph <name>] [--since <time>] [--all] [--json] [--root <project>] [--runtime-dir <dir>]\n"
    "fw rec show <session> [--json] [--root <project>] [--runtime-dir <dir>]\n"
    "fw rec topics <file.mcap>... [--json]\n"
    "fw rec mv <session> <new name> [--root <project>] [--runtime-dir <dir>]\n"
    "fw rec note <session> <text> [--root <project>] [--runtime-dir <dir>]\n"
    "fw rec recover <session> [--root <project>] [--runtime-dir <dir>]\n"
    "fw rec rm <session> [--yes] [--root <project>] [--runtime-dir <dir>]\n"
    "fw rec prune (--older-than <time> | --keep <n>) [--graph <name>] [--yes | --json] [--root <project>]\n"
    "             [--runtime-dir <dir>]\n";

int rec_command(int argc, char** argv, const std::string& default_root) {
    // How many arguments each takes, options aside; a note's text is the rest of the line, and topics takes more files
    static const std::map<std::string, std::size_t> takes = {{"list", 0}, {"show", 1},    {"topics", 1}, {"mv", 2},
                                                             {"note", 2}, {"recover", 1}, {"rm", 1},     {"prune", 0}};
    const std::string sub = argc > 0 ? argv[0] : "", command = "rec " + sub;
    const auto wants = takes.find(sub);
    if (wants == takes.end())
        return bad_usage(kRecUsage, "rec",
                         (argc > 0 ? "there is no '" + sub + "'; there are" : std::string("give its subcommand:")) +
                             " list, show, topics, mv, note, recover, rm and prune");
    const std::string lines = internal::usage_lines(kRecUsage, command);
    std::vector<std::string> args;
    std::string root = default_root, graph, runtime_dir;
    bool json = false, yes = false, all = false;
    std::optional<std::int64_t> since, older;
    std::optional<long> keep;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        const bool text = sub == "note" && !args.empty();
        if (starts_with(a, "-") && !text && !internal::has_option(lines, a)) return bad_argument(kRecUsage, command, a);
        if (a == "--json") json = true;
        else if (a == "--yes") yes = true;
        else if (a == "--all") all = true;
        else if (a == "--root" && (v = value())) root = v;
        else if (a == "--runtime-dir" && (v = value())) runtime_dir = v;
        else if (a == "--graph" && (v = value())) graph = v;
        else if ((a == "--since" || a == "--older-than") && (v = value())) {
            auto t = parse_when(v);
            if (!t) {
                std::fprintf(stderr, "fw rec: cannot read the time '%s' (2026-11-10, 2026-11-10T08:00, 2h, 3d)\n", v);
                return 2;
            }
            (a == "--since" ? since : older) = t;
        } else if (a == "--keep" && (v = value())) {
            char* end = nullptr;
            const long n = std::strtol(v, &end, 10);
            if (!*v || *end || n < 0)
                return bad_usage(kRecUsage, command, std::string("--keep ") + v + ": it takes a number of recordings");
            keep = n;
        } else if (text || (!starts_with(a, "-") && (args.size() < wants->second || sub == "topics")))
            args.push_back(a);
        else return bad_argument(kRecUsage, command, a);
    }
    if (args.size() < wants->second)
        return bad_usage(kRecUsage, command,
                         sub == "topics" ? "name the recording's file"
                         : args.empty()  ? "name the recording (fw rec list has them)"
                         : sub == "mv"   ? "give its new name"
                                         : "give the text");
    if (sub == "prune" && !older && !keep)
        return bad_usage(kRecUsage, command, "say what goes: --older-than or --keep");
    if (sub == "prune" && yes && json)
        return bad_usage(kRecUsage, command, "--json lists what would go, and --yes removes it: one of them");
    if (sub == "topics") return rec_topics(args, json);
    // Where recordings may be: the project's, FW_RUNTIME_DIR's, the package's runtime folder;
    // --all: every package's runtime folder; --runtime-dir: only that one
    Project p{root, {}};
    auto add = [&](const std::string& dir, const char* kind) {
        std::error_code ec;
        const fs::path canon = fs::weakly_canonical(dir, ec);
        for (const auto& pl : p.places)
            if (fs::weakly_canonical(pl.root, ec) == canon) return;
        p.places.push_back({dir, kind});
    };
    if (!runtime_dir.empty()) {
        add(runtime_dir, "given");
    } else {
        if (!root.empty()) add(root, "project");
        if (const char* env = std::getenv("FW_RUNTIME_DIR"); env && *env) add(env, "env");
        if (!root.empty()) add(fw::default_runtime_dir_for(fw::package_name_from_root(root)), "installed");
        if (all) {
            const fs::path home = fs::path(fw::default_runtime_dir_for("x")).parent_path();
            std::vector<std::string> dirs;
            std::error_code ec;
            // ~/.local/share/fw/assets holds the shared robots and worlds (sim_protocol.hpp), not a package's runs
            const std::string assets = fs::path(fw::sim_protocol::host_assets_rel).filename().string();
            for (fs::directory_iterator it(home, ec), e; !ec && it != e; it.increment(ec))
                if (it->is_directory(ec) && it->path().filename() != assets) dirs.push_back(it->path().string());
            std::sort(dirs.begin(), dirs.end());
            for (const auto& d : dirs) add(d, "installed");
        }
    }
    if (p.places.empty()) {
        std::fprintf(stderr,
                     "fw rec: no package.xml above this folder; give the project with --root, or a runtime folder with "
                     "--runtime-dir (--all: every package's under ~/.local/share/fw)\n");
        return 2;
    }
    if (sub == "list") return rec_list(p, graph, since, json);
    if (sub == "show") return rec_show(p, args[0], json);
    if (sub == "note") return rec_note(p, args[0], internal::joined({args.begin() + 1, args.end()}, " "));
    if (sub == "recover") return rec_recover(p, args[0]);
    if (sub == "mv") return rec_mv(p, args[0], args[1]);
    if (sub == "prune") return rec_prune(p, older, keep, graph, yes, json);
    const auto s = find_session(p, args[0]);
    return s ? remove_sessions({*s}, yes) : 1;
}

const char* const kTraceUsage = "fw bt trace <file.mcap> [--block <name>] [--at <seconds>] [--json]\n";

int bt_trace_command(int argc, char** argv) {
    std::string file, block;
    std::optional<double> at;
    bool json = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--block" && i + 1 < argc) block = argv[++i];
        else if (a == "--at" && i + 1 < argc) {
            char* end = nullptr;
            const double v = std::strtod(argv[++i], &end);
            if (end == argv[i] || *end) {
                return bad_usage(kTraceUsage, "bt trace", "--at takes seconds from the block's first trace, e.g. 12.5");
            }
            at = v;
        } else if (file.empty() && !a.empty() && a[0] != '-') file = a;
        else return bad_argument(kTraceUsage, "bt trace", a);
    }
    if (file.empty()) return bad_usage(kTraceUsage, "bt trace", "name the recording's file");
    std::string error;
    const auto trees = trace_at(file, block, at, &error);
    if (trees.empty()) {
        std::fprintf(stderr, "fw bt trace: %s\n", error.c_str());
        return 1;
    }
    if (!error.empty()) std::fprintf(stderr, "fw bt trace: %s\n", error.c_str());
    if (json) {
        std::string o = "[";
        for (std::size_t k = 0; k < trees.size(); ++k) {
            const auto& t = trees[k];
            o += std::string(k ? "," : "") + "{\"box\":" + json_string(t.box) + ",\"block\":" + json_string(t.block) +
                 ",\"tree\":" + json_string(t.tree) + ",\"tree_sha256\":" + json_string(t.tree_sha256) +
                 ",\"tick_seq\":" + std::to_string(t.tick_seq) + ",\"stamp\":" + fmt_stamp(t.stamp_ns) +
                 ",\"at\":" + fmt_stamp(t.stamp_ns - t.origin_ns) + ",\"segment\":" + std::to_string(t.segment) +
                 ",\"segments\":" + std::to_string(t.segments) + ",\"known\":" + (t.known ? "true" : "false") +
                 ",\"gap_after\":" + std::to_string(t.gap_after) + ",\"root_since\":" + std::to_string(t.root_since) +
                 ",\"checked\":" + std::to_string(t.checked) + ",\"mismatched\":" + std::to_string(t.mismatched) +
                 ",\"nodes\":[";
            for (std::size_t n = 0; n < t.status.size(); ++n) {
                o += std::string(n ? "," : "") + "{\"path\":" + json_string(n < t.path.size() ? t.path[n] : "") +
                     ",\"kind\":" + json_string(n < t.kind.size() ? t.kind[n] : "") +
                     ",\"parent\":" + std::to_string(n < t.parent.size() ? t.parent[n] : -1) +
                     ",\"status\":" + json_string(status_name(t.status[n])) +
                     ",\"result\":" + json_string(status_name(t.result[n])) +
                     ",\"last_tick\":" + std::to_string(t.last_tick[n]) +
                     ",\"ticked\":" + (t.ticked[n] ? "true" : "false") + "}";
            }
            o += "]}";
        }
        std::printf("%s]\n", o.c_str());
        return 0;
    }
    for (std::size_t k = 0; k < trees.size(); ++k) {
        const auto& t = trees[k];
        if (k) std::printf("\n");
        std::printf("%s/%s  tick %llu  stamp %s (+%s s)  activate %d of %d", t.box.c_str(), t.block.c_str(),
                    static_cast<unsigned long long>(t.tick_seq), fmt_stamp(t.stamp_ns).c_str(),
                    fmt_stamp(t.stamp_ns - t.origin_ns).c_str(), t.segment, t.segments);
        if (t.root_since) std::printf("  root RUNNING since tick %llu", static_cast<unsigned long long>(t.root_since));
        std::printf("\n");
        if (!t.tree.empty()) std::printf("tree %s\n", t.tree.c_str());
        if (!t.known) {
            if (t.gap_after)
                std::printf("data missing after tick %llu: the state is unknown until the next checkpoint\n",
                            static_cast<unsigned long long>(t.gap_after));
            else std::printf("no checkpoint yet at this time: the state is unknown\n");
            if (t.status.empty()) continue;
            std::printf("(the last known state follows)\n");
        }
        if (t.mismatched)
            std::printf("warning: %llu of %llu checkpoints differ from the state rebuilt from the traces\n",
                        static_cast<unsigned long long>(t.mismatched), static_cast<unsigned long long>(t.checked));
        std::vector<std::vector<std::string>> rows{{"NODE", "KIND", "STATUS", "RESULT", "LAST TICK", ""}};
        for (std::size_t n = 0; n < t.status.size(); ++n) {
            int depth = 0;
            for (std::int32_t q = n < t.parent.size() ? t.parent[n] : -1; q >= 0 && depth < 64;
                 q = static_cast<std::size_t>(q) < t.parent.size() ? t.parent[q] : -1)
                ++depth;
            std::string name = n < t.path.size() ? t.path[n] : "#" + std::to_string(n);
            const auto slash = name.rfind('/');
            if (slash != std::string::npos && slash + 1 < name.size()) name = name.substr(slash + 1);
            rows.push_back({std::string(2 * depth, ' ') + name, n < t.kind.size() ? t.kind[n] : "",
                            status_name(t.status[n]), t.last_tick[n] ? status_name(t.result[n]) : "-",
                            t.last_tick[n] ? std::to_string(t.last_tick[n]) : "-", t.ticked[n] ? "*" : ""});
        }
        print_table(rows);
    }
    return 0;
}

}  // namespace fw::rec
