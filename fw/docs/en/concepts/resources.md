[fw documentation](../README.md) › Concepts

# Shared resources

Data flowing through ports is read-only. Large state that several blocks must modify, such as a map in memory, is declared as a **shared resource**. Before choosing a resource, check whether a simpler approach is sufficient:

| Situation | Approach |
|---|---|
| One block produces the data, others read it | An ordinary output port; the data is immutable and all downstream blocks share one pointer |
| Only one block modifies the data, which is large and updated locally each time | A snapshot: send a copy-on-write type through an output port ([Snapshots](#snapshots)) |
| Several blocks modify the same data | A shared resource |
| Readers cannot wait, and the data can be split into tiles | A shared resource with `policy: versioned` |
| A third-party library reads and writes a file itself | `fw::File` ([fw::File](#fwfile)) |

A resource can be used only within the box it belongs to. When other boxes need its data, a block in that box reads the resource and outputs a message; in `ekf_nav`, `map_export` plays this role.

## Declaration and use

A resource's type is an ordinary struct: it inherits from nothing and should contain no mutex. It must be default-constructible, because the framework creates the resource.

A block declares the resources it accesses, and how, in its `RESOURCES` clause. The handler receives them as `fw::Read<T>` or `fw::Write<T>`, used like pointers:

```cpp
void grid_update(const ekf_nav::Scan& s, fw::Write<ekf_nav::Grid> grid) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        auto t = grid->tiles.edit(ekf_nav::tile_key(tx, ty));
        if (t[idx] < 65535) ++t[idx];
    }
    ++grid->version;
}

FW_REGISTER_ALGORITHM(grid_update,
    INPUTS(("scan", ekf_nav::Scan, trigger, QUEUE(4, drop_oldest))),
    RESOURCES(("grid", ekf_nav::Grid, write)));
```

| `RESOURCES` declaration | Function parameter | Behavior |
|---|---|---|
| `("m", T, write)` | `fw::Write<T> m` | Exclusive; read and write |
| `("m", T, read)` | `fw::Read<T> m` | Shared with other readers; read-only |
| `("m", T, read, NONBLOCKING)` | `fw::Optional<fw::Read<T>> m` | Does not wait; empty while the resource is being written |

Resource parameters are passed by value and come after the inputs and before the outputs. `"grid"` is the name of this block's resource port and is unrelated to the resource's name in the graph. In the class form with several handlers, a handler that uses a resource lists it in `USES`.

The resource itself is created in a box of the graph and connected to the blocks' resource ports:

```yaml
boxes:
  est:
    resources:
      grid:  { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
    blocks:
      match:  { algorithm: scan_match }
      paint:  { algorithm: grid_update }
      export: { algorithm: map_export }
      pg:     { algorithm: PoseGraphBlock }
edges:
  - grid  -> [match.grid, paint.grid, export.grid]
  - graph -> pg.graph
```

`resources:` is under the box, at the same level as `blocks:`; `type:` takes a type ID, not a C++ name. Read or write is not written in the graph; the block's declaration decides it. A block can have only one port for a given resource; to both read and write, declare it `write`.

## Locks

Locks are managed entirely by the framework, and no locking code appears in handlers:

- A handler acquires all the resources it declares before it runs and releases them after it returns, including when it throws.
- `write` is exclusive; several `read`s can proceed at the same time.
- A handler that uses several resources acquires all of them at once or none of them. Deadlocks therefore cannot occur, and the order of acquisition needs no thought.
- A block waiting for a resource does not occupy a worker; the worker moves on to other work.
- Requests queue in order of arrival: a later reader does not overtake a waiting writer, and neither side starves.
- Outputs are sent after the resources are released, so a triggered downstream block finds them available.

The developer is responsible for only two things. First, a handler holding resources should be short, because the lock is held for the whole call. Second, pointers or references into a resource must not be kept after the handler returns, and `fw::Read` / `fw::Write` must not be handed to another thread; copy the needed data within the handler.

## Long computations: computing outside the lock

The first responsibility leads to an important pattern. Pose-graph optimization reads the whole graph, computes for tens of milliseconds or more, and writes the result back; done inside a handler that holds the resource, it would block every other user during the computation. The correct approach splits it into three stages:

1. Hold the resource briefly, **copy** the data the problem needs, and send it through an output port.
2. Compute in another block that does not touch the resource.
3. Hold the resource briefly and **write back** the result.

`PoseGraphBlock` of `ekf_nav` handles the first and third stages, and `optimize` the second:

```cpp
class PoseGraphBlock {
public:
    void on_kf(const ekf_nav::KeyPose& kf, const ekf_nav::KeyframeParams& p, fw::Write<ekf_nav::PoseGraph> g,
               fw::Optional<ekf_nav::LoopProblem>& problem) {
        g->poses.push_back(kf);
        if (g->poses.size() % static_cast<std::size_t>(p.loop_every) != 0) return;
        ekf_nav::LoopProblem lp;
        lp.query = kf.id;
        const std::size_t from = g->poses.size() > 400 ? g->poses.size() - 400 : 0;
        lp.poses.assign(g->poses.begin() + static_cast<std::ptrdiff_t>(from), g->poses.end());
        problem = std::move(lp);     // a copy of the data, taken under the lock
    }
    void on_result(const ekf_nav::LoopResult& r, fw::Write<ekf_nav::PoseGraph> g) {
        // The graph grew meanwhile: match by id, skip what is gone
        std::size_t j = 0;
        for (auto& p : g->poses) {
            while (j < r.poses.size() && r.poses[j].id < p.id) ++j;
            if (j < r.poses.size() && r.poses[j].id == p.id) p = r.poses[j];
        }
        ++g->optimizations;
    }
};

FW_REGISTER_ALGORITHM_CLASS(PoseGraphBlock,
    INPUTS(("params", ekf_nav::KeyframeParams, latest)),
    RESOURCES(("graph", ekf_nav::PoseGraph, write)),
    OUTPUTS(("problem", ekf_nav::LoopProblem)),
    ON(("kf", ekf_nav::KeyPose, trigger), &PoseGraphBlock::on_kf, USES("params", "graph"), EMITS("problem")),
    ON(("result", ekf_nav::LoopResult, trigger, QUEUE(4, drop_oldest)), &PoseGraphBlock::on_result, USES("graph")));
```

```yaml
edges:
  - kfr.kf     -> pg.kf
  - pg.problem -> opt.problem
  - opt.result -> pg.result
```

The resource is not held during the computation, so its state may have changed by the time the result is written back. The write-back handler must account for this: the example matches by id, leaves poses added in the meantime unchanged, and skips those that no longer exist. `optimize` has an input queue depth of 1, so of the new problems arriving during a computation only the last is kept, and they do not pile up.

## Version events

Every resource automatically has an output port `<resource>.version` of type `fw::ResourceVersion`, which sends an increasing version number after each write. Connecting it to a `trigger` port runs a block whenever the resource is updated:

```yaml
edges:
  - temps.version -> report.v
```

A version event only signals that an update occurred. The handler always reads the resource's current content, which is not necessarily that version's content; where every version's full content is needed, use snapshots. A writer must not be triggered by the version events of a resource it writes; that forms a cycle and is a load error.

## versioned and copy-on-write types

The default lock policy is called `writer_pref`: readers wait while a write is in progress. If readers cannot wait (for example a control loop querying the map) and the data can be split into tiles, use `versioned` instead:

| | `writer_pref` (default) | `versioned` |
|---|---|---|
| Readers | May wait for the writer | Never wait; they get the latest complete version |
| Writer | Modifies in place | Modifies a copy, duplicating only the tiles it changes, and publishes it when done |
| An exception during a write | The modified parts remain | The whole write is discarded |
| Type requirement | Any | Must be a copy-on-write (COW) type |
| Suited to | Short writes, or writes that change a large part each time | Writes that change only a small part each time |

"Done" means the end of one handler call. Behavior blocks work per leaf node instead: each writing leaf publishes one version when it returns; see [Behavior trees](behavior-tree.md).

A COW type stores its data in `fw::TiledMap` and lists **all** of its members, in declaration order, with `FW_COW_TYPE`. For the design of tiles and keys, how long a `TileRef` is valid, how to use `for_each_changed`, and maps larger than memory, see [Tiled maps: fw::TiledMap](tiled-map.md).

```cpp
namespace ekf_nav {
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
}  // namespace ekf_nav

FW_COW_TYPE(ekf_nav::Grid, resolution, version, tiles);
```

The members of a COW type can only be `fw::TiledMap`, another COW type, or trivially copyable types (numbers, `std::array`). A member such as `std::vector` would have to be copied in full on every write, so it is rejected at compile time.

The interface of `fw::TiledMap<Key, Tile>`:

| Member | Purpose |
|---|---|
| `find(key)` | Read-only; returns a `const Tile*`, or `nullptr` if absent |
| `edit(key)` | For writing; returns a `fw::TileRef<Tile>` supporting `->`, `[]` and `.set(value)`, creating the tile if absent. Copies the tile first if necessary |
| `erase(key)` | Removes a tile; returns `bool` |
| `size()`, `empty()` | The number of tiles |
| `for_each(fn(key, const Tile&))` | Visits every tile |
| `for_each_changed(old, fn(key, const Tile* now))` | Visits only the tiles that differ from an old version |

Handlers are written identically under both policies; only `policy:` in the graph differs. A `fw::TileRef` is valid only within that call and must not be kept. When a write changes the whole map at once, `versioned` brings no benefit; use `writer_pref`.

`max_retained_tiles: N` is for monitoring: it warns when more than `N` tiles are retained by old versions, which usually means a reader keeps an old version for too long. It has no default; without it, nothing is checked.

In `ekf_nav`, `paint` changes only a few tiles of the map per scan, `match` reads the map at 10 Hz and should not be blocked by writes, and `export` reads a large area every two seconds. This is exactly the situation `versioned` is designed for.

## Saving and loading

With `store:`, a resource is loaded from its file at startup and saved back on a normal exit. The type provides two functions in its own namespace, which the framework finds through ADL:

```cpp
namespace ekf_nav {
void fw_save(const PoseGraph& g, const std::filesystem::path& file);
void fw_load(PoseGraph& g, const std::filesystem::path& file);
}
```

```yaml
graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
```

| Key | Meaning |
|---|---|
| `store: "data://x"` | Where it is saved, corresponding to the project's `data/x` |
| `create_if_missing: true` | Starts from a default-constructed value when the file does not exist. Without it, a missing file fails the start |
| `backup_on_open: true` | Backs up the existing file at startup; backups are stored in `<file>.backups/` |
| `keep: N` | The number of backups kept. Required with `backup_on_open` |

Saving happens only on a normal exit (cleanup); there is no automatic saving while running. Writing is atomic; after a crash the previously saved file remains. Backups are listed with `fw data backups data://graph/graph.txt` and, once the box has stopped, restored with `fw data restore data://graph/graph.txt --backup 0`. In fw editor, **Restore…** in the resource's details lists them and puts the one chosen back.

## Snapshots

When only one block modifies the data, no resource is needed. That block keeps a COW type in its own members and sends it through an output port after each modification; readers receive it on a `latest` port. Sending copies only the index, and unchanged tiles are shared between versions, while each reader gets a version that never changes again:

```cpp
struct Mapper {
    GridMap map;  // this block's own: no resource, no lock
    void operator()(const Reading& in, GridMap& out) {
        map.tiles.edit(static_cast<int>(in.celsius))[0] = in.celsius;
        out = map;  // cheap: shares every tile that did not change
    }
};
FW_REGISTER_ALGORITHM_CLASS(Mapper, INPUTS(("in", Reading, trigger, QUEUE(32, drop_oldest))), OUTPUTS(("map", GridMap)));
```

With snapshots it is always clear who produces a version and when it is published. When snapshots solve the problem, no resource is needed.

## fw::File

Some libraries (for example RTAB-Map with its sqlite database) open and read and write files themselves during computation, so the data cannot be written out through ports. The framework then manages the file's location, backups and handling after crashes, and the block receives only the path:

```cpp
struct FileUser {
    void on_configure(fw::File& db) { /* hand db.path() to the library */ }
    void on_x(const Reading& in);
};

FW_REGISTER_ALGORITHM_CLASS(FileUser,
    RESOURCES(("db", fw::File, read_write)),
    ON(("x", Reading, trigger, QUEUE(32, drop_oldest)), &FileUser::on_x),
    ON_CONFIGURE(&FileUser::on_configure, USES("db")));
```

```yaml
resources:
  db: { plugin: "data://db/run.txt", create_if_missing: true, backup_on_open: true, keep: 2 }
```

`fw::File` is declared in the graph with `plugin:` rather than `type:`. Its access is `read` or `read_write`, its parameter `const fw::File&` or `fw::File&`, and it provides `path()` and `uri()`. The framework does not lock it; instead it ensures at load time that a file has only one `read_write` user. Besides `create_if_missing`, `backup_on_open` and `keep`, as for `store:`, it has the following options:

| Key | Meaning |
|---|---|
| `after_crash: use_as_is` | The default. If the file was not closed properly last time, it is used as is and degraded is reported |
| `after_crash: restore_last_clean` | If the file was not closed properly last time, the most recent backup taken after a proper close is used instead |
| `validate: name` | Checks a backup's content with this function when choosing one, and skips one that fails; the function is `std::string fn(const std::filesystem::path& file)`, which returns an empty string when the file is good and what is wrong otherwise, registered with `FW_REGISTER_FILE_VALIDATOR("name", &fn)` (in the editor, `New block…`'s kind `file_validator` writes its stub) |
| `copy_on_open: true` | Gives the block a copy, deleted at the end, leaving the original unchanged. Suited to replay; cannot be combined with the write-related options |

A file left behind by a crash is always backed up first and is never overwritten directly. Do not use `fw::File` for what ports can do: to save at the end of a run, `store:` or `out://` ([out://](files.md#out)) is simpler.
