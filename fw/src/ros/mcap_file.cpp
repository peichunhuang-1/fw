#include "mcap_file.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "crc32.hpp"
#include "fw/ros/tap_recorder.hpp"

namespace fw::ros {
namespace {

using mcap::McapWriter;

mcap::Timestamp time_of(std::int64_t ns) { return static_cast<mcap::Timestamp>(std::max<std::int64_t>(ns, 0)); }

void write_all(int fd, const std::byte* data, std::size_t size, const std::string& path) {
    while (size > 0) {
        const ssize_t n = ::write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("cannot write " + path + ": " + std::strerror(errno));
        data += n;
        size -= static_cast<std::size_t>(n);
    }
}

}  // namespace

void McapFile::Out::handleWrite(const std::byte* data, std::uint64_t size) {
    constexpr std::size_t gathered = 64 << 10;
    if (pieces.size() + size > gathered) end();
    if (size > gathered) write_all(fd, data, size, path);
    else pieces.insert(pieces.end(), data, data + size);
    written += size;
}

void McapFile::Out::end() {
    write_all(fd, pieces.data(), pieces.size(), path);
    pieces.clear();
}

// Runs `write`; when it throws, what it wrote is taken back. Returns where in the file it began
template <class Write>
std::uint64_t McapFile::whole(Write&& write) {
    const std::uint64_t at = out_.size();
    try {
        write();
        out_.end();
    } catch (...) {
        out_.pieces.clear();
        out_.written = at;
        ::lseek(out_.fd, static_cast<off_t>(at), SEEK_SET);
        if (::ftruncate(out_.fd, static_cast<off_t>(at)) != 0) {}  // then what comes next is written over it
        throw;
    }
    return at;
}

McapFile::McapFile(int fd, std::string path) {
    out_.fd = fd;
    out_.path = std::move(path);
    whole([&] {
        McapWriter::writeMagic(out_);
        McapWriter::write(out_, mcap::Header{"ros2", "fw " FW_VERSION});
    });
}

void McapFile::write(const mcap::Metadata& metadata) {
    flush();
    metadata_.emplace_back(metadata, whole([&] { McapWriter::write(out_, metadata); }));
}

void McapFile::attach(const std::string& name, const std::string& media_type, const void* data, std::size_t size) {
    flush();
    mcap::Attachment a{};
    a.name = name;
    a.mediaType = media_type;
    a.data = static_cast<const std::byte*>(data);
    a.dataSize = size;
    // The checksum is the record's last field and covers those before it, without the code and the length in front
    mcap::BufferWriter record;
    McapWriter::write(record, a);
    constexpr std::size_t front = 9, crc = 4;
    a.crc = internal::crc32(record.data() + front, record.size() - front - crc);
    attachments_.emplace_back(a, whole([&] { McapWriter::write(out_, a); }));
}

mcap::ChannelId McapFile::add_channel(const std::string& topic, const std::string& type,
                                      const mcap::KeyValueMap& metadata,
                                      const std::function<void(const std::string&)>& warn) {
    auto [schema, fresh] = schema_of_.emplace(type, static_cast<mcap::SchemaId>(schemas_.size() + 1));
    if (fresh) {
        const std::string definition = message_definition(type);
        if (definition.empty() && warn)
            warn("no .msg definition found for " + type + "; tools such as Foxglove cannot decode it");
        schemas_.push_back({mcap::Schema(type, "ros2msg", definition)});
        schemas_.back().record.id = schema->second;
    }
    Channel& c = channels_.emplace_back();
    c.record = mcap::Channel(topic, "cdr", schema->second, metadata);
    c.record.id = c.index.channelId = static_cast<mcap::ChannelId>(channels_.size());
    return c.record.id;
}

void McapFile::write(mcap::ChannelId channel, std::int64_t log_time, std::int64_t publish_time, const void* data,
                     std::size_t size) {
    Channel& c = channels_.at(channel - 1u);
    if (!since_) since_ = Clock::now();
    if (Schema& s = schemas_[c.record.schemaId - 1u]; !std::exchange(s.written, true))
        McapWriter::write(*chunk_, s.record);
    if (!std::exchange(c.written, true)) McapWriter::write(*chunk_, c.record);

    const mcap::Timestamp logged = time_of(log_time);
    c.index.records.emplace_back(logged, chunk_->size());
    start_ = std::min(start_, logged);
    end_ = std::max(end_, logged);
    // A Message record, its data apart
    McapWriter::write(*chunk_, mcap::OpCode::Message);
    McapWriter::write(*chunk_, std::uint64_t{2 + 4 + 8 + 8 + size});
    McapWriter::write(*chunk_, channel);
    McapWriter::write(*chunk_, ++c.sequence);
    McapWriter::write(*chunk_, logged);
    McapWriter::write(*chunk_, time_of(publish_time));
    const Bytes bytes{static_cast<const std::byte*>(data), size};
    const bool large = size >= mcap::DefaultChunkSize;
    if (large && !compresses(bytes)) return finish_chunk(bytes);
    if (large) large_ = since_;
    chunk_->write(bytes.data, bytes.size);
    if (chunk_->size() >= mcap::DefaultChunkSize) finish_chunk({});
}

void McapFile::flush() {
    if (since_) finish_chunk({});
}

bool McapFile::tidy(std::chrono::nanoseconds older_than) {
    const auto before = Clock::now() - older_than;
    if (since_ && *since_ <= before) flush();
    if (large_ && !since_ && *large_ <= before) {
        chunk_ = buffer();
        large_.reset();
    }
    return since_ || large_;
}

// The chunk is in the file or lost; either way the next one begins
void McapFile::finish_chunk(Bytes rest) {
    std::string failure;
    try {
        whole([&] { put_chunk(rest); });
    } catch (const std::exception& e) { failure = e.what(); }
    std::size_t messages = 0;
    for (Channel& c : channels_) {
        messages += c.index.records.size();
        if (failure.empty()) c.messages += c.index.records.size();
        else if (c.messages == 0) c.written = schemas_[c.record.schemaId - 1u].written = false;  // lost as well
        c.index.records.clear();
    }
    chunk_->clear();
    since_.reset();
    start_ = mcap::MaxTime;
    end_ = 0;
    if (!failure.empty()) throw std::runtime_error(failure + " (" + std::to_string(messages) + " message(s) lost)");
}

std::unique_ptr<mcap::ZStdWriter> McapFile::buffer() {
    return std::make_unique<mcap::ZStdWriter>(mcap::CompressionLevel::Default, 0);
}

// Whether zstd makes it at least a fifth smaller, judged by a few samples. b: 128 KB or more
bool McapFile::compresses(Bytes b) {
    constexpr std::size_t sample = 16 << 10, count = 4;
    samples_->clear();
    for (std::size_t i = 0; i < count; ++i) samples_->write(b.data + (b.size - sample) / (count - 1) * i, sample);
    samples_->end();
    return samples_->compressedSize() * 5 <= samples_->size() * 4;
}

void McapFile::put_chunk(Bytes rest) {
    mcap::ChunkIndex index;
    index.messageStartTime = start_;
    index.messageEndTime = end_;
    index.chunkStartOffset = out_.size();
    index.uncompressedSize = chunk_->size() + rest.size;
    Bytes stored{chunk_->data(), chunk_->size()};
    const std::uint32_t crc = internal::crc32(rest.data, rest.size, internal::crc32(stored.data, stored.size));
    constexpr std::size_t least = 1 << 10, sampled = 512 << 10;  // less is compressed as fast as it is judged
    if (rest.size == 0 && stored.size >= least && (stored.size < sampled || compresses(stored))) {
        chunk_->end();
        if (chunk_->compressedSize() < stored.size) {
            index.compression = "zstd";
            stored = {chunk_->compressedData(), chunk_->compressedSize()};
        }
    }
    index.compressedSize = stored.size + rest.size;

    McapWriter::write(out_, mcap::OpCode::Chunk);
    McapWriter::write(out_, std::uint64_t{8 + 8 + 8 + 4 + 4 + index.compression.size() + 8 + index.compressedSize});
    McapWriter::write(out_, index.messageStartTime);
    McapWriter::write(out_, index.messageEndTime);
    McapWriter::write(out_, index.uncompressedSize);
    McapWriter::write(out_, crc);
    McapWriter::write(out_, index.compression);
    McapWriter::write(out_, index.compressedSize);
    out_.write(stored.data, stored.size);
    out_.write(rest.data, rest.size);

    const std::uint64_t indexes = out_.size();
    index.chunkLength = indexes - index.chunkStartOffset;
    for (const Channel& c : channels_) {
        if (c.index.records.empty()) continue;
        index.messageIndexOffsets.emplace(c.record.id, out_.size());
        McapWriter::write(out_, c.index);
    }
    index.messageIndexLength = out_.size() - indexes;
    out_.end();
    chunks_.push_back(std::move(index));  // it is in the file
}

void McapFile::close() {
    flush();
    whole([&] { put_summary(); });
}

void McapFile::put_summary() {
    McapWriter::write(out_, mcap::DataEnd{0});
    out_.crcEnabled = true;  // the summary has a checksum of its own
    out_.resetCrc();

    mcap::Statistics st{};
    std::vector<mcap::Schema> schemas;
    std::vector<mcap::Channel> channels;
    for (const Schema& s : schemas_)
        if (s.written) schemas.push_back(s.record);
    for (const Channel& c : channels_) {
        if (!c.written) continue;
        channels.push_back(c.record);
        st.channelMessageCounts[c.record.id] = c.messages;
        st.messageCount += c.messages;
    }
    st.schemaCount = static_cast<std::uint16_t>(schemas.size());
    st.channelCount = static_cast<std::uint32_t>(channels.size());
    st.attachmentCount = static_cast<std::uint32_t>(attachments_.size());
    st.metadataCount = static_cast<std::uint32_t>(metadata_.size());
    st.chunkCount = static_cast<std::uint32_t>(chunks_.size());
    st.messageStartTime = chunks_.empty() ? 0 : mcap::MaxTime;
    for (const auto& c : chunks_) {
        st.messageStartTime = std::min(st.messageStartTime, c.messageStartTime);
        st.messageEndTime = std::max(st.messageEndTime, c.messageEndTime);
    }

    const std::uint64_t summary = out_.size();
    std::vector<mcap::SummaryOffset> groups;
    const auto put = [&](mcap::OpCode kind, const auto& records) {
        const std::uint64_t at = out_.size();
        for (const auto& r : records) McapWriter::write(out_, r);
        if (out_.size() > at) groups.push_back({kind, at, out_.size() - at});
    };
    put(mcap::OpCode::Schema, schemas);
    put(mcap::OpCode::Channel, channels);
    put(mcap::OpCode::Statistics, std::array{st});
    put(mcap::OpCode::ChunkIndex, chunks_);
    put(mcap::OpCode::AttachmentIndex, attachments_);
    put(mcap::OpCode::MetadataIndex, metadata_);
    const std::uint64_t offsets = out_.size();
    for (const auto& g : groups) McapWriter::write(out_, g);
    McapWriter::write(out_, mcap::Footer{summary, offsets}, true);
    McapWriter::writeMagic(out_);
}

}  // namespace fw::ros
