// fw::testing (fw/testing.hpp): the contexts a test gives a block. Only fw_add_test() links this library.
#include "fw/testing.hpp"

#include <algorithm>
#include <filesystem>
#include <stdexcept>

#include "fw/data_file.hpp"
#include "fw/registry.hpp"

// load_library() refuses a block library that brings this symbol: a robot's process never runs with the fakes
extern "C" {
extern const int fw_testing_marker;
const int fw_testing_marker = 1;
}

namespace fw::testing {

const BlockDescriptor& block(const std::string& name) {
    if (const auto* d = Registry::instance().find(name)) return *d;
    std::string known;
    for (const auto& n : Registry::instance().names())
        if (const auto* d = Registry::instance().find(n); d && !d->builtin) known += (known.empty() ? "" : ", ") + n;
    throw std::invalid_argument("fw::testing: no block '" + name +
                                "' in this test; include its .cpp (here: " + (known.empty() ? "none" : known) + ")");
}

namespace detail {

void Sent::add(std::size_t output, AnyMsg m) {
    std::lock_guard<std::mutex> lk(mu_);
    by_output_.at(output).push_back(std::move(m));
}

std::vector<AnyMsg> Sent::of(std::string_view port, TypeId type) const {
    for (std::size_t i = 0; i < block_.outputs.size(); ++i) {
        if (block_.outputs[i].name != port) continue;
        if (block_.outputs[i].type != type)
            throw std::invalid_argument("fw::testing: output '" + std::string(port) + "' of '" + block_.name + "' is " +
                                        std::string(block_.outputs[i].type) + ", not " + std::string(type));
        std::lock_guard<std::mutex> lk(mu_);
        return by_output_[i];
    }
    throw std::invalid_argument("fw::testing: '" + block_.name + "' has no output '" + std::string(port) + "'");
}

void check_params(const BlockDescriptor& b, TypeId type) {
    for (const auto& in : b.inputs)
        if (in.type == type) return;
    throw std::invalid_argument("fw::testing: '" + b.name + "' declares no PARAMS(" + std::string(type) + ")");
}

ReadState::ReadState(const std::string& block_name) : desc(block(block_name)), health(block_name), sent(desc) {
    if (desc.kind != BlockKind::device)
        throw std::invalid_argument("fw::testing: '" + desc.name + "' is no device: a ReadContext is its ON_READ's");
    inv.block = &desc;
    inv.ctx = &health;
    inv.outputs.resize(desc.outputs.size());
}

}  // namespace detail

// ---- Context ----
FakeContext::FakeContext(const std::string& block_name, const std::string& handler)
    : block_(block(block_name)), calls_(block_.calls.size()) {
    if (handler.empty()) return;
    const std::string method = "::" + handler;
    for (const auto& h : block_.handlers) {
        const bool ends = h.name.size() > method.size() &&
                          h.name.compare(h.name.size() - method.size(), method.size(), method) == 0;
        if (h.name == handler || ends) handler_ = &h;
    }
    if (!handler_)
        throw std::invalid_argument("fw::testing: '" + block_.name + "' registers no handler '" + handler + "'");
}

std::size_t FakeContext::call_port(std::string_view port, TypeId type) const {
    for (std::size_t k = 0; k < block_.calls.size(); ++k) {
        if (block_.calls[k].name != port) continue;
        if (block_.calls[k].request != type)
            throw std::invalid_argument("fw: call '" + std::string(port) + "' takes " +
                                        std::string(block_.calls[k].request) + ", got " + std::string(type));
        return k;
    }
    throw std::invalid_argument("fw: block '" + block_.name + "' has no CALLS port '" + std::string(port) + "'");
}

std::vector<AnyMsg> FakeContext::requests(std::string_view port, TypeId type) const {
    return calls_[call_port(port, type)];
}

void FakeContext::call_any(std::string_view port, TypeId type, std::shared_ptr<void> payload) {
    if (in_parallel_)
        throw std::logic_error("fw: ctx.call inside fw::parallel_for; make the call from the handler itself");
    const std::size_t k = call_port(port, type);
    if (handler_ && std::find(handler_->calls.begin(), handler_->calls.end(), k) == handler_->calls.end())
        throw std::logic_error("fw: handler '" + handler_->name + "' calls '" + std::string(port) +
                               "' without listing it in its USES");
    calls_[k].push_back(AnyMsg{type, Time{}, nullptr, std::move(payload)});
}

void FakeContext::parallel_chunks(std::size_t begin, std::size_t end, std::size_t grain,
                                  const std::function<void(std::size_t, std::size_t)>& chunk) {
    if (end <= begin) return;
    const std::size_t n = end - begin, workers = std::max<std::size_t>(threads(), 1);
    const std::size_t size = std::max<std::size_t>(grain ? grain : (n + workers - 1) / workers, 1);
    struct Mark {  // nested calls and an exception leave it as it was
        explicit Mark(bool& in) : flag(in), was(in) { flag = true; }
        ~Mark() { flag = was; }
        bool& flag;
        bool was;
    } mark(in_parallel_);
    for (std::size_t lo = begin; lo < end;) {
        const std::size_t hi = end - lo > size ? lo + size : end;
        chunk(lo, hi);
        lo = hi;
    }
}

// ---- DriverContext ----
namespace {
constexpr std::size_t kNeverSleeps = 10'000'000;
}

FakeDriverContext::FakeDriverContext(const std::string& block_name) : block_(block(block_name)), sent_(block_) {
    if (block_.kind != BlockKind::driver)
        throw std::invalid_argument("fw::testing: '" + block_.name + "' is no driver");
}

void FakeDriverContext::stop_at(Duration t) {
    std::lock_guard<std::mutex> lk(mu_);
    stop_at_ = t;
}
void FakeDriverContext::stop() {
    std::lock_guard<std::mutex> lk(mu_);
    stop_at_ = std::min(stop_at_, elapsed_);
}
bool FakeDriverContext::ended() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ended_;
}
Duration FakeDriverContext::elapsed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return elapsed_;
}

