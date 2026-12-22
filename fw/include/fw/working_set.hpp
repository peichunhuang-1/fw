#pragma once

// The disk–RAM working set: data larger than RAM, pushed to the algorithms as snapshots of the tiles in
// memory. A filesystem plugin holds a fw::WorkingSetLoader; it loads the tiles its focus asks for on a background
// thread, evicts the least recently wanted ones beyond max_tiles, writes changed tiles back (write-behind), and
// sends fw::WorkingSet values: a COW value, so a snapshot costs O(1) and keeps the tiles it holds alive.
//
//   using MapWS = fw::WorkingSet<Idx2, Tile>;
//   FW_REGISTER_TYPE(MapWS, "app/MapWS");
//   struct MapPlugin {
//       fw::WorkingSetLoader<Idx2, Tile> ws;
//       void on_configure(fw::PluginContext& ctx) {
//           fw::WorkingSetLoader<Idx2, Tile>::Options o;
//           o.max_tiles = ctx.params<WsParams>()->max_tiles;
//           o.file = [](const Idx2& k) { return std::to_string(k.x) + "_" + std::to_string(k.y) + ".tile"; };
//           o.read = &read_tile;    // Tile read_tile(std::istream&)
//           o.write = &write_tile;  // void write_tile(const Tile&, std::ostream&)
//           ws.start(ctx, "map", std::move(o));
//       }
//       void on_focus(fw::PluginContext&, const Pose& p) { ws.want(keys_around(p)); }  // in priority order
//       void on_edits(fw::PluginContext&, const TileEdits& e) { for (auto& [k, t] : e.tiles) ws.apply(k, t); }
//       void on_eos(fw::PluginContext&) { ws.flush(); }
//       void on_cleanup(fw::PluginContext&) { ws.stop(); }
//   };
//
// want() and apply() only note the request and wake the thread: they never wait for the disk. Tile files live in
// the plugin's folder (ctx.path()); each is written to <file>.partial, fsynced and renamed, so a tile is never half
// written (after a crash, tiles of different times may be on disk together).

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <istream>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "fw/plugin.hpp"
#include "fw/tiled_map.hpp"

namespace fw {

enum class TileState : std::uint8_t {
    outside,  // not asked for (and not in memory)
    loading,  // asked for, being read
    loaded,   // in memory
    absent,   // asked for, no file on disk
    failed,   // asked for, its file could not be read
};

template <class Key, class Tile, class Hash>
class WorkingSetLoader;

// A snapshot of the working set: the tiles in memory, and the state of the keys asked for
template <class Key, class Tile, class Hash = std::hash<Key>>
class WorkingSet {
public:
    const Tile* find(const Key& k) const { return tiles_.find(k); }
    TileState state(const Key& k) const {
        if (tiles_.find(k)) return TileState::loaded;
        if (const std::uint8_t* s = states_.find(k)) return static_cast<TileState>(*s);
        return TileState::outside;
    }
    std::size_t size() const { return tiles_.size(); }  // tiles in memory
    bool empty() const { return tiles_.empty(); }
    template <class F>
    void for_each(F&& fn) const {
        tiles_.for_each(std::forward<F>(fn));
    }
    // Tiles loaded, changed or evicted since `older` (fn(key, nullptr) for those that left memory)
    template <class F>
    void for_each_changed(const WorkingSet& older, F&& fn) const {
        tiles_.for_each_changed(older.tiles_, std::forward<F>(fn));
    }

private:
    template <class, class, class>
    friend class WorkingSetLoader;
    template <class, class>
    friend struct CowTraits;
    TiledMap<Key, Tile, Hash> tiles_;
    TiledMap<Key, std::uint8_t, Hash> states_;  // loading / absent / failed, for keys asked for and not in memory
};

template <class K, class Tile, class H>
struct CowTraits<WorkingSet<K, Tile, H>> {
    static constexpr bool value = true;
    template <class Self, class V>
    static void members(Self& t, V v) {
        v(t.tiles_);
        v(t.states_);
    }
    template <class V>
    static void member_pairs(WorkingSet<K, Tile, H>& a, const WorkingSet<K, Tile, H>& b, V v) {
        v(a.tiles_, b.tiles_);
        v(a.states_, b.states_);
    }
};

namespace detail {
// Tile files (src/working_set.cpp): empty on success, else why
std::string write_tile_file(const std::string& path, const std::function<void(std::ostream&)>& write);
std::string remove_tile_file(const std::string& path);
std::string sync_folder(const std::string& folder);
// Reads a tile file: false when there is none; throws what reading failed with
bool read_tile_file(const std::string& path, const std::function<void(std::istream&)>& read);
}  // namespace detail

template <class Key, class Tile, class Hash = std::hash<Key>>
class WorkingSetLoader {
public:
    using Value = WorkingSet<Key, Tile, Hash>;
    struct Options {
        std::size_t max_tiles = 0;                              // required: tiles kept in memory (> 0)
        std::function<std::string(const Key&)> file;            // a tile's file, relative to the plugin's folder
        std::function<Tile(std::istream&)> read;                // a tile from its file
        std::function<void(const Tile&, std::ostream&)> write;  // a tile into its file
        std::size_t batch = 16;  // tiles loaded before a snapshot is sent while more are still to load
    };
    struct Stats {
        std::size_t loaded = 0, loading = 0, dirty = 0;
        std::uint64_t loads = 0, writes = 0, evictions = 0, failures = 0;
        bool over_budget = false;  // more keys asked for than max_tiles
    };

