// The tree executor (§4.13, M8 S3): built-in nodes against BT.CPP 4.11's tick() / halt(), the blackboard, leaf
// calls, InOut copies, halt, timers, framework ticks and their merging. Trees are compiled by the load-time checks
// and run with a fake host (manual clock).

#include <unistd.h>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"
#include "fw/fw.hpp"
#include "fw/tree_file.hpp"
#include "../src/bt_exec.hpp"
#include "../src/model.hpp"
#include "../src/tree_eos.hpp"

namespace {

using fw::bt::Status;
namespace fs = std::filesystem;

std::vector<std::string> g_log;
std::map<std::string, std::deque<Status>> g_script;  // per id: what it returns next (the last one repeats)

Status next(const std::string& id) {
    auto& q = g_script[id];
    if (q.empty()) return Status::SUCCESS;
    const Status s = q.front();
    if (q.size() > 1) q.pop_front();
    return s;
}

Status act(const std::string& id) {
    g_log.push_back(id);
    return next(id);
}
Status cond(const std::string& id) {
    g_log.push_back(id);
    return next(id);
}
struct Job {
    Status start(const std::string& id) {
        g_log.push_back(id + ".start");
        return next(id);
    }
    Status running(const std::string& id) {
        g_log.push_back(id + ".run");
        return next(id);
    }
    void halted(fw::Optional<const std::string&> id, fw::Optional<int>& out) {
        g_log.push_back((id ? *id : std::string("?")) + ".halt");
        out = -1;
    }
};
Status running_cond() { return Status::RUNNING; }  // a condition may not return RUNNING
Status boom(int& y) {
    y = 1;
    throw std::runtime_error("boom");
}
Status inc(const int& x, int& y) {
    y = x + 1;
    return Status::SUCCESS;
}
Status need(const int& x, fw::Optional<const int&> o, int& y) {
    y = x * 10 + (o ? *o : 0);
    return Status::SUCCESS;
}
const void* g_addr = nullptr;
Status bump(fw::InOut<int>& n) {
    if (n) *n += 1;
    else n.emplace(1);
    g_addr = &*n;
    return Status::SUCCESS;
}
int g_seen = 0;
Status bump_seen(const int& before, fw::InOut<int>& n) {  // the same key twice: n must be a copy
    *n = 99;
    g_seen = before;
    return Status::SUCCESS;
}
struct Turn {  // halted writes its InOut port
    Status start() { return Status::RUNNING; }
    Status running() { return Status::RUNNING; }
    void halted(fw::InOut<int>& n) { n.emplace(-1); }
};
struct Life {
    void configure(const std::string& id) {
        g_log.push_back(id + ".configure");
        if (id == "bad") throw std::runtime_error("no device");
    }
    void activate(const std::string& id) { g_log.push_back(id + ".activate"); }
    void deactivate(const std::string& id) { g_log.push_back(id + ".deactivate"); }
    void cleanup(const std::string& id) { g_log.push_back(id + ".cleanup"); }
    Status tick() { return Status::SUCCESS; }
};

}  // namespace

FW_REGISTER_BT_ACTION(act, INPUTS(("id", std::string, latest)));
FW_REGISTER_BT_CONDITION(cond, INPUTS(("id", std::string, latest)));
FW_REGISTER_BT_ACTION_CLASS(Job, INPUTS(("id", std::string, latest)), OUTPUTS(("out", int)),
                            ON_START(&Job::start, USES("id")), ON_RUNNING(&Job::running, USES("id")),
                            ON_HALTED(&Job::halted, USES("id"), EMITS("out")));
FW_REGISTER_BT_ACTION_CLASS(Turn, INPUTS(("n", int, inout)), ON_START(&Turn::start), ON_RUNNING(&Turn::running),
                            ON_HALTED(&Turn::halted, USES("n")));
