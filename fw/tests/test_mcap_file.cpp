// The mcap files fw writes (src/ros/mcap_file.hpp) against mcap's own writer and reader: the same bytes, every index
// and checksum right, and a write that fails leaves the file whole.

#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include <mcap/crc32.hpp>
#include <mcap/reader.hpp>
#include <mcap/writer.hpp>

#include "../src/ros/crc32.hpp"
#include "../src/ros/mcap_file.hpp"
#include "check.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace {

using Bytes = std::vector<std::uint8_t>;

std::string scratch(const std::string& name) {
    const std::string dir = "/tmp/fw_mcap_file_" + std::to_string(getpid());
    std::filesystem::create_directories(dir);
    return dir + "/" + name;
}

std::string content(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

std::uint32_t crc_of(const void* data, std::size_t size) {  // by mcap's tables
    using namespace mcap::internal;
    return crc32Final(crc32Update(CRC32_INIT, static_cast<const std::byte*>(data), size));
}

// Text-like: it compresses. noise: it does not
Bytes payload(std::size_t size, unsigned seed, bool noise = false) {
    std::mt19937 bits(seed);
    Bytes b(size);
    for (auto& v : b) v = static_cast<std::uint8_t>(noise ? bits() : 'a' + bits() % 4);
    return b;
}

struct File {
    std::string path;
    int fd;
    std::unique_ptr<fw::ros::McapFile> mcap;

    explicit File(const std::string& name) : path(scratch(name)) {
        fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        mcap = std::make_unique<fw::ros::McapFile>(fd, path);
    }
    ~File() { ::close(fd); }
};

// Files may get this large, not larger: what a full disk does to a write
struct Room {
    rlimit was{};
    explicit Room(std::size_t bytes) {
        std::signal(SIGXFSZ, SIG_IGN);
        CHECK(getrlimit(RLIMIT_FSIZE, &was) == 0);
        rlimit low = was;
        low.rlim_cur = bytes;
        CHECK(setrlimit(RLIMIT_FSIZE, &low) == 0);
    }
    ~Room() { CHECK(setrlimit(RLIMIT_FSIZE, &was) == 0); }
};

struct Read {
    std::string topic;
    std::uint32_t sequence;
    std::int64_t log_time;
    Bytes data;
    bool operator==(const Read& o) const {
        return topic == o.topic && sequence == o.sequence && log_time == o.log_time && data == o.data;
    }
};

// Its messages through mcap's reader, by the summary's indexes or by going through the file
std::vector<Read> messages(const std::string& path, bool indexed) {
    std::vector<Read> out;
    mcap::McapReader r;
    CHECK(r.open(path).ok());
    const auto how = indexed ? mcap::ReadSummaryMethod::NoFallbackScan : mcap::ReadSummaryMethod::ForceScan;
    CHECK(r.readSummary(how).ok());
    mcap::ReadMessageOptions o;
    o.readOrder = indexed ? mcap::ReadMessageOptions::ReadOrder::LogTimeOrder
                          : mcap::ReadMessageOptions::ReadOrder::FileOrder;
    for (const auto& v : r.readMessages(
             [](const mcap::Status& s) {
                 std::printf("  %s\n", s.message.c_str());
                 CHECK(s.ok());
             },
             o)) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(v.message.data);
        out.push_back({v.channel->topic, v.message.sequence, static_cast<std::int64_t>(v.message.logTime),
                       Bytes(p, p + v.message.dataSize)});
    }
    return out;
}

// Reads every record; each index must point at what it names, each checksum and count must be right
struct Audit {
    int chunks = 0, compressed = 0;
    std::uint64_t messages = 0;

