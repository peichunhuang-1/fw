// Container::Core: lifecycle callbacks, the files blocks open, plugins and hot reload. Its methods in the sections
// "lifecycle callbacks" and "drivers", which container_core.hpp declares in this order.
#include "container_core.hpp"
#include "fw/runtime_dir.hpp"

namespace fw {

// ---- lifecycle callbacks ----

// Files (§4.4, M4 S7), at configure before the blocks: each fw::File is opened by data:// (backups, the clean
// mark, after_crash, copy_on_open), each store: is loaded. False (errors reported) when one cannot be.
bool Container::Core::open_files(const std::string& start) {
    bool ok = true;
    for (auto& bp : blocks) {
        ResourceRt* r = bp->resource.get();
        if (!r || (!r->file && r->spec.store.empty())) continue;
        const bool store = !r->file;
        const std::string uri = store ? r->spec.store : r->spec.plugin;
        const std::string& rw_root = g.runtime_root.empty() ? g.root : g.runtime_root;
        std::string path;
        if (!r->spec.scope.instance.empty() && uri.rfind("data://", 0) == 0) {
            // A sub-graph's private resource: the instance's own file, first copied from the shared default (§6.1)
            std::string seed_err;
            path = seed_instance_data(g.root, rw_root, uri.substr(7), r->spec.scope, seed_err);
            if (!seed_err.empty()) {
                emit(Severity::error, "resource '" + r->name + "' (" + uri + "): " + seed_err);
                ok = false;
                continue;
            }
        } else {
            if (!g.root.empty() && rw_root != g.root && uri.rfind("data://", 0) == 0) {
                std::string seed_err;
                if (!seed_runtime_file(g.root, rw_root, "data", uri.substr(7), seed_err)) {
                    emit(Severity::error, "resource '" + r->name + "' (" + uri + "): " + seed_err);
                    ok = false;
                    continue;
                }
            }
            path = data::data_path(rw_root, uri);
        }
        const std::string what = "resource '" + r->name + "' (" + uri + ")";
        auto opened = data::open_data_file(path, r->spec, store || r->data_writer, store, box_name, start);
        for (const auto& n : opened.notes) emit(Severity::info, what + ": " + n);
        if (!opened.error.empty()) {
            emit(Severity::error, what + ": " + opened.error);
            ok = false;
            continue;
        }
        r->data_open = true;
        r->data_path = path;
        r->data_copy = opened.copy;
        if (!opened.degraded.empty()) set_health(*bp, HealthSource::report, Health::degraded, opened.degraded);
        if (r->file) {
            detail::FileAccess::set(*static_cast<File*>(r->value.get()), opened.path, uri);
        } else if (!opened.fresh) {
            try {
                r->port->load(r->value.get(), opened.path);
            } catch (const std::exception& e) {
                emit(Severity::error, what + ": fw_load threw: " + e.what());
                ok = false;
            }
        }
    }
    return ok;
}

// At cleanup after all users (§4.4): a store: is saved (.partial, fsync, rename), a file is marked clean when
// every user cleaned up without an error (otherwise after_crash applies next time), copies are removed
void Container::Core::close_files(bool clean) {
    for (auto& bp : blocks) {
        ResourceRt* r = bp->resource.get();
        if (!r || !r->data_open) continue;
        r->data_open = false;
        const bool store = !r->file;
        const std::string what = "resource '" + r->name + "' (" + (store ? r->spec.store : r->spec.plugin) + ")";
        if (store && clean) {
            const std::string tmp = r->data_path + ".partial";
            std::string why;
            try {
                r->port->save(r->value.get(), tmp);  // versioned: `value` is the last published version
                why = data::fsync_path(tmp);
                if (why.empty() && std::rename(tmp.c_str(), r->data_path.c_str()) != 0)
                    why = "cannot rename " + tmp + ": " + std::strerror(errno);
            } catch (const std::exception& e) {
                why = std::string("fw_save threw: ") + e.what();
            }
            if (!why.empty()) emit(Severity::error, what + ": not saved: " + why);
        } else if (store) {
            emit(Severity::warning, what + ": not saved: the box did not clean up normally");
        }
        data::close_data_file(r->data_path, store || r->data_writer, store, clean, r->data_copy);
    }
}

bool Container::Core::run_lifecycle(HandlerKind kind) {
    bool ok = true;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (b.bt) {  // a behavior block: its leaves (§4.13)
            std::string why;
            const bool done = tree_lifecycle(b, kind, &why);
            ok = done && ok;
            continue;
        }
        if (b.is_driver() || !b.inst) continue;  // no instance: its restart failed (§5)
        if (b.dev && !b.dev->drive) continue;  // not opened in a replay or job (§4.7)
        if (b.actuator && kind == HandlerKind::deactivate) safe_stop_now(b, StopReason::deactivate);  // drained (§4.7)
        for (std::size_t k = 0; k < b.h.size(); ++k) {
            if (b.h[k].d->kind != kind) continue;
            Invocation inv;
            inv.block = b.desc;
            inv.stamp = clock->now();
            inv.inputs.assign(b.desc->inputs.size(), nullptr);
            inv.outputs.resize(b.desc->outputs.size());
            // Latest ports it USES (§4.8): guaranteed sources and DEFAULTs have a value; others are fw::Optional
            std::vector<AnyMsg> used(b.desc->inputs.size());
            {
                std::lock_guard<std::mutex> bl(b.mu);
                for (const auto& u : b.h[k].d->uses)
                    if (u.input < b.in.size() && b.in[u.input].latest) {
                        used[u.input] = *b.in[u.input].latest;
                        inv.inputs[u.input] = &used[u.input];
                    }
            }
            // Resources it USES (§4.4): no data flows during a transition, so the locks are free; taken as usual
            // all the same, so a versioned write is published (no version is sent) and TileRefs end
            Work locks;
            locks.b = &b;
            locks.stamp = inv.stamp;
            take_resources_waiting(b, k, locks);
            inv.resources = locks.res;
            inv.resources.resize(b.desc->resources.size(), nullptr);
            InvCtx ctx(*this, b, k, inv.stamp);
            // Configure-time detection (§4.3): callbacks run one at a time, so the change is this block's;
            // fw::parallel_for pools are the framework's and do not count
            const bool measure = (kind == HandlerKind::configure || kind == HandlerKind::activate) && configure_detection();
            const std::int64_t t0 = measure ? internal::process_threads() : 0, f0 = fw_threads;
            std::string error;
            const bool done = call(b, k, inv, ctx, &error);
            locks.ok = done;
            release_resources(locks, false);
            ok = done && ok;
            // Transitions that cannot be undone go on; the block reports error (§5). After cleanup the block
            // is gone, so the box keeps it until it is activated again.
            if (!done && (kind == HandlerKind::deactivate || kind == HandlerKind::cleanup)) {
                const std::string why = b.h[k].d->name + " threw: " + error;
                set_health(b, HealthSource::lifecycle, Health::error, why);
                if (kind == HandlerKind::cleanup) {
                    std::lock_guard<std::mutex> bl(box_health_mu);
                    box_error = "block '" + b.name + "': " + why;
                }
            }
            if (measure && t0 > 0) b.configure_created += internal::process_threads() - t0 - (fw_threads - f0);
            for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
            b.h[k].calls.add();
        }
        const auto extra = static_cast<std::int64_t>(b.threads) - 1;
        if ((kind == HandlerKind::configure || kind == HandlerKind::activate) && !b.thread_warned &&
            b.configure_created > extra) {
            b.thread_warned = true;
            emit(Severity::warning, "block '" + b.name + "' created " + std::to_string(b.configure_created) +
                                        " thread(s) in its constructor / ON_CONFIGURE / ON_ACTIVATE but declares THREADS(" +
                                        std::to_string(b.threads) + "), which allows " + std::to_string(extra) +
                                        "; declare them with OPTIONS(THREADS(n)) or the graph's threads");
        }
    }
    return ok;
}