FW_REGISTER_BT_CONDITION(running_cond);
FW_REGISTER_BT_ACTION(boom, OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(inc, INPUTS(("x", int, latest)), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(need, INPUTS(("x", int, latest), ("o", int, latest, INIT(7))), OUTPUTS(("y", int)));
FW_REGISTER_BT_ACTION(bump, INPUTS(("n", int, inout)));
FW_REGISTER_BT_ACTION(bump_seen, INPUTS(("before", int, latest), ("n", int, inout)));
FW_REGISTER_BT_ACTION_CLASS(Life, INPUTS(("id", std::string, latest)), ON_TICK(&Life::tick),
                            ON_CONFIGURE(&Life::configure, USES("id")), ON_ACTIVATE(&Life::activate, USES("id")),
                            ON_DEACTIVATE(&Life::deactivate, USES("id")), ON_CLEANUP(&Life::cleanup, USES("id")));

namespace {

constexpr std::int64_t kMs = 1000000;

struct Project {
    fs::path root = fs::temp_directory_path() / ("fw_bt_exec_test_" + std::to_string(getpid()));
    Project() {
        fs::create_directories(root / "graphs" / "trees");
        std::ofstream(root / "package.xml") << "<package/>";
    }
    ~Project() { fs::remove_all(root); }
    std::string graphs() const { return (root / "graphs").string(); }
    void write(const std::string& rel, const std::string& text) const { std::ofstream(root / "graphs" / rel) << text; }
};

struct Host : fw::internal::TreeHost {
    fw::Time t{0};
    std::vector<std::pair<std::size_t, fw::AnyMsg>> sent;
    struct Done {
        Status result;
        std::uint64_t seq, ticks;
    };
    std::vector<Done> done;
    std::vector<std::string> errors;
    bool trace = false;
    fw::Time now() override { return t; }
    void emit(std::size_t o, const fw::AnyMsg& m) override { sent.emplace_back(o, m); }
    void status(Status r, std::uint64_t seq, std::uint64_t ticks) override { done.push_back({r, seq, ticks}); }
    void* resource(std::size_t, bool) override { return nullptr; }
    fw::Context* context() override { return nullptr; }
    bool tracing() override { return trace; }
    void leaf_error(std::size_t, LeafError, const std::string& what) override { errors.push_back(what); }
};

// A tree run by the executor; `go` (trigger) is its tick source. head: more top-level keys (inputs come after go)
struct Run {
    Project p;
    Host host;
    std::shared_ptr<const fw::internal::TreePlan> plan;
    std::unique_ptr<fw::internal::TreeExec> ex;

    explicit Run(const std::string& root, const std::string& inputs = {}, const std::string& head = {},
                 const std::vector<std::pair<std::string, std::string>>& files = {}) {
        for (const auto& [rel, text] : files) p.write(rel, text);
        const std::string text = "version: 1\ninputs:\n  go: { type: fw/int32, mode: trigger, queue: { depth: 1, policy: "
                                 "drop_oldest } }\n" + inputs + head + "root:\n  " + root + "\n";
        auto r = fw::parse_tree_text(text, p.graphs(), "trees/t.tree.yaml");
        for (const auto& e : r.errors) std::printf("    parse: %s\n", e.c_str());
        if (!r.tree) {
            ++fwtest::failures();
            return;
        }
        fw::GraphSpec g;
        g.add_tree("nav", r.tree);
        fw::LoadReport rep;
        fw::internal::expand_trees(g, rep);
        for (const auto& e : rep.errors) std::printf("    check: %s\n", e.c_str());
        plan = g.blocks[0].plan;
        if (!plan) {
            ++fwtest::failures();
            return;
        }
        ex = std::make_unique<fw::internal::TreeExec>(plan, host);
        ex->configure();
        ex->activate();
        g_log.clear();
        g_script.clear();
    }
    explicit operator bool() const { return ex != nullptr; }
    Status tick() { return ex->tick(host.t); }
    void at(std::int64_t ms) { host.t = fw::Time{ms * kMs}; }
    std::size_t node(const std::string& path) const {
        for (std::size_t i = 0; i < plan->nodes.size(); ++i)
            if (plan->nodes[i].path == path) return i;
        std::printf("    no node %s\n", path.c_str());
        return 0;
    }
    std::size_t slot(const std::string& name) const {
        for (std::size_t i = 0; i < plan->slots.size(); ++i)
            if (plan->slots[i].name == name) return i;
        std::printf("    no key %s\n", name.c_str());
        return 0;
    }
    int value(const std::string& key) const {
        const auto& k = ex->key(slot(key));
        return k.value ? *static_cast<const int*>(k.value.data.get()) : -12345;
    }
};

// The calls since the last time, space separated
std::string calls() {
    std::string r;
    for (const auto& s : g_log) r += (r.empty() ? "" : " ") + s;
    g_log.clear();
    return r;
}

bool log_is(const std::string& want) {
    const std::string got = calls();
    if (got == want) return true;
    std::printf("    calls: '%s', want '%s'\n", got.c_str(), want.c_str());
    return false;
}

void script(const std::string& id, std::deque<Status> s) { g_script[id] = std::move(s); }

fw::AnyMsg int_msg(int v, std::int64_t stamp = 0) {
    return fw::AnyMsg{fw::type_id<int>(), fw::Time{stamp}, nullptr, std::make_shared<int>(v)};
}

const Status R = Status::RUNNING, S = Status::SUCCESS, F = Status::FAILURE;

}  // namespace

// ---- Control nodes ----

TEST_CASE(sequence_and_fallback) {
    Run t("Sequence: { children: [ act: { id: a }, Job: { id: b }, act: { id: c } ] }");
    CHECK(bool(t));
    if (!t) return;
    script("b", {R, S});
    CHECK(t.tick() == R && log_is("a b.start"));
    CHECK(t.tick() == S && log_is("b.run c"));  // resumes at b
    CHECK(t.host.done.size() == 1 && t.host.done[0].result == S && t.host.done[0].seq == 2 && t.host.done[0].ticks == 2);
    script("a", {F});
    CHECK(t.tick() == F && log_is("a"));
    CHECK(!t.ex->wants_tick());  // a plain Sequence never gives the flow back

    Run f("Fallback: { children: [ act: { id: a }, act: { id: b }, act: { id: c } ] }");
    script("a", {F});
    CHECK(f.tick() == S && log_is("a b"));
    script("b", {F});
    script("c", {F});
    CHECK(f.tick() == F && log_is("a b c"));
}

TEST_CASE(async_and_memory_sequences_give_the_flow_back) {
    Run a("AsyncSequence: { children: [ act: { id: a }, act: { id: b } ] }");
    if (!a) return;
    CHECK(a.tick() == R && log_is("a") && a.ex->wants_tick());
    CHECK(a.tick() == S && log_is("b") && !a.ex->wants_tick());

    Run m("SequenceWithMemory: { children: [ act: { id: a }, act: { id: b }, act: { id: c } ] }");
    script("b", {F, S});
    CHECK(m.tick() == R && log_is("a") && m.ex->wants_tick());
    CHECK(m.tick() == F && log_is("b"));
    CHECK(m.tick() == R && log_is("b"));  // from the failed child, not from a
    CHECK(m.tick() == S && log_is("c"));

    Run af("AsyncFallback: { children: [ act: { id: a }, act: { id: b } ] }");
    script("a", {F});
    CHECK(af.tick() == R && log_is("a") && af.ex->wants_tick());
    CHECK(af.tick() == S && log_is("b"));
}

TEST_CASE(reactive_nodes_halt_the_running_child) {
    Run t("ReactiveSequence: { children: [ cond: { id: c }, Job: { id: j } ] }");
    if (!t) return;
    script("j", {R});
    CHECK(t.tick() == R && log_is("c j.start"));
    CHECK(t.tick() == R && log_is("c j.run"));
    script("c", {F});
    CHECK(t.tick() == F && log_is("c j.halt"));
    CHECK(t.ex->node_status(t.node("Job")) == Status::IDLE);

    Run f("ReactiveFallback: { children: [ cond: { id: c }, Job: { id: j } ] }");
    script("c", {F});
    script("j", {R});
    CHECK(f.tick() == R && log_is("c j.start"));
    script("c", {S});
    CHECK(f.tick() == S && log_is("c j.halt"));
}

TEST_CASE(parallel_thresholds) {
    Run t("Parallel: { success_count: 2, children: [ act: { id: a }, Job: { id: j }, act: { id: b } ] }");
    if (!t) return;
    script("j", {R});
    CHECK(t.tick() == S && log_is("a j.start b j.halt"));  // two successes: the running one is halted

    Run f("Parallel: { children: [ act: { id: a }, Job: { id: j } ] }");  // all must succeed, 1 failure fails
    script("a", {F});
    CHECK(f.tick() == F && log_is("a"));

    Run c("Parallel: { children: [ act: { id: a }, Job: { id: j } ] }");
    script("j", {R, S});
    CHECK(c.tick() == R && log_is("a j.start"));
    CHECK(c.tick() == S && log_is("j.run"));  // a completed: not ticked again

    Run all("ParallelAll: { max_failures: 1, children: [ act: { id: a }, Job: { id: j } ] }");
    script("a", {F});
    script("j", {R, S});
    CHECK(all.tick() == R && log_is("a j.start"));
    CHECK(all.tick() == F && log_is("j.run"));  // waits for all, then counts failures
}

TEST_CASE(if_then_else_and_while_do_else) {
    Run t("IfThenElse: { children: [ cond: { id: c }, Job: { id: j }, act: { id: e } ] }");
    if (!t) return;
    script("j", {R, S});
    CHECK(t.tick() == R && log_is("c j.start"));
    CHECK(t.tick() == S && log_is("j.run"));  // the condition is not ticked again
    script("c", {F});
    CHECK(t.tick() == S && log_is("c e"));

    Run two("IfThenElse: { children: [ cond: { id: c }, act: { id: a } ] }");
    script("c", {F});
    CHECK(two.tick() == F && log_is("c"));

    Run w("WhileDoElse: { children: [ cond: { id: c }, Job: { id: j }, act: { id: e } ] }");
    script("j", {R});
    CHECK(w.tick() == R && log_is("c j.start"));
    CHECK(w.tick() == R && log_is("c j.run"));  // the condition is ticked every time
    script("c", {F});
    script("e", {F});
    CHECK(w.tick() == F && log_is("c j.halt e"));
}

TEST_CASE(switch_follows_its_variable) {
    Run t("Switch2: { variable: \"{k}\", case_1: 1, case_2: 2, children: [ Job: { id: one }, Job: { id: two }, "
          "act: { id: def } ] }",
          "  k: { type: fw/int32 }\n");
    if (!t) return;
    CHECK(t.tick() == S && log_is("def"));  // no value: default
    t.ex->set_input(1, int_msg(2));
    script("two", {R});
    CHECK(t.tick() == R && log_is("two.start"));
    t.ex->set_input(1, int_msg(1));
    script("one", {R});
    CHECK(t.tick() == R && log_is("two.halt one.start"));  // another branch: the running one is halted
    t.ex->set_input(1, int_msg(5));
    CHECK(t.tick() == S && log_is("one.halt def"));
}

// ---- Decorators ----

TEST_CASE(inverter_force_and_loops) {
    Run i("Inverter: { child: { act: { id: a } } }");
    if (!i) return;
    CHECK(i.tick() == F && log_is("a"));
    Run fs("ForceSuccess: { child: { act: { id: a } } }");
    script("a", {F});
    CHECK(fs.tick() == S);
    Run ff("ForceFailure: { child: { act: { id: a } } }");
    CHECK(ff.tick() == F);

    Run r("Repeat: { num_cycles: 3, child: { act: { id: a } } }");
    CHECK(r.tick() == R && log_is("a") && r.ex->wants_tick());  // gives the flow back between cycles
    CHECK(r.tick() == R && log_is("a"));
    CHECK(r.tick() == S && log_is("a") && !r.ex->wants_tick());
    CHECK(r.host.done.size() == 1 && r.host.done[0].ticks == 3);

    Run rf("Repeat: { num_cycles: 3, child: { act: { id: a } } }");
    script("a", {S, F, S});
    CHECK(rf.tick() == R);
    CHECK(rf.tick() == F);
    CHECK(rf.tick() == R && log_is("a a a"));  // the count starts over after a failure

    Run t("RetryUntilSuccessful: { num_attempts: 3, child: { act: { id: a } } }");
    script("a", {F, F, S});
    CHECK(t.tick() == R && t.ex->wants_tick());
    CHECK(t.tick() == R);
    CHECK(t.tick() == S && log_is("a a a"));
    Run t2("RetryUntilSuccessful: { num_attempts: 2, child: { act: { id: a } } }");
    script("a", {F});
    CHECK(t2.tick() == R);
    CHECK(t2.tick() == F && log_is("a a"));

    Run forever("Repeat: { num_cycles: -1, child: { Job: { id: j } } }");
    script("j", {R});
    CHECK(forever.tick() == R && log_is("j.start") && !forever.ex->wants_tick());  // RUNNING child: no wake

    Run k("KeepRunningUntilFailure: { child: { act: { id: a } } }");
    script("a", {S, S, F});
    CHECK(k.tick() == R && k.ex->wants_tick());  // fw asks for the next tick (BT.CPP polls)
    CHECK(k.tick() == R);
    CHECK(k.tick() == F && log_is("a a a"));
}

TEST_CASE(run_once_and_skipped_roots) {
    Run t("RunOnce: { child: { act: { id: a } } }");
    if (!t) return;
    CHECK(t.tick() == S && log_is("a"));
    CHECK(t.tick() == Status::SKIPPED && log_is(""));
    CHECK(t.host.done.size() == 1);  // a SKIPPED root sends no status
    t.ex->halt(t.host.t);
    CHECK(t.tick() == Status::SKIPPED);  // halt does not reset it
    t.ex->deactivate();
    t.ex->activate();
    CHECK(t.tick() == S && log_is("a"));  // activate does

    Run k("RunOnce: { then_skip: false, child: { act: { id: a } } }");
    script("a", {F});
    CHECK(k.tick() == F && log_is("a"));
    CHECK(k.tick() == F && log_is(""));  // what it returned, without ticking the child
}

TEST_CASE(skip_unless_updated_and_wait_value_update) {
    Run t("SkipUnlessUpdated: { entry: g, child: { act: { id: a } } }", "  g: { type: fw/int32 }\n");
    if (!t) return;
    CHECK(t.tick() == Status::SKIPPED && log_is(""));  // no value: not updated
    t.ex->set_input(1, int_msg(1));
    CHECK(t.tick() == S && log_is("a"));
    CHECK(t.tick() == Status::SKIPPED && log_is(""));
    t.ex->set_input(1, int_msg(1));  // the same value is a write too
    CHECK(t.tick() == S && log_is("a"));

    Run w("WaitValueUpdate: { entry: g, child: { Job: { id: j } } }", "  g: { type: fw/int32 }\n");
    CHECK(w.tick() == R && log_is(""));
    w.ex->set_input(1, int_msg(1));
    script("j", {R, S});
    CHECK(w.tick() == R && log_is("j.start"));
    CHECK(w.tick() == S && log_is("j.run"));  // a running child: no check

    Run i("Sequence: { children: [ SkipUnlessUpdated: { entry: g, child: { act: { id: a } } }, act: { id: b } ] }",
          "  g: { type: fw/int32, init: 3 }\n");
    CHECK(i.tick() == S && log_is("a b"));  // an init is a write
    CHECK(i.tick() == S && log_is("b"));
}

TEST_CASE(skipped_children_and_constant_leaves) {
    // Sequence / Fallback step over SKIPPED children; all SKIPPED is SKIPPED
    Run t("Sequence: { children: [ RunOnce: { child: { AlwaysSuccess: {} } }, act: { id: a } ] }");
    if (!t) return;
    CHECK(t.tick() == S && log_is("a"));
    CHECK(t.tick() == S && log_is("a"));  // RunOnce is SKIPPED now
    Run all("Fallback: { children: [ RunOnce: { child: { AlwaysFailure: {} } } ] }");
    CHECK(all.tick() == F);
    CHECK(all.tick() == Status::SKIPPED);
    // Parallel counts SKIPPED towards a default success threshold; Inverter passes it up
    Run par("Parallel: { children: [ RunOnce: { child: { AlwaysSuccess: {} } }, act: { id: a } ] }");
    CHECK(par.tick() == S);
    CHECK(par.tick() == S && log_is("a a"));
    Run inv("Inverter: { child: { RunOnce: { child: { AlwaysSuccess: {} } } } }");
    CHECK(inv.tick() == F);
    CHECK(inv.tick() == Status::SKIPPED);
    // halt reaches a running leaf inside a SubTree
    const std::string sub = "version: 1\nroot:\n  Job: { id: deep }\n";
    Run h("SubTree: { tree: trees/deep.tree.yaml, name: d }", "", "", {{"trees/deep.tree.yaml", sub}});
    script("deep", {R});
    CHECK(h.tick() == R && log_is("deep.start"));
    h.ex->halt(h.host.t);
    CHECK(log_is("deep.halt") && h.ex->node_status(h.node("d/Job")) == Status::IDLE);
}

// ---- Timers ----

TEST_CASE(delay_sleep_and_timeout) {
    Run d("Delay: { delay: 100ms, child: { act: { id: a } } }");
    if (!d) return;
    CHECK(d.tick() == R && log_is("") && d.ex->next_deadline() && d.ex->next_deadline()->ns == 100 * kMs);
    d.at(50);
    CHECK(d.tick() == R && log_is(""));
    d.at(100);
    CHECK(d.tick() == S && log_is("a") && !d.ex->next_deadline());
    CHECK(d.tick() == R && d.ex->next_deadline()->ns == 200 * kMs);  // starts over

    Run s("Sleep: { duration: 50ms }");
    CHECK(s.tick() == R);
    s.at(49);
    CHECK(s.tick() == R);
    s.at(60);
    CHECK(s.tick() == S && !s.ex->next_deadline());

    Run t("Timeout: { duration: 100ms, child: { Job: { id: j } } }");
    script("j", {R});
    CHECK(t.tick() == R && log_is("j.start") && t.ex->next_deadline()->ns == 100 * kMs);
    t.at(100);
    CHECK(t.tick() == F && log_is("j.halt") && !t.ex->next_deadline());  // halted in the tick, not ticked
    CHECK(t.tick() == R && log_is("j.start"));

    Run z("Timeout: { duration: 0, child: { Job: { id: j } } }");
    script("j", {R});
    CHECK(z.tick() == R && !z.ex->next_deadline());  // 0: no timeout

    // The clock jumps back: running timers start over from now
    Run b("Sleep: { duration: 50ms }");
    b.at(1000);
    CHECK(b.tick() == R && b.ex->next_deadline()->ns == 1050 * kMs);
    b.ex->clock_reset(fw::Time{10 * kMs});
    CHECK(b.ex->next_deadline()->ns == 60 * kMs);

    // Halting a waiting node cancels its timer
    Run h("Delay: { delay: 100ms, child: { act: { id: a } } }");
    CHECK(h.tick() == R && h.ex->next_deadline());
    h.ex->halt(h.host.t);
    CHECK(!h.ex->next_deadline());
}

TEST_CASE(leaf_outputs_stamps_and_root_outputs) {
    Run t("Sequence: { children: [ inc: { x: \"{x}\", y: \"{mid}\" }, inc: { x: \"{mid}\", y: \"{out}\" } ] }",
          "  x: { type: fw/int32 }\n", "outputs:\n  out: { type: fw/int32 }\n");
    if (!t) return;
    t.ex->set_input(1, int_msg(1, 5));
    t.at(9);
    CHECK(t.ex->tick(fw::Time{777}) == S);
    CHECK(t.value("mid") == 2 && t.value("out") == 3);
    CHECK(t.host.sent.size() == 1 && t.host.sent[0].first == 0);  // only the root output is sent
    if (!t.host.sent.empty()) CHECK(t.host.sent[0].second.stamp.ns == 777);  // the tick's stamp
    CHECK(t.ex->key(t.slot("mid")).seq == 1);
}

TEST_CASE(missing_inputs_init_bad_status_and_exceptions) {
    Run t("Sequence: { children: [ need: { x: \"{x}\", y: \"{y}\" } ] }", "  x: { type: fw/int32 }\n");
    if (!t) return;
    const auto leaf = t.node("need");
    CHECK(t.tick() == F && t.ex->stats(leaf).missing_input.get() == 1);  // x has no value: not called
    t.ex->set_input(1, int_msg(2));
    CHECK(t.tick() == S && t.value("y") == 27);  // o: not connected, its INIT (7)

    Run b("running_cond: {}");
    CHECK(b.tick() == F && b.ex->stats(0).bad_status.get() == 1 && !b.host.errors.empty());

    Run e("boom: { y: \"{y}\" }", "", "outputs:\n  y: { type: fw/int32 }\n");
    CHECK(e.tick() == F && e.ex->stats(0).exceptions.get() == 1);
    CHECK(e.host.sent.empty() && e.value("y") == -12345);  // nothing written
    CHECK(!e.host.errors.empty() && e.host.errors[0].find("boom") != std::string::npos);
}

TEST_CASE(inout_in_place_or_a_copy) {
    Run t("bump: { n: \"{n}\" }", "", "blackboard:\n  n: { type: fw/int32 }\n");
    if (!t) return;
    CHECK(t.tick() == S && t.value("n") == 1);
    const void* first = g_addr;
    CHECK(t.tick() == S && t.value("n") == 2);
    CHECK(g_addr == first);  // the key held it alone: modified in place

    Run o("bump: { n: \"{n}\" }", "", "outputs:\n  n: { type: fw/int32 }\n");
    CHECK(o.tick() == S);
    const void* sent = g_addr;
    CHECK(o.tick() == S && o.value("n") == 2);
    CHECK(g_addr != sent);  // the host still holds what was sent: a copy
    CHECK(o.host.sent.size() == 2 && *static_cast<const int*>(o.host.sent[0].second.data.get()) == 1);

    Run two("bump_seen: { before: \"{n}\", n: \"{n}\" }", "", "blackboard:\n  n: { type: fw/int32, init: 5 }\n");
    CHECK(two.tick() == S && g_seen == 5 && two.value("n") == 99);  // the other port kept its value
}

TEST_CASE(set_blackboard_copies_and_writes) {
    Run t("Sequence: { children: [ SetBlackboard: { value: 4, output_key: a }, SetBlackboard: { value: \"{a}\", "
          "output_key: out }, inc: { x: \"{out}\", y: \"{c}\" } ] }",
          "", "outputs:\n  out: { type: fw/int32 }\nblackboard:\n  a: { type: fw/int32 }\n");
    if (!t) return;
    CHECK(t.tick() == S);
    CHECK(t.value("a") == 4 && t.value("out") == 4 && t.value("c") == 5);
    CHECK(t.host.sent.size() == 1);
    CHECK(t.ex->key(t.slot("a")).value.data == t.ex->key(t.slot("out")).value.data);  // shared, not copied
}

// ---- Halt and lifecycle ----

TEST_CASE(halt_deactivate_and_activate) {
    Run t("Sequence: { children: [ act: { id: a }, Job: { id: j, out: \"{o}\" } ] }", "",
          "outputs:\n  o: { type: fw/int32 }\nblackboard:\n  k: { type: fw/int32, init: 3 }\n");
    if (!t) return;
    script("j", {R});
    CHECK(t.tick() == R && log_is("a j.start") && t.ex->root_running_since());
    t.host.t = fw::Time{42};
    t.ex->deactivate();  // halts (ON_HALTED's outputs are sent, stamp: now), then clears the blackboard
    CHECK(log_is("j.halt"));
    CHECK(t.host.sent.size() == 1 && t.host.sent[0].second.stamp.ns == 42);
    CHECK(!t.ex->key(t.slot("k")).value && !t.ex->key(t.slot("o")).value && !t.ex->root_running_since());
    t.ex->activate();
    CHECK(t.value("k") == 3 && t.ex->key(t.slot("k")).seq == 1);
    CHECK(t.tick() == R && log_is("a j.start"));  // from the start

    Run l("Sequence: { children: [ Life: { id: one }, Sequence: { children: [ Life: { id: two } ] } ] }");
    CHECK(log_is(""));
    l.ex->deactivate();
    l.ex->cleanup();
    CHECK(log_is("one.deactivate two.deactivate one.cleanup two.cleanup"));
    l.ex->configure();
    l.ex->activate();
    CHECK(log_is("one.configure two.configure one.activate two.activate"));

    Project p;
    auto r = fw::parse_tree_text("version: 1\ninputs:\n  go: { type: fw/int32, mode: trigger, queue: { depth: 1, "
                                 "policy: drop_oldest } }\nroot:\n  Sequence: { children: [ Life: { id: ok }, Life: "
                                 "{ name: dev, id: bad } ] }\n",
                                 p.graphs(), "trees/t.tree.yaml");
    if (!r.tree) return;
    fw::GraphSpec g;
    g.add_tree("nav", r.tree);
    fw::LoadReport rep;
    fw::internal::expand_trees(g, rep);
    Host host;
    fw::internal::TreeExec ex(g.blocks[0].plan, host);
    std::string what;
    try {
        ex.configure();
    } catch (const std::exception& e) {
        what = e.what();
    }
    CHECK(what.find("node 'dev' (Life): ON_CONFIGURE threw: no device") != std::string::npos);
}

// T5: which outputs a halt can send (tree_eos.hpp): ON_HALTED's EMITS and InOut ports, through their keys, when the
// key is a root output; never status
TEST_CASE(tree_halt_outputs_follow_the_halted_handlers) {
    auto h = [](const Run& r) {
        return fw::internal::tree_halt_outputs(*r.plan, r.plan->output_slots.size() + 1);  // + status
    };
    const std::string outs = "outputs:\n  o: { type: fw/int32 }\n  p: { type: fw/int32 }\n";
    {  // EMITS("out") to the root's output o; p is written by an action only
        Run t("Sequence: { children: [ inc: { x: 1, y: \"{p}\" }, Job: { id: j, out: \"{o}\" } ] }", "", outs);
        if (!t) return;
        CHECK((h(t) == std::vector<char>{1, 0, 0}));
    }
    {  // out not connected (kNoSlot), or to a key that is not an output
        Run t("Job: { id: j }", "", outs);
        if (!t) return;
        CHECK((h(t) == std::vector<char>{0, 0, 0}));
        Run k("Job: { id: j, out: \"{private}\" }", "", outs + "blackboard:\n  private: { type: fw/int32 }\n");
        if (!k) return;
        CHECK((h(k) == std::vector<char>{0, 0, 0}));
    }
    {  // an InOut port its halted handler USES
        Run t("Turn: { n: \"{p}\" }", "", outs);
        if (!t) return;
        CHECK((h(t) == std::vector<char>{0, 1, 0}));
    }
    {  // inside a SubTree: through the alias to the parent's output
        const std::string sub = "version: 1\noutputs:\n  y: { type: fw/int32 }\nroot:\n  Job: { id: j, out: \"{y}\" }\n";
        Run t("SubTree: { tree: trees/sub.tree.yaml, name: s, y: \"{p}\" }", "", outs, {{"trees/sub.tree.yaml", sub}});
        if (!t) return;
        CHECK((h(t) == std::vector<char>{0, 1, 0}));
    }
}

TEST_CASE(subtree_aliases_and_private_keys) {
    const std::string sub = R"(
version: 1
inputs:
  x: { type: fw/int32 }
  bias: { type: fw/int32, init: 100 }
outputs:
  y: { type: fw/int32 }
root:
  Sequence: { children: [ inc: { x: "{x}", y: "{y}" }, inc: { x: "{bias}", y: "{b}" } ] }
)";
    Run t("Sequence: { children: [ SubTree: { tree: trees/sub.tree.yaml, name: s, x: \"{v}\", y: \"{out}\" }, SubTree: "
          "{ tree: trees/sub.tree.yaml, name: s2, x: 7 } ] }",
          "  v: { type: fw/int32 }\n", "outputs:\n  out: { type: fw/int32 }\n", {{"trees/sub.tree.yaml", sub}});
    if (!t) return;
    t.ex->set_input(1, int_msg(1));
    CHECK(t.tick() == S);
    CHECK(t.value("out") == 2 && t.host.sent.size() == 1);  // written inside the SubTree, sent as the root's output
    CHECK(t.value("s/b") == 101 && t.value("s2/b") == 101);   // each instance its own keys
    CHECK(t.value("s2/y") == 8);                             // its literal input; its output stays private
    CHECK(t.node("s/inc") > t.node("s") && t.node("s2/inc") > t.node("s/inc_2"));  // preorder, instance paths
    // The remapped interface keys are aliases of the parent's; a literal input is the instance's own key (S6d L2)
    const auto aliases = [&](const std::string& name) {
        for (const auto& sl : t.plan->slots)
            if (sl.name == name) return sl.aliases;
        return std::vector<std::string>{"(none)"};
    };
    CHECK((aliases("v") == std::vector<std::string>{"s/x"}) && (aliases("out") == std::vector<std::string>{"s/y"}));
    CHECK(aliases("s2/x").empty() && aliases("s/b").empty());
    // What runs: the tree file, then the SubTree's once although it runs twice
    CHECK(t.plan->files.size() == 2 && t.plan->files[0].path == "trees/t.tree.yaml" &&
          t.plan->files[1].path == "trees/sub.tree.yaml" && t.plan->files[1].sha256.size() == 64);
}

TEST_CASE(stats_and_trace) {
    Run t("Sequence: { children: [ act: { id: a }, Job: { id: j } ] }");
    if (!t) return;
    t.host.trace = true;
    script("j", {R, S});
    CHECK(t.tick() == R);
    auto tr = t.ex->take_trace();
    // Sequence RUNNING, act SUCCESS, Job RUNNING
    CHECK(tr.size() == 3 && tr[0] == std::make_pair(std::uint32_t{0}, R) && tr[1] == std::make_pair(std::uint32_t{1}, S) &&
          tr[2] == std::make_pair(std::uint32_t{2}, R));
    CHECK(t.tick() == S);
    tr = t.ex->take_trace();
    // Job SUCCESS, children reset (act was IDLE already? no: SUCCESS -> IDLE), Job -> IDLE, Sequence SUCCESS -> IDLE
    CHECK(!tr.empty() && tr.back() == std::make_pair(std::uint32_t{0}, Status::IDLE));
    const auto& js = t.ex->stats(t.node("Job"));
    CHECK(js.ticks.get() == 2 && js.running.get() == 1 && js.success.get() == 1 && js.last_tick.load() == 2);
    CHECK(t.ex->stats(t.node("act")).last_tick.load() == 1);  // not ticked in the second one (G3)
    t.host.trace = false;
    CHECK(t.tick() == S && t.ex->take_trace().empty());
}

// A decorator sets itself RUNNING before ticking its child; when it then returns SKIPPED the trace says so (§6 M9
// S1b-2: a replay would otherwise take the RUNNING for what it returned)
TEST_CASE(trace_says_skipped) {
    Run t("Sequence: { children: [ ForceSuccess: { child: { SkipUnlessUpdated: { entry: g, child: { act: { id: a } } } } }, "
          "act: { id: b } ] }",
          "  g: { type: fw/int32 }\n");
    if (!t) return;
    t.host.trace = true;
    CHECK(t.tick() == S && log_is("b"));
    const auto tr = t.ex->take_trace();
    const auto fs = static_cast<std::uint32_t>(t.node("ForceSuccess"));
    const auto su = static_cast<std::uint32_t>(t.node("SkipUnlessUpdated"));
    auto at = [&](std::uint32_t n, Status s) {
        return std::find(tr.begin(), tr.end(), std::make_pair(n, s)) - tr.begin();
    };
    const auto n = static_cast<std::ptrdiff_t>(tr.size());
    CHECK(at(su, Status::SKIPPED) < n && at(fs, Status::RUNNING) < at(fs, Status::SKIPPED) && at(fs, Status::SKIPPED) < n);
    CHECK(t.ex->stats(fs).last_result.load() == static_cast<std::uint8_t>(Status::SKIPPED));
}

int main() { return fwtest::run_all(); }