    WorkingSetLoader() = default;
    WorkingSetLoader(const WorkingSetLoader&) = delete;
    WorkingSetLoader& operator=(const WorkingSetLoader&) = delete;
    ~WorkingSetLoader() { halt(); }

    // Starts the IO thread; snapshots go out on `port` (an output of the plugin's type Value)
    void start(PluginContext& ctx, std::string port, Options o) {
        if (thread_.joinable()) throw std::logic_error("fw: WorkingSetLoader::start called twice");
        if (o.max_tiles == 0) throw std::invalid_argument("fw: WorkingSetLoader needs max_tiles > 0 (no default)");
        if (!o.file || !o.read || !o.write)
            throw std::invalid_argument("fw: WorkingSetLoader needs file, read and write");
        if (o.batch == 0) o.batch = 1;
        ctx_ = ctx.keep();
        folder_ = ctx.path();
        if (!folder_.empty() && folder_.back() != '/') folder_ += '/';
        port_ = std::move(port);
        opt_ = std::move(o);
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = false;
        }
        thread_ = std::thread([this] { loop(); });
    }

    // The keys wanted now, first the most important; beyond max_tiles the rest are left out (degraded)
    void want(std::vector<Key> keys) {
        std::lock_guard<std::mutex> lk(mu_);
        over_ = keys.size() > opt_.max_tiles;
        if (over_) keys.resize(opt_.max_tiles);
        std::unordered_set<Key, Hash> next(keys.begin(), keys.end());
        // Keys no longer wanted, in their order (the first ones were wanted least recently): a tile in memory joins
        // the end of the eviction order; a pending state goes (outside); an entry for nothing goes
        for (const Key& k : wanted_) {
            if (next.count(k)) continue;
            if (cur_.states_.erase(k)) changed_ = true;
            auto it = entries_.find(k);
            if (it == entries_.end()) continue;
            if (cur_.tiles_.find(k)) lru_touch(k, it->second);
            else if (!it->second.dirty) entries_.erase(it);
        }
        for (const Key& k : keys) {
            lru_drop(entries_[k]);  // wanted: not evicted
            if (!cur_.tiles_.find(k) && !cur_.states_.find(k)) {
                cur_.states_.edit(k).set(static_cast<std::uint8_t>(TileState::loading));
                changed_ = true;
            }
        }
        wanted_ = std::move(keys);
        wanted_set_ = std::move(next);
        load_at_ = 0;
        cv_.notify_all();
    }

    // A changed tile replaces the one of that key (whole); it is written back in the background
    void apply(const Key& k, Tile t) {
        std::lock_guard<std::mutex> lk(mu_);
        cur_.tiles_.edit(k).set(std::move(t));
        cur_.states_.erase(k);
        auto& e = entries_[k];
        if (!wanted_set_.count(k)) lru_touch(k, e);
        e.dirty = true;
        e.erased = false;
        ++e.gen;
        failed_.erase(k);  // new content: written again at once
        to_write_.insert(k);
        changed_ = true;
        cv_.notify_all();
    }
    // The tile of that key is removed, from memory and (in the background) from disk
    void erase(const Key& k) {
        std::lock_guard<std::mutex> lk(mu_);
        cur_.tiles_.erase(k);
        if (wanted_set_.count(k)) cur_.states_.edit(k).set(static_cast<std::uint8_t>(TileState::absent));
        auto& e = entries_[k];
        lru_drop(e);
        e.dirty = true;
        e.erased = true;
        ++e.gen;
        failed_.erase(k);  // new content: written again at once
        to_write_.insert(k);
        changed_ = true;
        cv_.notify_all();
    }

