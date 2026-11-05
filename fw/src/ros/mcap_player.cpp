#include "fw/ros/mcap_driver.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

#include <mcap/reader.hpp>

#include "fw/ros/envelope.hpp"

namespace fw::ros {
namespace {

enum class Mode { plain, tap, envelope };

struct Route {
    std::size_t output;
    Mode mode;
    EnvelopeLayout layout = EnvelopeLayout::current;
};

struct File {
    std::unique_ptr<mcap::McapReader> reader;
    std::map<mcap::ChannelId, Route> routes;
    std::unique_ptr<mcap::LinearMessageView> view;
    std::unique_ptr<mcap::LinearMessageView::Iterator> it;
};

std::string meta(const mcap::Channel& ch, const std::string& key) {
    auto it = ch.metadata.find(key);
    return it == ch.metadata.end() ? std::string() : it->second;
}

// Opens the files and routes each bound topic's channels to their port; throws with what is wrong
std::vector<File> open_files(const BlockDescriptor& d, const ReplayBinding& b) {
    std::vector<File> files;
    std::map<std::string, std::size_t> port_of_topic;
    for (std::size_t j = 0; j < d.outputs.size(); ++j) {
        auto it = b.topics.find(d.outputs[j].name);
        if (it != b.topics.end()) port_of_topic[it->second] = j;
    }
    std::set<std::string> found, available;
    for (const auto& path : b.files) {
        File f;
        f.reader = std::make_unique<mcap::McapReader>();
        if (auto st = f.reader->open(path); !st.ok()) throw std::runtime_error("cannot open " + path + ": " + st.message);
        if (auto st = f.reader->readSummary(mcap::ReadSummaryMethod::AllowFallbackScan); !st.ok())
            throw std::runtime_error("cannot read " + path + ": " + st.message);
        for (const auto& [id, ch] : f.reader->channels()) {
            available.insert(ch->topic);
            auto p = port_of_topic.find(ch->topic);
            if (p == port_of_topic.end()) continue;  // not bound: ignored
            const auto& out = d.outputs[p->second];
            const auto schema = f.reader->schema(ch->schemaId);
            const std::string type = schema ? schema->name : std::string();
            const std::string where = "topic " + ch->topic + " in " + path;
            if (ch->messageEncoding != "cdr") throw std::runtime_error(where + " is " + ch->messageEncoding + ", not cdr");
            Mode mode = Mode::plain;
            EnvelopeLayout layout = EnvelopeLayout::current;
            if (meta(*ch, "fw_tap") == "1") {
                mode = Mode::tap;
                if (meta(*ch, "fw_view") == "1")
                    throw std::runtime_error(where + " is a tap of " + meta(*ch, "fw_type") + " recorded through its VIEW (" +
                                             type + "), which cannot be turned back into it");
            } else if (type == kEnvelopeType) {
                mode = Mode::envelope;  // content types are checked per message
                // Envelopes recorded before M4 have no run id (§4.3): told apart by the recorded definition
                const auto l = envelope_layout_of(std::string_view(reinterpret_cast<const char*>(schema->data.data()),
                                                                   schema->data.size()));
                if (!l)
                    throw std::runtime_error(where + " carries fw envelopes without a message definition, so their "
                                             "layout (with or without a run id) cannot be told");
                layout = *l;
            }
            if (mode != Mode::envelope && type != std::string(out.wire))
                throw std::runtime_error(where + " carries " + type + ", but port '" + out.name + "' takes " +
                                         std::string(out.wire));
            f.routes[id] = {p->second, mode, layout};
            found.insert(ch->topic);
        }
        files.push_back(std::move(f));
    }
    for (const auto& [topic, j] : port_of_topic) {
        if (found.count(topic)) continue;
        std::string list;
        for (const auto& t : available) list += (list.empty() ? "" : ", ") + t;
        throw std::runtime_error("topic " + topic + " (port '" + d.outputs[j].name + "') is in none of the files; they have: " +
                                 (list.empty() ? "(no topics)" : list));
    }
    return files;
}

}  // namespace

std::string check_mcap(const BlockDescriptor& d, const ReplayBinding& b) {
    try {
        open_files(d, b);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

void play_mcap(DriverContext& ctx) {
    const auto& d = ctx.descriptor();
    const ReplayBinding* b = ctx.replay();
    if (!b) throw std::logic_error("fw: play_mcap runs only as an mcap driver");
    const McapPlay st = *ctx.params<McapPlay>();  // a snapshot: the settings stay as they were at the start
    auto files = open_files(d, *b);
    ctx.set_lossless(st.lossless);
    for (auto& f : files) {
        mcap::ReadMessageOptions o;
        o.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
        auto* routes = &f.routes;
        auto* reader = f.reader.get();
        o.topicFilter = [routes, reader](std::string_view topic) {
            for (const auto& [id, r] : *routes)
                if (auto ch = reader->channel(id); ch && ch->topic == topic) return true;
            return false;
        };
        f.view = std::make_unique<mcap::LinearMessageView>(f.reader->readMessages([](const mcap::Status&) {}, o));
        f.it = std::make_unique<mcap::LinearMessageView::Iterator>(f.view->begin());
    }
    auto next = [&]() -> File* {  // the file whose next message has the earliest log time
        File* best = nullptr;
        for (auto& f : files)
            if (*f.it != f.view->end() && (!best || (**f.it).message.logTime < (**best->it).message.logTime)) best = &f;
        return best;
    };
    std::optional<std::uint64_t> first_log;
    const auto start = std::chrono::steady_clock::now();
    for (File* f = next(); f; f = next()) {
        const mcap::MessageView& mv = **f->it;
        const auto& m = mv.message;
        if (!first_log) first_log = m.logTime;
        if (st.lossless) {
            if (!ctx.wait_idle()) return;  // stopping
        } else {
            const auto at = start + std::chrono::nanoseconds(
                                        static_cast<std::int64_t>(static_cast<double>(m.logTime - *first_log) / st.rate));
            const auto wait = at - std::chrono::steady_clock::now();
            if (wait > std::chrono::steady_clock::duration::zero() &&
                !ctx.sleep_for(std::chrono::duration_cast<Duration>(wait)))
                return;
            if (!ctx.ok()) return;
        }
        ctx.publish_clock(Time{static_cast<std::int64_t>(m.logTime)});
        const Route& route = f->routes.at(m.channelId);
        const auto& out = d.outputs[route.output];
        const auto* data = reinterpret_cast<const std::uint8_t*>(m.data);
        std::size_t size = m.dataSize;
        std::int64_t stamp = 0;
        if (route.mode == Mode::envelope) {
            rclcpp::SerializedMessage sm(size);
            std::memcpy(sm.get_rcl_serialized_message().buffer, data, size);
            sm.get_rcl_serialized_message().buffer_length = size;
            EnvelopeView v;
            if (!decode_envelope(sm, v, route.layout))
                throw std::runtime_error(mv.channel->topic + ": a malformed fw envelope at log time " + std::to_string(m.logTime));
            if (v.type != out.wire)
                throw std::runtime_error(mv.channel->topic + " carries " + std::string(v.type) + " in its envelopes, but port '" +
                                         out.name + "' takes " + std::string(out.wire));
            auto payload = out.codec->from_cdr(v.payload, v.size, nullptr);
            ctx.emit_message(route.output, AnyMsg{out.type, Time{v.stamp}, nullptr, std::move(payload)});
        } else {
            Time header{};
            auto payload = out.codec->from_cdr(data, size, out.stamped && route.mode == Mode::plain ? &header : nullptr);
            if (route.mode == Mode::tap) stamp = static_cast<std::int64_t>(m.publishTime);  // the envelope stamp (§4.10)
            else if (header.ns != 0) stamp = header.ns;
            else if (m.publishTime != 0) stamp = static_cast<std::int64_t>(m.publishTime);
            else stamp = static_cast<std::int64_t>(m.logTime);
            ctx.emit_message(route.output, AnyMsg{out.type, Time{stamp}, nullptr, std::move(payload)});
        }
        ++*f->it;
    }
    if (st.lossless && !ctx.wait_idle()) return;
    ctx.eos();
}

}  // namespace fw::ros