// Configure-time detection (§4.3) reads process threads, so it is off while several boxes share the process
bool Container::Core::configure_detection() {
    if (internal::containers() <= 1) return true;
    if (!thread_check_off_logged) {
        thread_check_off_logged = true;
        emit(Severity::info, "box '" + box_name + "': several boxes run in this process, so the thread checks "
                             "cannot tell them apart and are off");
    }
    return false;
}

// The process check's baseline, after activate: the declared extra threads not yet created count as allowed
void Container::Core::thread_baseline_now() {
    std::lock_guard<std::mutex> lk(thread_mu);
    thread_baseline = internal::process_threads();
    if (thread_baseline <= 0) {
        thread_baseline = -1;
        return;
    }
    fw_threads_at_baseline = fw_threads;
    thread_allowed = 0;
    for (auto& bp : blocks) {
        const auto extra = static_cast<std::int64_t>(bp->threads) - 1;
        thread_allowed += std::max<std::int64_t>(0, extra - std::max<std::int64_t>(0, bp->configure_created) -
                                                        static_cast<std::int64_t>(bp->pool_size.load()));
    }
    thread_over = false;
    thread_over_once = false;
}

// ---- drivers ----

// Runs one lifecycle callback of every plugin (§4.8); at configure, each GUARANTEED output must have sent a value
bool Container::Core::run_plugins(HandlerKind kind) {
    bool ok = true;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (b.desc->kind != BlockKind::fs_plugin || !b.plugin) continue;
        PluginCtx ctx(shared_from_this(), &b);
        std::string why;
        try {
            std::lock_guard<std::mutex> pl(b.plugin_mu);
            b.plugin->call(kind, ctx);
        } catch (const std::exception& e) {
            why = e.what();
        } catch (...) {
            why = "a non-standard exception";
        }
        if (why.empty() && kind == HandlerKind::configure)
            for (std::size_t j = 0; j < b.desc->outputs.size(); ++j)
                if (b.desc->outputs[j].guaranteed && !b.plugin_sent[j])
                    why = "output '" + b.desc->outputs[j].name + "' is GUARANTEED but its ON_CONFIGURE sent no value";
        if (why.empty()) continue;
        ok = false;
        const char* when = kind == HandlerKind::configure    ? "configure"
                           : kind == HandlerKind::activate   ? "activate"
                           : kind == HandlerKind::deactivate ? "deactivate"
                                                             : "cleanup";
        emit(Severity::error, "plugin '" + b.name + "' (" + b.desc->name + "): " + when + ": " + why);
        set_health(b, HealthSource::lifecycle, Health::error, std::string(when) + ": " + why);
    }
    return ok;
}