    // Writes every changed tile and syncs the folder; false when a write failed (reported, the tile stays changed)
    bool flush() {
        std::unique_lock<std::mutex> lk(mu_);
        if (!thread_.joinable()) return true;
        const std::uint64_t req = ++flush_req_;
        cv_.notify_all();
        done_cv_.wait(lk, [&] { return flush_done_ >= req || stop_; });
        return flush_ok_;
    }
    // flush(), then the thread ends (no snapshot is sent after it returned)
    bool stop() {
        const bool ok = flush();
        halt();
        return ok;
    }

    Stats stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        Stats s = stats_;
        s.loaded = cur_.tiles_.size();
        s.loading = 0;
        for (const Key& k : wanted_)
            if (const std::uint8_t* st = cur_.states_.find(k);
                st && *st == static_cast<std::uint8_t>(TileState::loading))
                ++s.loading;
        s.dirty = to_write_.size() + failed_.size();
        s.over_budget = over_;
        return s;
    }

private:
    // Eviction order (O(1) per change): the tiles in memory that are not wanted, least recently wanted or changed
    // first. A tile joins the end when it stops being wanted or is changed while not wanted; it leaves when it is
    // wanted again, erased or evicted.
    using Lru = std::list<Key>;
    struct Entry {
        typename Lru::iterator lru{};
        bool in_lru = false;
        std::uint64_t gen = 0;  // changes; a write done for an older one leaves it dirty
        bool dirty = false;
        bool erased = false;  // dirty: its file is to be removed
    };

    void halt() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        done_cv_.notify_all();
        if (thread_.joinable()) thread_.join();
        ctx_.reset();
    }

    std::string path_of(const Key& k) const { return folder_ + opt_.file(k); }

    // mu_ held: the next wanted key to read, if any. Only want() marks keys loading, and it starts the cursor again,
    // so the keys passed are done: each wanted key is looked at once per want()
    const Key* next_load() {
        for (; load_at_ < wanted_.size(); ++load_at_)
            if (const std::uint8_t* st = cur_.states_.find(wanted_[load_at_]);
                st && *st == static_cast<std::uint8_t>(TileState::loading))
                return &wanted_[load_at_];
        return nullptr;
    }
    void lru_touch(const Key& k, Entry& e) {  // to the end of the eviction order
        if (e.in_lru) lru_.splice(lru_.end(), lru_, e.lru);
        else e.lru = lru_.insert(lru_.end(), k);
        e.in_lru = true;
    }
    void lru_drop(Entry& e) {
        if (e.in_lru) lru_.erase(e.lru);
        e.in_lru = false;
    }

    // Writes one changed tile (mu_ held on entry and exit, released for the IO); false when it failed
    bool write_one(std::unique_lock<std::mutex>& lk, const Key& key) {
        Entry& e = entries_.at(key);
        const std::uint64_t gen = e.gen;
        const bool erased = e.erased;
        Value snap = cur_;  // O(1): the tile stays as it is while it is written
        const Key k = key;
        lk.unlock();
        std::string why;
        if (erased) {
            why = detail::remove_tile_file(path_of(k));
        } else if (const Tile* t = snap.tiles_.find(k)) {
            why = detail::write_tile_file(path_of(k), [&](std::ostream& os) { opt_.write(*t, os); });
        }
        lk.lock();
        auto it = entries_.find(k);
        if (it == entries_.end()) return why.empty();
        if (!why.empty()) {
            ++stats_.failures;
            to_write_.erase(k);  // tried again after a while, the others go on meanwhile
            if (failed_.empty()) retry_at_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            failed_.insert(k);
            problem("cannot write tile file " + path_of(k) + ": " + why);
            return false;
        }
        ++stats_.writes;
        if (it->second.gen == gen) {
            it->second.dirty = false;
            to_write_.erase(k);
            failed_.erase(k);
            if (erased || (!cur_.tiles_.find(k) && !wanted_set_.count(k))) {  // nothing in memory: not in the order
                lru_drop(it->second);
                entries_.erase(it);
            }
        }
        return true;
    }

    // mu_ held: health from the current problems (once per change)
    void problem(std::string why) {
        if (why == reported_) return;
        reported_ = why;
        if (ctx_) ctx_->report(why.empty() ? Health::ok : Health::degraded, why);
    }

    void publish(std::unique_lock<std::mutex>& lk) {
        if (!changed_) return;
        changed_ = false;
        since_publish_ = 0;
        Value v = cur_;
        auto ctx = ctx_;
        lk.unlock();
        if (ctx) ctx->emit(port_, std::move(v));
        lk.lock();
    }

    void loop() {
        std::unique_lock<std::mutex> lk(mu_);
        while (!stop_) {
            if (over_ != over_reported_) {
                over_reported_ = over_;
                if (over_)
                    problem("more tiles are wanted than max_tiles (" + std::to_string(opt_.max_tiles) +
                            "); the first ones are kept");
                else if (reported_.rfind("more tiles", 0) == 0) problem("");
            }
            // 1. Room for what is wanted: evict (a changed tile is written first)
            const Key* load = next_load();
            const bool full = cur_.tiles_.size() > opt_.max_tiles || (load && cur_.tiles_.size() >= opt_.max_tiles);
            if (full) {
                if (!lru_.empty()) {
                    const Key k = lru_.front();
                    auto it = entries_.find(k);                   // every tile in the order has its entry
                    if (it->second.dirty && !failed_.count(k)) {  // a failed one stays (over max_tiles meanwhile)
                        write_one(lk, k);
                        continue;
                    }
                    if (!it->second.dirty) {
                        cur_.tiles_.erase(k);
                        lru_drop(it->second);
                        entries_.erase(it);
                        ++stats_.evictions;
                        changed_ = true;
                        continue;
                    }
                }
            }
            // 2. Load the next wanted tile
            if (load && cur_.tiles_.size() < opt_.max_tiles) {
                const Key k = *load;
                lk.unlock();
                std::optional<Tile> tile;
                std::string why;
                bool exists = false;
                try {
                    exists = detail::read_tile_file(path_of(k), [&](std::istream& is) { tile = opt_.read(is); });
                } catch (const std::exception& e) { why = e.what(); } catch (...) {
                    why = "a non-standard exception";
                }
                lk.lock();
                const std::uint8_t* st = cur_.states_.find(k);
                if (st &&
                    *st == static_cast<std::uint8_t>(TileState::loading)) {  // still wanted, not changed meanwhile
                    if (!why.empty()) {
                        ++stats_.failures;
                        cur_.states_.edit(k).set(static_cast<std::uint8_t>(TileState::failed));
                        problem("cannot read tile file " + path_of(k) + ": " + why);
                    } else if (!exists) {
                        cur_.states_.edit(k).set(static_cast<std::uint8_t>(TileState::absent));
                    } else {
                        ++stats_.loads;
                        cur_.states_.erase(k);
                        cur_.tiles_.edit(k).set(std::move(*tile));
                    }
                    changed_ = true;
                    ++since_publish_;
                }
                if (since_publish_ >= opt_.batch) publish(lk);
                continue;
            }
            publish(lk);  // nothing more to load now
            if (stop_) break;
            // 3. Write back the other changed tiles
            if (!to_write_.empty()) {
                write_one(lk, *to_write_.begin());
                continue;
            }
            // 4. A flush: every changed tile written (or tried once), then the folder synced
            if (flush_req_ > flush_done_) {
                bool ok = true;
                std::vector<Key> dirty(to_write_.begin(), to_write_.end());
                dirty.insert(dirty.end(), failed_.begin(), failed_.end());
                for (const Key& k : dirty)
                    if (entries_.count(k) && entries_.at(k).dirty) ok = write_one(lk, k) && ok;
                const std::uint64_t req = flush_req_;
                lk.unlock();
                std::string why = detail::sync_folder(folder_);
                lk.lock();
                if (!why.empty()) {
                    ok = false;
                    problem("cannot sync " + folder_ + ": " + why);
                }
                if (ok && failed_.empty() && !over_ && reported_.rfind("cannot write", 0) == 0) problem("");
                flush_ok_ = ok;
                flush_done_ = req;
                done_cv_.notify_all();
                continue;
            }
            if (!failed_.empty()) {  // failed writes are tried again a second after the first of them
                if (std::chrono::steady_clock::now() >= retry_at_) {
                    to_write_.insert(failed_.begin(), failed_.end());
                    failed_.clear();
                } else {
                    cv_.wait_until(lk, retry_at_);
                }
                continue;
            }
            cv_.wait(lk);
        }
        done_cv_.notify_all();
    }

    mutable std::mutex mu_;
    std::condition_variable cv_, done_cv_;
    std::thread thread_;
    std::shared_ptr<PluginContext> ctx_;
    std::string folder_, port_;
    Options opt_;
    bool stop_ = false;
    Value cur_;
    std::vector<Key> wanted_;
    std::unordered_set<Key, Hash> wanted_set_;
    std::unordered_map<Key, Entry, Hash> entries_;
    Lru lru_;
    std::unordered_set<Key, Hash> to_write_, failed_;  // changed tiles not yet written; those whose write failed
    std::chrono::steady_clock::time_point retry_at_{};
    std::size_t load_at_ = 0;  // next_load's cursor into wanted_
    bool changed_ = false, over_ = false, over_reported_ = false;
    std::size_t since_publish_ = 0;
    std::uint64_t flush_req_ = 0, flush_done_ = 0;
    bool flush_ok_ = true;
    std::string reported_;
    Stats stats_;
};

}  // namespace fw