    explicit Audit(const std::string& path) {
        const std::string file = content(path);
        mcap::McapReader r;
        CHECK(r.open(path).ok());
        std::map<std::uint64_t, mcap::ChunkIndex> chunk_at;
        std::map<std::uint64_t, mcap::MessageIndex> index_at;
        std::map<std::uint64_t, std::string> code_at;  // of the attachments and metadata, by name
        std::map<mcap::ChannelId, std::uint64_t> per_channel;
        std::vector<std::string> attached;
        mcap::Timestamp first = mcap::MaxTime, last = 0;
        std::vector<std::byte> records;

        mcap::TypedRecordReader rr(*r.dataSource(), sizeof mcap::Magic);
        rr.onChunk = [&](const mcap::Chunk& c, mcap::ByteOffset at) {
            ++chunks;
            compressed += c.compression == "zstd";
            chunk_at[at] = {};
            chunk_at[at].uncompressedSize = c.uncompressedSize;
            if (c.compression.empty()) {
                records.assign(c.records, c.records + c.compressedSize);
            } else {
                mcap::ZStdReader z;
                z.reset(c.records, c.compressedSize, c.uncompressedSize);
                CHECK(z.status().ok());
                std::byte* p = nullptr;
                CHECK(z.read(&p, 0, c.uncompressedSize) == c.uncompressedSize);
                records.assign(p, p + c.uncompressedSize);
            }
            CHECK(crc_of(records.data(), records.size()) == c.uncompressedCrc);
        };
        rr.onChunkEnd = [](mcap::ByteOffset) {};
        rr.onMessage = [&](const mcap::Message& m, mcap::ByteOffset, std::optional<mcap::ByteOffset>) {
            ++messages;
            ++per_channel[m.channelId];
            first = std::min(first, m.logTime);
            last = std::max(last, m.logTime);
        };
        rr.onMessageIndex = [&](const mcap::MessageIndex& i, mcap::ByteOffset at) {
            index_at[at] = i;
            for (const auto& [time, offset] : i.records) {  // code, length, channel, sequence, log time
                std::uint16_t channel = 0;
                std::uint64_t log = 0;
                CHECK(offset + 31 <= records.size() && records[offset] == std::byte{5});
                std::memcpy(&channel, &records[offset + 9], sizeof channel);
                std::memcpy(&log, &records[offset + 15], sizeof log);
                CHECK(channel == i.channelId && log == time);
            }
        };
        rr.onAttachment = [&](const mcap::Attachment& a, mcap::ByteOffset at) {
            const std::size_t size = 4 + a.name.size() + 8 + 8 + 4 + a.mediaType.size() + 8 + a.dataSize;
            CHECK(crc_of(file.data() + at + 9, size) == a.crc);
            code_at[at] = a.name;
        };
        rr.onMetadata = [&](const mcap::Metadata& m, mcap::ByteOffset at) { code_at[at] = m.name; };
        rr.onChunkIndex = [&](const mcap::ChunkIndex& i, mcap::ByteOffset) {
            CHECK(chunk_at.count(i.chunkStartOffset) == 1);
            CHECK(chunk_at[i.chunkStartOffset].uncompressedSize == i.uncompressedSize);
            CHECK(chunk_at[i.chunkStartOffset].chunkLength == 0);  // named once
            chunk_at[i.chunkStartOffset] = i;
            std::uint64_t end = i.chunkStartOffset + i.chunkLength, entries = 0;
            for (const auto& [channel, at] : i.messageIndexOffsets) {
                CHECK(index_at.count(at) == 1 && index_at[at].channelId == channel);
                entries += 9 + 2 + 4 + 16 * index_at[at].records.size();
                CHECK(at >= end);
            }
            CHECK(entries == i.messageIndexLength);
        };
        rr.onAttachmentIndex = [&](const mcap::AttachmentIndex& i, mcap::ByteOffset) {
            CHECK(code_at[i.offset] == i.name);
        };
        rr.onMetadataIndex = [&](const mcap::MetadataIndex& i, mcap::ByteOffset) {
            CHECK(code_at[i.offset] == i.name);
        };
        rr.onStatistics = [&](const mcap::Statistics& s, mcap::ByteOffset) {
            CHECK(s.messageCount == messages && s.chunkCount == static_cast<std::uint32_t>(chunks));
            CHECK(s.messageStartTime == first && s.messageEndTime == last);
            CHECK(s.channelCount == per_channel.size() && s.channelMessageCounts.size() == per_channel.size());
            for (const auto& [id, n] : s.channelMessageCounts) CHECK(per_channel[id] == n);
        };
        std::map<mcap::OpCode, std::uint64_t> group_at;
        rr.onSummaryOffset = [&](const mcap::SummaryOffset& o, mcap::ByteOffset) {
            CHECK(static_cast<std::uint8_t>(file[o.groupStart]) == static_cast<std::uint8_t>(o.groupOpCode));
            group_at[o.groupOpCode] = o.groupStart;
        };
        rr.onFooter = [&](const mcap::Footer& f, mcap::ByteOffset at) {
            CHECK(group_at.at(mcap::OpCode::Schema) == f.summaryStart);
            // The summary up to the checksum itself: the footer's code, length and two offsets are in it
            CHECK(crc_of(file.data() + f.summaryStart, at + 9 + 16 - f.summaryStart) == f.summaryCrc);
        };
        while (rr.next()) CHECK(rr.status().ok());
        for (const auto& [at, i] : chunk_at) CHECK(i.chunkLength > 0);  // each in the summary
    }
};

const std::string kPoint = "geometry_msgs/msg/Point", kString = "std_msgs/msg/String";

}  // namespace