bool FakeDriverContext::running() const {
    // A loop that does not sleep would never reach its stop, and the test would hang
    if (++awake_ > kNeverSleeps)
        throw std::logic_error("fw::testing: driver '" + block_.name +
                               "' keeps running without ctx.sleep_for or ctx.sleep_period, so its time never moves and "
                               "stop_at() never comes; call stop() from what it waits for");
    return elapsed_ < stop_at_;
}
bool FakeDriverContext::ok() const {
    std::lock_guard<std::mutex> lk(mu_);
    return running();
}

bool FakeDriverContext::sleep(Duration d) {
    awake_ = 0;
    if (d > Duration::zero() && elapsed_ < stop_at_) elapsed_ = d < stop_at_ - elapsed_ ? elapsed_ + d : stop_at_;
    return running();
}
bool FakeDriverContext::sleep_for(Duration d) {
    std::lock_guard<std::mutex> lk(mu_);
    return sleep(d);
}
bool FakeDriverContext::sleep_period(Duration period) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!due_set_) due_ = elapsed_, due_set_ = true;
    due_ += period;
    if (due_ + period < elapsed_) due_ = elapsed_;  // more than a period late: from now, as in a box
    return sleep(due_ - elapsed_);
}

void FakeDriverContext::eos() {
    std::lock_guard<std::mutex> lk(mu_);
    ended_ = ended_ || elapsed_ < stop_at_;  // stopped: not an end of the data
}

void FakeDriverContext::emit_any(std::size_t output, AnyMsg msg) {
    std::lock_guard<std::mutex> lk(mu_);
    if (ended_) throw std::logic_error("fw: driver '" + block_.name + "' emitted after ctx.eos()");
    if (running()) sent_.add(output, std::move(msg));  // a stopped box sends nothing
}

AnyMsg FakeDriverContext::params_any() const {
    if (!params_) throw std::logic_error("fw::testing: '" + block_.name + "' reads its PARAMS; set_params() first");
    return params_;
}

// ---- ReadContext ----
FakeReadContext::FakeReadContext(const std::string& block_name, Time now)
    : detail::ReadState(block_name), ReadContext(detail::ReadState::inv) {
    inv.stamp = now;
}

void FakeReadContext::collect() {
    for (std::size_t j = 0; j < inv.outputs.size(); ++j)
        if (inv.outputs[j]) {
            detail::ReadState::sent.add(j, *inv.outputs[j]);
            inv.outputs[j].reset();
        }
}

void FakeReadContext::next_read(Time now) {
    if (inv.eos) throw std::logic_error("fw::testing: device '" + desc.name + "' called eos(): it is not read again");
    collect();
    inv.stamp = now;
}

// ---- PluginContext ----
struct FakePluginContext::State {
    State(const BlockDescriptor& b, std::string p) : block(b), sent(b), path(std::move(p)) {}
    const BlockDescriptor& block;
    detail::Sent sent;
    std::string path, uri, fragment, root;
    std::optional<InputPortDesc> target;
    std::map<std::size_t, Source> sources;
    AnyMsg params;
    mutable std::mutex mu;  // what follows: the plugin's own threads write it
    Time now;
    ExceptionCount exceptions;
    std::vector<Report> reports;
    std::vector<std::string> warnings;
    std::size_t bytes = 0;
    data::OutputFile output;  // the test's thread, which calls the callbacks
};

