[fw documentation](../README.md) › Concepts

# Tiled maps: fw::TiledMap

Maps, voxels, cost fields and similar data have two characteristics: they are large, but each update touches only a small part. `fw::TiledMap<Key, Tile>` is designed for such data. It splits the data into **tiles** indexed by key. Copying the whole map costs $O(1)$; after a copy, unmodified tiles are shared by both copies, and a modification copies only the tiles it changes.

This property lets one map be shared between blocks in three ways, none of which copies the whole map:

| Use | Writers | Readers | See |
|---|---|---|---|
| Snapshot | Only one block, which holds the map as a member | Receive, from an output port, a version that never changes again | [Sending snapshots](#sending-snapshots) |
| `versioned` resource | Several blocks, taking exclusive turns | Never wait; get the latest complete version | [As a versioned resource](#as-a-versioned-resource) |
| Working set `fw::WorkingSet` | A file plugin, with the data on disk | Receive the tiles currently in memory | [Larger than memory: fw::WorkingSet](#larger-than-memory-fwworkingset) |

Using the occupancy map of `ekf_nav` as the example, this page covers in turn the design of tiles and keys, the basic operations, the declaration of COW types, and the three uses above. For the design rationale and cost analysis, see [Design and mathematics](../example/00-math-and-architecture.md#a-persistent-hash-trie-fwtiledmap).

## Designing tiles and keys

Before using `TiledMap`, decide two things: how much data one tile holds, and how keys are computed from coordinates.

A **tile** is a default-constructible, copyable type with **value semantics**: modifying a copy leaves the original unaffected. The simplest is a fixed-size `std::array`; a tile containing pointers must follow the rules in [Pointers in tiles](#pointers-in-tiles). A write copies at least one whole tile, so tiles that are too large copy many unmodified cells, while tiles that are too small make the index costly (every tile needs at least one pointer). As a rule of thumb, tens to hundreds of bytes per tile works well, so that neighboring data in one update mostly falls into the same tile. `ekf_nav` uses 8×8 cells of `uint16_t`, 128 bytes in total:

```cpp
namespace ekf_nav {
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
}
```

A **key** must be comparable with `==` and hashable (`std::hash<Key>` by default). For a two-dimensional grid, the simplest approach combines two 32-bit coordinates into one `int64_t`:

```cpp
inline std::int64_t tile_key(std::int32_t tx, std::int32_t ty) {
    return (static_cast<std::int64_t>(tx) << 32) ^ static_cast<std::uint32_t>(ty);
}
```

**Coordinate conversion** belongs in one helper function shared by writers and readers, so that they never compute different cells:

```cpp
// The tile of a point and the cell's index in it
inline void cell_of(const Grid& g, float x, float y, std::int32_t& tx, std::int32_t& ty, int& idx) {
    const auto cx = static_cast<std::int32_t>(std::floor(x / g.resolution));
    const auto cy = static_cast<std::int32_t>(std::floor(y / g.resolution));
    tx = cx >> 3;                    // floor(cx / 8), also for negative cx
    ty = cy >> 3;
    idx = (cx & 7) * 8 + (cy & 7);   // the cell inside the 8x8 tile
}
```

Round with `std::floor` before converting to an integer rather than casting directly: a direct cast rounds toward zero, which makes the cells on either side of the origin different in size. For negative numbers, `>> 3` and `& 7` are exactly floor division and a non-negative remainder, so tile boundaries stay uniform across the origin.

### Pointers in tiles

`edit` copies a tile with the tile's copy constructor. Members such as `std::vector` and `std::map` are copied in full, which is fine; **a pointer copies only the pointer itself**, and the old and new versions point to the same object. Modifying in place through that pointer modifies all versions at once, which breaks the guarantees of snapshots and `versioned` resources, without any error or exception at run time. The framework therefore checks tile types at compile time: when `fw::TiledMap<Key, Tile>` is instantiated, `Tile` must be a tile type, or compilation fails.

For example, a keyframe tile carries IMU preintegration, which must be recomputed when the bias is updated. The following does not compile:

```cpp
namespace slam {
struct KeyFrameTile {
    ImuBias bias;
    std::shared_ptr<Preintegrated> preint;   // every version would share one Preintegrated
};
FW_TILE_TYPE(KeyFrameTile, bias, preint);
// error: fw: FW_TILE_TYPE: member `preint` is not a tile type (§4.4): ...
}  // namespace slam
```

Written this way, when `atlas.keyframes.edit(id)` copies the tile, the copy's `preint` still points to the same object, and `kf->preint->set_new_bias(b)` would let the old versions see the new bias too. The correct approach declares the pointer as pointing to `const` and replaces the object when it must change:

```cpp
namespace slam {
struct KeyFrameTile {
    ImuBias bias;
    std::shared_ptr<const Preintegrated> preint;   // immutable once shared
};
FW_TILE_TYPE(KeyFrameTile, bias, preint);
}  // namespace slam

auto kf = atlas.keyframes.edit(id);
auto p = std::make_shared<Preintegrated>(*kf->preint);   // a copy of its own
p->set_new_bias(b);
kf->bias = b;
kf->preint = std::move(p);   // older versions keep the old Preintegrated
```

`shared_ptr<const T>` makes the wrong version fail to compile: `kf->preint->set_new_bias(b)` calls a non-`const` member function on a `const` object. Replacing the object costs one copy of the object pointed to. In the example, a copy is needed only when the bias is updated, which is rare. If an object pointed to is large and often only a small part of it changes, split it into another `TiledMap` instead of keeping it behind a pointer.

### Tile types

The following are tile types, usable as tiles and as members of tiles:

| Type | Notes |
|---|---|
| Numbers, enums, `fw::Time`, `std::chrono` durations and time points, `std::bitset`, `std::complex` | Values |
| `std::array`, C arrays, `std::vector`, `deque`, `list`, `basic_string`, `set`, `map` (including `multi` and `unordered`), `pair`, `tuple`, `optional`, `variant` | Elements must also be tile types. They are copied in full when the tile is copied, so the tile's size should be bounded |
| `std::shared_ptr<const T>`, `std::weak_ptr<const T>`, `fw::Msg<T>` | Point to immutable data: they can only be replaced whole, never modified |
| `fw::TiledMap`, COW types | |
| Structs declared with `FW_TILE_TYPE` | See below |
| Types declared with `FW_TILE_UNCHECKED` | Vouched for by their author; the framework does not check them |

Everything else is rejected: raw pointers to data, references, `shared_ptr` and `weak_ptr` to non-`const`, `std::unique_ptr`, `std::function` (which may capture pointers), and undeclared classes. Your own code can check with `fw::is_tile_v<T>`.

**A custom struct** is declared with `FW_TILE_TYPE(T, members...)`, written **in T's namespace**, immediately after the struct and before its first use as a tile. The rules are the same as for `FW_COW_TYPE`: list **all** members in declaration order, and every member must be a tile type. The error message names the member that does not qualify:

```cpp
namespace ekf_nav {
struct Cell {
    float occupancy;
    std::uint16_t hits;
};
FW_TILE_TYPE(Cell, occupancy, hits);

using CellTile = std::array<Cell, 64>;   // a tile type: an array of a declared struct
}  // namespace ekf_nav
```

| Error message | Cause |
|---|---|
| `a tile must have value semantics` | The `Tile` of a `TiledMap` is not a tile type: usually a struct not declared with `FW_TILE_TYPE`, or a `Tile` that is itself a pointer |
| ``FW_TILE_TYPE: member `x` is not a tile type`` | Member `x` does not qualify: change it to `shared_ptr<const T>`, or add `FW_TILE_TYPE` for its type |
| `FW_TILE_TYPE must list every member of the type, in declaration order` | A member is missing, or the order differs from the declaration |

**Types that cannot be checked** are exempted with `FW_TILE_UNCHECKED(T)`, also written in T's namespace. It is for classes with private members and for shallow-copying third-party types such as `cv::Mat`. Once exempted, the author guarantees that shared content is never modified in place. A `cv::Mat`, for example, may only be replaced whole (`desc = other.clone()`), never have its pixels modified; this is error-prone, so avoid it when `std::array` or `std::vector` can be used instead.

```cpp
namespace cv {
FW_TILE_UNCHECKED(Mat);   // only ever replaced whole: desc = other.clone()
}
```

The check runs only at compile time and costs nothing at run time. It cannot stop deliberate circumvention: `mutable` members, `const_cast`, and in-place modification after an `FW_TILE_UNCHECKED` exemption. `shared_ptr<const T>` also guarantees only one level: if `T` itself contains pointers to mutable data, the framework cannot detect them.

### Hash

`TiledMap` uses the bits of the hash directly to shape its tree, without further mixing. `std::hash` for integers is the identity function, so for the `tile_key` above the tree is somewhat deeper than necessary, but the cost is still constant and independent of the map's size. For a shallower tree, supply a hash that mixes the bits well as the third template parameter:

```cpp
struct MixHash {
    std::size_t operator()(std::int64_t k) const {
        std::uint64_t x = static_cast<std::uint64_t>(k);
        x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
        return static_cast<std::size_t>(x);
    }
};
fw::TiledMap<std::int64_t, Tile, MixHash> tiles;
```

## Basic operations

```cpp
fw::TiledMap<std::int64_t, Tile> m;

m.edit(tile_key(0, 0))[3] = 7;              // creates the tile (all zeros), then sets cell 3
if (const Tile* t = m.find(tile_key(0, 0)))  // read only: nullptr when there is no such tile
    use((*t)[3]);
m.erase(tile_key(0, 0));                     // true when it was there

m.for_each([](std::int64_t key, const Tile& t) { /* every tile */ });
```

| Member | Purpose |
|---|---|
| `const Tile* find(key) const` | Read-only lookup; `nullptr` if absent |
| `fw::TileRef<Tile> edit(key)` | The tile to modify. Created with default values if absent; copied first if shared with another version |
| `bool erase(key)` | Removes a tile; returns whether it existed |
| `size()`, `empty()` | The number of tiles |
| `for_each(fn(key, const Tile&))` | Visits every tile, in no fixed order |
| `for_each_changed(older, fn(key, const Tile* now))` | Visits only the tiles that differ from `older`; `now` is `nullptr` for removed tiles ([Processing only what changed](#processing-only-what-changed)) |

Two common mistakes:

- **Using `edit` to read.** `edit` creates missing tiles and copies shared ones. For reading, always use `find`; a map obtained through `fw::Read<T>` is `const` and allows only `find` anyway.
- **Calling `edit` cell by cell.** Every `edit` performs an index lookup. To modify several cells of one tile, obtain a `TileRef` once and modify through it:

```cpp
auto t = m.edit(key);          // one lookup, one copy at most
for (int i = 0; i < 64; ++i) t[i] = 0;
t.set(Tile{});                 // or replace the whole tile
t->fill(1);                    // -> reaches the Tile itself
```

### Lifetime of a TileRef

A `fw::TileRef` points to a tile inside the map. It becomes invalid after any of the following, and using it then throws an exception rather than silently modifying another version:

- the map is copied, assigned, moved or destroyed;
- `erase` is called on the map;
- for a map obtained from a resource, the handler returns.

Calling `edit` for **another** key does not invalidate it. The rule: use a `TileRef` immediately after obtaining it, never store it in a member, and never keep it across a copy:

```cpp
auto t = m.edit(k);
GridMap snap = m;   // a copy: t would now write into what snap shares
t[0] = 1;           // throws
```

## Copying and sharing

Copying a `TiledMap` copies only its root pointer, so copies are very cheap. After a copy, each copy is modified independently of the other:

```cpp
fw::TiledMap<int, Tile> a;
a.edit(1)[0] = 1;
const auto b = a;      // O(1): b shares tile 1 with a
a.edit(1)[0] = 2;      // a copies tile 1 first; b still sees 1
```

This is the basis of snapshots and `versioned` resources: a reader's version does not change when the writer modifies the map. The cost is memory: while an old version is still held, the tiles it uses are not freed ([Memory](#memory)).

## COW types

A map usually also has fields such as its resolution, origin and version number. Putting them in one struct with the `TiledMap` and declaring the struct a copy-on-write (COW) type with `FW_COW_TYPE` makes it usable for snapshots and `versioned` resources:

```cpp
namespace ekf_nav {
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
}  // namespace ekf_nav

FW_COW_TYPE(ekf_nav::Grid, resolution, version, tiles);   // every member, in declaration order
FW_REGISTER_TYPE(ekf_nav::Grid, "ekf_nav/Grid")
```

`FW_COW_TYPE` is written at global scope, and its rules are checked at compile time:

| Rule | On violation |
|---|---|
| List **all** members, in declaration order | `FW_COW_TYPE must list every member of the type, in declaration order` |
| Members can only be `fw::TiledMap`, another COW type, or trivially copyable types without pointers (numbers, `std::array`, or structs declared with `FW_TILE_TYPE` containing only these) | `FW_COW_TYPE members may only be fw::TiledMap, COW types or trivially copyable types without pointers` |

Members such as `std::vector`, `std::string` and `std::map` are rejected, because every `versioned` write would have to copy them in full. Put variable-length data in another `TiledMap`, keyed by index. COW types can be nested:

```cpp
struct Layers {
    ekf_nav::Grid occupancy;                        // a COW type
    fw::TiledMap<std::int64_t, std::array<float, 64>> cost;
};
FW_COW_TYPE(Layers, occupancy, cost);
```

A COW type cannot be serialized directly, so it can neither be recorded nor sent across boxes. To keep a summary of it in recordings, give it a message and a conversion function with `VIEW` ([VIEW](types.md#view)); when other boxes need the map, a block converts the needed part into an ordinary message and sends it (like `map_export` in `ekf_nav`).

## Sending snapshots

When only one block modifies the map, no resource is needed. The map is a member of that block and is sent through an output port after each modification; sending is one $O(1)$ copy, and the version a reader receives never changes again:

```cpp
class Mapper {
public:
    void operator()(const ekf_nav::Scan& s, ekf_nav::Grid& out) {
        for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
            std::int32_t tx, ty;
            int idx;
            ekf_nav::cell_of(map_, s.xy[i], s.xy[i + 1], tx, ty, idx);
            auto t = map_.tiles.edit(ekf_nav::tile_key(tx, ty));
            if (t[idx] < 65535) ++t[idx];
        }
        ++map_.version;
        out = map_;   // shares every tile that did not change
    }
private:
    ekf_nav::Grid map_;   // this block's own: no resource, no lock
};

FW_REGISTER_ALGORITHM_CLASS(Mapper,
    INPUTS(("scan", ekf_nav::Scan, trigger, QUEUE(4, drop_oldest))),
    OUTPUTS(("map", ekf_nav::Grid)));
```

Readers usually receive it on a `latest` port, caring only about the newest map:

```cpp
FW_REGISTER_ALGORITHM(planner,
    INPUTS(("goal", Goal, trigger), ("map", ekf_nav::Grid, latest)),
    OUTPUTS(("path", Path)));
```

After `out = map_`, a tile of `map_` is copied before its next `edit`, so the block can keep modifying its own map without affecting the versions already sent. Prefer snapshots whenever they suffice: it is always clear who produces a version and when it is published.

## As a versioned resource

When several blocks modify the map, declare it as a shared resource in the box with `policy: versioned`:

```yaml
boxes:
  est:
    resources:
      grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
    blocks:
      paint:  { algorithm: grid_update }   # write
      match:  { algorithm: scan_match }    # read, 10 Hz, must not wait
      export: { algorithm: map_export }    # read, every 2 s
edges:
  - grid -> [match.grid, paint.grid, export.grid]
```

Handlers obtain the map as `fw::Write<ekf_nav::Grid>` or `fw::Read<ekf_nav::Grid>`, written as for any other resource:

```cpp
void scan_match(const ekf_nav::Scan& s, fw::Read<ekf_nav::Grid> grid, fw::Optional<ekf_nav::Correction>& corr) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        ekf_nav::cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        if (const ekf_nav::Tile* t = grid->tiles.find(ekf_nav::tile_key(tx, ty)); t && (*t)[idx] > 2) ++hits;
    }
    // ...
}
```

Under `versioned`, the writer modifies a copy, which is published as a new version only when the handler returns normally; if it throws, the whole write is discarded, so readers never see a half-modified map. Readers get the complete version current at publication and never wait for the writer. For locks, version events and a comparison with the other policy, see [Shared resources](resources.md#versioned-and-copy-on-write-types).

`versioned` suits writes that change only a small part each time. When every write rewrites the whole map (for example recomputing an entire cost field), each write would copy every tile, and the default `writer_pref` is more appropriate; handlers need no change.

## Processing only what changed

`for_each_changed(older, fn)` compares two versions and visits only the tiles that differ. Shared subtrees are skipped, so the cost is proportional to the size of the difference, independent of the map's size. It suits work such as forwarding changes to a map: keep the version processed last time, and next time process only the difference.

```cpp
class MapDelta {
public:
    void operator()(const ekf_nav::Grid& now, TileUpdates& out) {
        now.tiles.for_each_changed(last_.tiles, [&](std::int64_t key, const ekf_nav::Tile* t) {
            if (t) out.changed.push_back({key, *t});
            else out.removed.push_back(key);       // erased since last_
        });
        last_ = now;   // O(1); keeps that version's tiles alive until the next call
    }
private:
    ekf_nav::Grid last_;
};

FW_REGISTER_ALGORITHM_CLASS(MapDelta,
    INPUTS(("map", ekf_nav::Grid, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("delta", TileUpdates)));
```

`last_` starts empty, so the first call visits every tile, which amounts to sending a complete map. The queue has depth 1 and drops older values, because the difference is computed against `last_`: skipping intermediate versions loses no change.

## Memory

A map's memory use is its current tiles plus the tiles still retained by old versions. An old version is freed when its last holder releases it: a snapshot reader switches to a newer version, a handler with `fw::Read` returns, or `last_` in the example above is overwritten. If a reader keeps an old version for too long, retained tiles accumulate.

A `versioned` resource can set `max_retained_tiles: N`, which warns when more than `N` tiles are retained by old versions. It has no default; without it, nothing is checked. The resource's runtime statistics also include `tiles`, `bytes`, `retained_tiles` and `retained_bytes`; `bytes` is estimated as `sizeof(Tile)` per tile.

## Larger than memory: fw::WorkingSet

When the whole map does not fit in memory, only the part near the robot is loaded. The code in this section matches the usage in `fw/tests/test_working_set.cpp`, but the example tutorial does not run it ([Known limitations](../reference/limits.md)).

`fw::WorkingSet<Key, Tile>` is a COW value containing the tiles currently in memory; it is produced by a `fw::WorkingSetLoader` in a file plugin. On a background thread, the loader reads tile files on demand, evicts tiles no longer needed, and writes modified tiles back to disk, sending a new `WorkingSet` snapshot whenever something changes.

```text
pose ──► maps://site/:focus ┐                              ┌──► planner.map
                            ├─ MapPlugin (WorkingSetLoader) ┤
edits ─► maps://site/:edits ┘   <project>/maps/site/*.tile  └──  (snapshots)
```

### Writing the plugin

```cpp
struct Idx2 {
    std::int32_t x = 0, y = 0;
    bool operator==(const Idx2& o) const { return x == o.x && y == o.y; }
};
struct Idx2Hash {
    std::size_t operator()(const Idx2& k) const {
        return std::hash<std::int64_t>{}((static_cast<std::int64_t>(k.x) << 32) ^ static_cast<std::uint32_t>(k.y));
    }
};
using Tile = std::array<std::uint16_t, 64>;
using MapWS = fw::WorkingSet<Idx2, Tile, Idx2Hash>;
FW_REGISTER_TYPE(MapWS, "app/MapWS");

struct WsParams {
    int max_tiles = 0;
};
FW_PARAMS(WsParams, FIELD(max_tiles))

namespace {
Tile read_tile(std::istream& is) {
    Tile t{};
    if (!is.read(reinterpret_cast<char*>(t.data()), sizeof(t))) throw std::runtime_error("short tile file");
    return t;
}
void write_tile(const Tile& t, std::ostream& os) { os.write(reinterpret_cast<const char*>(t.data()), sizeof(t)); }

struct MapPlugin {
    fw::WorkingSetLoader<Idx2, Tile, Idx2Hash> ws;

    void on_configure(fw::PluginContext& ctx) {
        fw::WorkingSetLoader<Idx2, Tile, Idx2Hash>::Options o;
        o.max_tiles = static_cast<std::size_t>(ctx.params<WsParams>()->max_tiles);
        o.file = [](const Idx2& k) { return std::to_string(k.x) + "_" + std::to_string(k.y) + ".tile"; };
        o.read = &read_tile;
        o.write = &write_tile;
        ws.start(ctx, "map", std::move(o));          // snapshots go out on the output "map"
    }
    void on_focus(fw::PluginContext&, const Pose& p) { ws.want(keys_around(p)); }   // nearest first
    void on_edits(fw::PluginContext&, const TileEdits& e) {
        for (const auto& [k, t] : e.tiles) ws.apply(k, t);
    }
    void on_eos(fw::PluginContext&) { ws.flush(); }
    void on_cleanup(fw::PluginContext&) { ws.stop(); }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(MapPlugin, PREFIX("maps"), ONE_INSTANCE, PARAMS(WsParams),
    ON(("focus", Pose, trigger, QUEUE(1, drop_oldest), COALESCE), &MapPlugin::on_focus),
    ON(("edits", TileEdits, trigger, QUEUE(64, drop_newest)), &MapPlugin::on_edits),
    ON_EOS(&MapPlugin::on_eos),
    OUTPUTS(("map", MapWS)),
    ON_CONFIGURE(&MapPlugin::on_configure), ON_CLEANUP(&MapPlugin::on_cleanup));
```

`keys_around(p)` is implemented by the application: the keys ordered by importance, usually nearest first. `ONE_INSTANCE` ensures one loader per folder in the whole graph, so that two loaders never write the same files. For the plugin's other clauses, see [File-reading plugins](files.md#file-reading-plugins).

### Connecting it in the graph

```yaml
edges:
  - config://ws.yaml   -> maps://site/:params    # max_tiles: 4096
  - ekf.state          -> maps://site/:focus
  - mapper.edits       -> maps://site/:edits
  - maps://site/:map   -> planner.map
```

`maps://site/` corresponds to the project folder `maps/site/` (`ctx.path()`), where the tile files are stored; their names are determined by `Options::file` and may include subfolders.

### WorkingSetLoader

| Member | Purpose |
|---|---|
| `start(ctx, port, options)` | Starts the background thread; snapshots are sent from output port `port`. Can be called only once |
| `want(keys)` | The keys currently needed, most important first. Keys beyond `max_tiles` are discarded and the plugin reports degraded |
| `apply(key, tile)` | Replaces the key's tile with a new tile, written back later in the background |
| `erase(key)` | Removes the key's tile from memory and disk |
| `flush()` | Waits until all modified tiles are written to disk and the folder is synced; returns `false` if any write failed |
| `stop()` | Ends the background thread after `flush()`; no snapshots are sent afterwards |
| `stats()` | `loaded`, `loading`, `dirty`, `loads`, `writes`, `evictions`, `failures`, `over_budget` |

| `Options` | Meaning |
|---|---|
| `max_tiles` | Required: the maximum number of tiles kept in memory; no default |
| `file` | Required: the file name for a key, relative to the plugin's folder |
| `read`, `write` | Required: conversion between a tile and file content |
| `batch` | While tiles are still loading, a snapshot is sent after every this many loads; 16 by default |

The rules of operation:

- `want` and `apply` only record the request and wake the background thread; they **never wait for the disk** and can be called directly from handlers.
- A tile no longer needed is not discarded immediately; it is queued in least-recently-needed order and evicted only when memory is full. A modified tile is written back before it is evicted.
- A write goes to `<file>.partial` first and is renamed after an fsync, so a tile file is never half-written. After a crash, the disk may hold tiles from different moments.
- A tile whose write fails stays in memory and is retried after one second, without blocking the writes of other tiles.
- A snapshot retains the tiles it holds: eviction only means that the loader no longer holds a tile, and the snapshots readers hold remain complete.

### Reading a working set

`WorkingSet` has only a read interface. Besides `find`, `state(key)` tells apart the reasons why a tile is not available:

```cpp
void planner(const Goal& g, const MapWS& map, Path& out) {
    for (const Idx2& k : keys_on_the_way(g)) {
        switch (map.state(k)) {
            case fw::TileState::loaded:  use(*map.find(k)); break;
            case fw::TileState::absent:  /* no file: unexplored */ break;
            case fw::TileState::loading: /* not here yet: plan around, or wait for the next snapshot */ break;
            case fw::TileState::failed:  /* its file could not be read */ break;
            case fw::TileState::outside: /* not asked for by the focus */ break;
        }
    }
}
```

| `TileState` | Meaning |
|---|---|
| `loaded` | In memory; `find` returns it |
| `loading` | Requested and being read |
| `absent` | Requested, but there is no file on disk |
| `failed` | Requested, but reading the file failed (the plugin reports the reason) |
| `outside` | Neither requested nor in memory |

`WorkingSet` also has `size()`, `for_each` and `for_each_changed`; the latter reports evicted tiles as `nullptr`, which suits maintaining derived data that covers only the nearby area.

A block that modifies the map does not modify the `WorkingSet` directly; it sends the modified tiles to the plugin's `edits` port, where `apply` writes them. If this connection and the `map` connection form a cycle, the cycle must follow the rules of [Cycles and feedback](feedback.md), for example by receiving `map` on a `latest` port.

## Choosing

| Situation | Approach |
|---|---|
| One block maintains the map; others read it | Keep the map as a member of that block and send snapshots |
| Several blocks modify it, each changing a small part | A `versioned` resource |
| Each write rewrites most of the map | A `writer_pref` resource (the default), or no `TiledMap` |
| Downstream needs only the changes | Compare with the previous version using `for_each_changed` |
| The map is larger than memory, or is kept across runs and used only locally | `fw::WorkingSet` |
| The map is saved in full and loaded at startup | A resource's `store:` ([Saving and loading](resources.md#saving-and-loading)) |