TEST_CASE(the_checksum_is_the_one_of_the_tables) {
    const Bytes data = payload(5000, 1, true);
    for (std::size_t from : {0, 1, 7, 8, 15}) {
        for (std::size_t n = 0; n <= 300; ++n) CHECK(fw::internal::crc32(&data[from], n) == crc_of(&data[from], n));
        CHECK(fw::internal::crc32(&data[from], 4900) == crc_of(&data[from], 4900));
    }
    for (std::size_t cut : {0, 3, 64, 100, 4999}) {  // in two parts
        const std::uint32_t head = fw::internal::crc32(data.data(), cut);
        CHECK(fw::internal::crc32(data.data() + cut, data.size() - cut, head) == crc_of(data.data(), data.size()));
    }
    CHECK(fw::internal::crc32("123456789", 9) == 0xcbf43926);
}

TEST_CASE(the_file_is_the_one_mcaps_writer_makes) {
    File ours("ours.mcap");
    const std::string theirs = scratch("theirs.mcap");
    mcap::McapWriter w;
    mcap::McapWriterOptions opt("ros2");
    {  // named as ours names itself
        std::string head = content(ours.path);
        const auto at = head.find("fw ");
        CHECK(at != std::string::npos);
        opt.library = at == std::string::npos ? "" : head.substr(at);
    }
    CHECK(w.open(theirs, opt).ok());

    mcap::Metadata meta;
    meta.name = "fw_run";
    meta.metadata = {{"box", "b"}, {"session", "20261223-1"}};
    ours.mcap->write(meta);
    CHECK(w.write(meta).ok());
    const Bytes graph = payload(70'000, 3);
    ours.mcap->attach("graph.yaml", "text/yaml", graph.data(), graph.size());
    mcap::Attachment a{};
    a.name = "graph.yaml";
    a.mediaType = "text/yaml";
    a.data = reinterpret_cast<const std::byte*>(graph.data());
    a.dataSize = graph.size();
    CHECK(w.write(a).ok());

    const auto id = ours.mcap->add_channel("/p", kPoint, {{"fw_tap", "1"}}, {});
    mcap::Schema s(kPoint, "ros2msg", fw::ros::message_definition(kPoint));
    w.addSchema(s);
    mcap::Channel c("/p", "cdr", s.id, {{"fw_tap", "1"}});
    w.addChannel(c);
    CHECK(id == c.id);
    for (std::uint32_t i = 1; i <= 400; ++i) {  // several chunks, and a last one that is not full
        const Bytes b = payload(i % 100 == 7 ? 900'000 : i * 20, i);
        ours.mcap->write(id, i * 10, i * 10 - 3, b.data(), b.size());
        mcap::Message m;
        m.channelId = c.id;
        m.sequence = i;
        m.logTime = i * 10;
        m.publishTime = i * 10 - 3;
        m.data = reinterpret_cast<const std::byte*>(b.data());
        m.dataSize = b.size();
        CHECK(w.write(m).ok());
    }
    ours.mcap->close();
    w.close();
    CHECK(content(ours.path).size() > 1'000'000);
    CHECK(content(ours.path) == content(theirs));
    CHECK(Audit(ours.path).messages == 400);
}

TEST_CASE(every_index_and_checksum_is_right) {
    File f("many.mcap");
    std::vector<Read> sent;
    std::vector<mcap::ChannelId> ids;
    std::vector<std::string> warned;
    const auto warn = [&](const std::string& m) { warned.push_back(m); };
    for (int k = 0; k < 6; ++k)
        ids.push_back(f.mcap->add_channel("/t" + std::to_string(k), k % 2 ? kPoint : "no_pkg/msg/Nothing", {}, warn));
    CHECK(warned.size() == 1 && warned[0].find("no .msg definition found for no_pkg/msg/Nothing") == 0);
    std::mt19937 bits(5);
    std::map<int, std::uint32_t> sequence;
    for (int i = 0; i < 1500; ++i) {
        const int k = static_cast<int>(bits() % 5);  // the sixth has none: it is not in the file
        const bool image = i % 250 == 100, noise = i % 500 == 100;
        const Bytes b = payload(image ? 2'000'000 : bits() % 3000, bits(), noise);
        const std::int64_t at = 1'000'000 + i * 10 + static_cast<int>(bits() % 40);  // not in order
        f.mcap->write(ids[static_cast<std::size_t>(k)], at, at, b.data(), b.size());
        sent.push_back({"/t" + std::to_string(k), ++sequence[k], at, b});
    }
    f.mcap->close();
    CHECK(messages(f.path, false) == sent);
    std::stable_sort(sent.begin(), sent.end(), [](const Read& x, const Read& y) { return x.log_time < y.log_time; });
    CHECK(messages(f.path, true) == sent);
    const Audit audit(f.path);
    CHECK(audit.chunks > 6 && audit.compressed == audit.chunks - 3);  // the three images of noise stay as they are
}

// What a large message took to be compressed goes once no other came for a while; one that is written from where it is
// takes nothing
TEST_CASE(tidy_writes_what_waited_and_gives_memory_back) {
    using std::chrono::hours;
    using std::chrono::seconds;
    File f("tidy.mcap");
    const auto id = f.mcap->add_channel("/p", kPoint, {}, {});
    const auto write = [&](const Bytes& b) { f.mcap->write(id, 1, 1, b.data(), b.size()); };
    CHECK(!f.mcap->tidy(seconds(0)));
    write(payload(10, 1));
    const auto size = std::filesystem::file_size(f.path);
    CHECK(f.mcap->tidy(hours(1)) && std::filesystem::file_size(f.path) == size);
    CHECK(!f.mcap->tidy(seconds(0)) && std::filesystem::file_size(f.path) > size);
    write(payload(3'000'000, 2, true));
    CHECK(!f.mcap->tidy(hours(1)));
    write(payload(3'000'000, 2));
    CHECK(f.mcap->tidy(hours(1)));
    CHECK(!f.mcap->tidy(seconds(0)));
    write(payload(3'000'000, 3));
    write(payload(10, 4));
    f.mcap->close();
    CHECK(messages(f.path, true).size() == 5 && Audit(f.path).chunks == 5);
}

TEST_CASE(a_file_without_messages_is_whole) {
    File f("none.mcap");
    f.mcap->add_channel("/never", kPoint, {}, {});
    f.mcap->close();
    mcap::McapReader r;
    CHECK(r.open(f.path).ok());
    CHECK(r.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
    CHECK(r.statistics() && r.statistics()->messageCount == 0 && r.channels().empty());
}

// A chunk that does not fit is lost with its messages, nothing else: a channel or type first named in it is named again
TEST_CASE(what_could_not_be_written_leaves_the_file_whole) {
    File f("full.mcap");
    const auto a = f.mcap->add_channel("/a", kPoint, {}, {});
    const auto b = f.mcap->add_channel("/b", kString, {}, {});
    std::vector<Read> kept;
    const auto write = [&](mcap::ChannelId id, std::uint32_t sequence, const Bytes& data) {
        const std::int64_t at = static_cast<std::int64_t>(kept.size()) + 1;
        f.mcap->write(id, at, at, data.data(), data.size());
        kept.push_back({id == a ? "/a" : "/b", sequence, at, data});
    };
    const Bytes small = payload(100, 1), big = payload(1 << 20, 2, true);
    write(a, 1, big);
    std::string why;
    {
        Room room(std::filesystem::file_size(f.path) + 300'000);
        try {
            f.mcap->write(a, 2, 2, small.data(), small.size());
            f.mcap->write(b, 2, 2, small.data(), small.size());
            f.mcap->write(b, 2, 2, big.data(), big.size());
        } catch (const std::exception& e) { why = e.what(); }
    }
    CHECK(why == "cannot write " + f.path + ": File too large (3 message(s) lost)");
    CHECK(!f.mcap->tidy(std::chrono::hours(1)));  // nothing of it is left to write
    write(b, 3, small);
    write(a, 3, small);
    f.mcap->flush();
    CHECK(messages(f.path, false) == kept);  // also while it is written, by what is in the file so far
    {
        Room room(std::filesystem::file_size(f.path) + 100);
        why.clear();
        try {
            f.mcap->close();
        } catch (const std::exception& e) { why = e.what(); }
        CHECK(why == "cannot write " + f.path + ": File too large");
        CHECK(messages(f.path, false) == kept);
    }
    const auto data_end = std::filesystem::file_size(f.path);
    f.mcap->close();
    CHECK(messages(f.path, true) == kept);
    CHECK(Audit(f.path).chunks == 2);
    // The summary is there once: the footer's own record and the magic end the file, and it begins where the data does
    const std::string file = content(f.path);
    std::uint64_t summary = 0;
    std::memcpy(&summary, file.data() + file.size() - 8 - 4 - 8 - 8, sizeof summary);
    CHECK(summary == data_end + 9 + 4);  // behind the DataEnd record
    std::size_t footers = 0;
    for (auto at = file.find("\x89MCAP0\r\n", data_end); at != std::string::npos;
         at = file.find("\x89MCAP0\r\n", at + 1))
        ++footers;
    CHECK(footers == 1);
}

int main() {
    const int r = fwtest::run_all();
    std::filesystem::remove_all(std::filesystem::path(scratch("x")).parent_path());
    return r;
}