// Hot reload (§4.8): the files of plugins with ON_FILE_CHANGED, watched from configure to cleanup. The watch starts
// before the plugins read their files; changes seen until configure is done are held and replayed then, so a
// change written after a plugin's read is never missed. No file stamp is compared: Linux file times are coarse, and
// a same-size rewrite within one tick keeps size, mtime and inode.
std::vector<std::string> Container::Core::watched_paths() {
    std::vector<std::string> paths;
    for (auto& bp : blocks)
        if (bp->desc->kind == BlockKind::fs_plugin && bp->desc->watches_file && bp->plugin) {
            paths.push_back(bp->path);
            if (bp->overrides && std::find(paths.begin(), paths.end(), bp->overrides->path) == paths.end())
                paths.push_back(bp->overrides->path);  // a sub-graph instance's config overrides (plan 2026-12-07 §1.3 B)
        }
    return paths;
}

void Container::Core::start_watching() {
    {
        std::lock_guard<std::mutex> lk(watch_mu);
        watch_live = false;
        watch_early.clear();
    }
    auto paths = watched_paths();
    if (paths.empty()) return;
    std::weak_ptr<Core> weak = shared_from_this();
    watcher = std::make_unique<internal::FileWatcher>(paths, [weak](const std::string& path) {
        if (auto self = weak.lock()) self->watch_event(path);
    });
}

void Container::Core::watch_event(const std::string& path) {
    {
        std::lock_guard<std::mutex> lk(watch_mu);
        if (!watch_live) {
            watch_early.insert(path);
            return;
        }
    }
    file_changed(path);
}

void Container::Core::watch_go_live() {  // configure is done: replay what changed meanwhile
    std::set<std::string> early;
    {
        std::lock_guard<std::mutex> lk(watch_mu);
        watch_live = true;
        early.swap(watch_early);
    }
    for (const auto& p : early) file_changed(p);
}

void Container::Core::stop_watching() { watcher.reset(); }  // joins: no callback runs afterwards

void Container::Core::file_changed(const std::string& path) {
    std::shared_lock<std::shared_timed_mutex> lk(blocks_mu);
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (b.desc->kind != BlockKind::fs_plugin || !b.desc->watches_file || !b.plugin ||
            (b.path != path && !(b.overrides && b.overrides->path == path)))
            continue;
        PluginCtx ctx(shared_from_this(), &b);
        try {
            std::lock_guard<std::mutex> pl(b.plugin_mu);
            b.plugin->file_changed(ctx);
        } catch (const std::exception& e) {
            set_health(b, HealthSource::lifecycle, Health::error, std::string("ON_FILE_CHANGED threw: ") + e.what());
        }
    }
}

}  // namespace fw
