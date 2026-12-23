#pragma once

// An mcap file being written: a recording's, and that of out://x.mcap. It holds what mcap's own McapWriter would make
// (zstd chunks with their checksums and indexes, the summary), for a third of the time or less when messages are large:
// what samples show not to get smaller, as camera images do not, is not compressed for nothing, and goes to the file
// from where it is.
//
// What a call writes is in the file whole or not at all: a chunk that cannot be written (a full disk) is lost with the
// messages in it, but nothing of it stays in memory or in the file, and the next one is tried again.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <mcap/writer.hpp>

namespace fw::ros {

// Every function throws when the file cannot be written
class McapFile {
public:
    // fd: open for writing on an empty file, and the caller's to close; path: its name in what is said of failures
    McapFile(int fd, std::string path);
    McapFile(const McapFile&) = delete;
    McapFile& operator=(const McapFile&) = delete;

    // Outside the chunks: before the first message
    void write(const mcap::Metadata& metadata);
    void attach(const std::string& name, const std::string& media_type, const void* data, std::size_t size);

    // A channel of cdr messages of `type` ("pkg/msg/Type"). warn: called when its .msg definition cannot be found,
    // once per type
    mcap::ChannelId add_channel(const std::string& topic, const std::string& type, const mcap::KeyValueMap& metadata,
                                const std::function<void(const std::string&)>& warn);
    // Numbered per channel; a negative time is 0
    void write(mcap::ChannelId channel, std::int64_t log_time, std::int64_t publish_time, const void* data,
               std::size_t size);
    // The open chunk to the file
    void flush();
    // Flushes when a message has waited longer than that, and gives back the memory large messages took when there was
    // none for as long. False: nothing is left to do until the next message
    bool tidy(std::chrono::nanoseconds older_than);
    // The rest of the messages and the summary: the file is complete, and nothing is written to it any more. After a
    // failure it may be called again
    void close();

private:
    // Small pieces are gathered
    struct Out final : mcap::IWritable {
        int fd = -1;
        std::string path;
        std::uint64_t written = 0;
        std::vector<std::byte> pieces;

        std::uint64_t size() const override { return written; }
        void handleWrite(const std::byte* data, std::uint64_t size) override;
        void end() override;
    };
    struct Channel {
        mcap::Channel record;
        std::uint32_t sequence = 0;
        std::uint64_t messages = 0;  // in the file
        bool written = false;        // its record, in the file or in the open chunk
        mcap::MessageIndex index;    // of the open chunk
    };
    struct Schema {
        mcap::Schema record;
        bool written = false;
    };

    using Clock = std::chrono::steady_clock;
    struct Bytes {
        const std::byte* data = nullptr;
        std::size_t size = 0;
    };

    template <class Write>
    std::uint64_t whole(Write&& write);
    void finish_chunk(Bytes rest);
    void put_chunk(Bytes rest);
    void put_summary();
    bool compresses(Bytes b);
    static std::unique_ptr<mcap::ZStdWriter> buffer();

    Out out_;
    // The open chunk, and zstd's side of it. rest (above): the last message's data when it is not copied there
    std::unique_ptr<mcap::ZStdWriter> chunk_ = buffer(), samples_ = buffer();
    std::optional<Clock::time_point> since_, large_;   // its first message; the last large one that was compressed
    mcap::Timestamp start_ = mcap::MaxTime, end_ = 0;  // of its messages
    std::vector<Schema> schemas_;                      // by id - 1, as the channels
    std::vector<Channel> channels_;
    std::map<std::string, mcap::SchemaId> schema_of_;
    std::vector<mcap::ChunkIndex> chunks_;
    std::vector<mcap::AttachmentIndex> attachments_;
    std::vector<mcap::MetadataIndex> metadata_;
};

}  // namespace fw::ros