FakePluginContext::FakePluginContext(const std::string& block_name, std::string path)
    : s_(std::make_shared<State>(block(block_name), std::move(path))) {
    if (s_->block.kind != BlockKind::fs_plugin)
        throw std::invalid_argument("fw::testing: '" + block_name + "' is no filesystem plugin");
    const std::filesystem::path file(s_->path);
    s_->uri = s_->block.prefix + "://" + file.filename().string();
    s_->root = file.parent_path().string();
}

void FakePluginContext::set_uri(std::string uri) { s_->uri = std::move(uri); }
void FakePluginContext::set_fragment(std::string fragment) { s_->fragment = std::move(fragment); }
void FakePluginContext::set_root(std::string root) { s_->root = std::move(root); }
void FakePluginContext::set_now(Time now) {
    std::lock_guard<std::mutex> lk(s_->mu);
    s_->now = now;
}
void FakePluginContext::set_target(InputPortDesc target) { s_->target = std::move(target); }
void FakePluginContext::set_source(std::size_t input, Source source) { s_->sources[input] = std::move(source); }
void FakePluginContext::set_params_any(AnyMsg m) { s_->params = std::move(m); }

void FakePluginContext::set_exceptions(ExceptionCount n) {
    std::lock_guard<std::mutex> lk(s_->mu);
    s_->exceptions = n;
}

const detail::Sent& FakePluginContext::sent_() const { return s_->sent; }
std::vector<Report> FakePluginContext::reports() const {
    std::lock_guard<std::mutex> lk(s_->mu);
    return s_->reports;
}
std::vector<std::string> FakePluginContext::warnings() const {
    std::lock_guard<std::mutex> lk(s_->mu);
    return s_->warnings;
}
std::size_t FakePluginContext::bytes_written() const {
    std::lock_guard<std::mutex> lk(s_->mu);
    return s_->bytes += s_->output.take_written();
}
void FakePluginContext::end_output() {
    wrote(s_->output.take_written());
    if (std::string why = s_->output.end(true); !why.empty()) report(Health::error, std::move(why));
}

const std::string& FakePluginContext::uri() const { return s_->uri; }
const std::string& FakePluginContext::path() const { return s_->path; }
const std::string& FakePluginContext::fragment() const { return s_->fragment; }
const BlockDescriptor& FakePluginContext::descriptor() const { return s_->block; }
const std::string& FakePluginContext::root() const { return s_->root; }
const InputPortDesc& FakePluginContext::target() const {
    if (!s_->target)
        throw std::logic_error("fw::testing: plugin '" + s_->block.name + "' asks what it feeds; set_target() first");
    return *s_->target;
}
PluginContext::Source FakePluginContext::source(std::size_t input) const {
    const auto it = s_->sources.find(input);
    return it == s_->sources.end() ? Source{} : it->second;
}
Time FakePluginContext::now() const {
    std::lock_guard<std::mutex> lk(s_->mu);
    return s_->now;
}
void FakePluginContext::report(Health h, std::string message) {
    std::lock_guard<std::mutex> lk(s_->mu);
    s_->reports.push_back({h, std::move(message)});
}
ExceptionCount FakePluginContext::exceptions() const {
    std::lock_guard<std::mutex> lk(s_->mu);
    return s_->exceptions;
}
void FakePluginContext::warn(const std::string& message) {
    std::lock_guard<std::mutex> lk(s_->mu);
    s_->warnings.push_back(message);
}
void FakePluginContext::wrote(std::size_t bytes) {
    std::lock_guard<std::mutex> lk(s_->mu);
    s_->bytes += bytes;
}
void FakePluginContext::in_callback(const char* what) const {
    if (kept_)
        throw std::logic_error(std::string("fw: ctx.") + what +
                               "() is for a plugin's callbacks, and keep() gave this context to its own threads");
}
std::ostream& FakePluginContext::output() {
    in_callback("output");
    return s_->output.stream(s_->path);
}
void FakePluginContext::write_file(std::string_view content) {
    in_callback("write_file");
    s_->output.replace(s_->path, content);
}
std::shared_ptr<PluginContext> FakePluginContext::keep() const {
    return std::shared_ptr<PluginContext>(new FakePluginContext(s_));
}

void FakePluginContext::emit_any(std::size_t output, std::shared_ptr<const void> payload) {
    if (output >= s_->block.outputs.size())
        throw std::out_of_range("fw: plugin '" + s_->block.name + "': no such output");
    s_->sent.add(output, AnyMsg{s_->block.outputs[output].type, now(), nullptr, std::move(payload)});
}
AnyMsg FakePluginContext::params_any() const {
    if (!s_->params)
        throw std::logic_error("fw::testing: '" + s_->block.name + "' reads its PARAMS; set_params() first");
    return s_->params;
}

}  // namespace fw::testing
