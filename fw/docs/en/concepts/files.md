[fw documentation](../README.md) › Concepts

# Files and URIs

Files in a graph are always written as URIs. A URI's prefix is the name of a folder in the project and also decides which plugin handles it:

```text
config://sensors/lidar.yaml#/extrinsic
  │        │                   └─ fragment: a path inside the YAML
  │        └─ file: <project>/config/sensors/lidar.yaml
  └─ prefix: the folder, and the plugin that handles it
```

A path must not start with `/` or contain `..` or `:`. Do not quote URIs written in connections.

## Built-in prefixes

| Prefix | Direction | Use |
|---|---|---|
| `config://` | Read; a write is a proposal | Parameters ([Parameters](params.md)) |
| `data://` | Used by resources | `store:` and `fw::File` ([Shared resources](resources.md)) |
| `bags://` | Used by the `file:` of an mcap driver | Recordings for replay ([Replay](recording.md#replay)) |
| `out://` | Write | Output results |
| `state://` | Read and write | State to resume from at the next start |

## out://

When an output is connected to an `out://` URI, its data is written to the file; the block itself opens no file. `ekf_nav` records its poses as a trajectory file:

```yaml
edges:
  - ekf.pose -> [ros.pose, mission.pose, state://last_pose, out://traj/live-{start}.mcap]
```

The behavior depends on the extension: `.yaml` replaces the whole file with the newest value each time; `.mcap` appends each value and can be replayed later. The path may contain `{start}` (the start time, formatted `YYYYmmdd-HHMMSS`) and `{box}`. The written type must have a `.msg` form. The file is first written under a `.partial` name and renamed only on a normal exit; a crashed process leaves the `.partial` file behind.

Writing takes place on a dedicated thread and does not occupy a worker. The default queue holds 1024 values and drops newly arrived ones when full; it can be adjusted on the connection: `{ from: ekf.pose, to: out://traj/x.mcap, queue: 4096 }`.

## state://

A `state://` URI can be both written and read. What is read is the value left by the **previous run**; values written during this run are not sent from the reading side, so no self-feedback occurs.

The EKF uses it to continue from its last position after a restart:

```yaml
edges:
  - state://last_pose -> ekf.last
  - ekf.pose -> [..., state://last_pose]
```

On the first run there is no state file and `ekf.last` has no value, so the EKF receives it as `fw::Optional` ([Lifecycle callbacks and end of data](algorithm-class.md#lifecycle-callbacks-and-end-of-data)). State files are stored in the project's `state/` folder.

The difference between state and parameters is that a write to `state://` takes effect directly without confirmation, whereas a write to `config://` is a proposal subject to review ([Parameters proposed by an algorithm](params.md#parameters-proposed-by-an-algorithm)).

## File-reading plugins

Read-only files with a custom format that several blocks share (vocabularies, calibration files, offline maps) are best written as filesystem plugins. A plugin defines a new URI prefix and appears in the graph as a data source:

**`filesystem/plugins/words.cpp`**

```cpp
using WordList = std::vector<std::string>;
FW_REGISTER_TYPE(WordList, "learn/WordList")

namespace {
struct WordsPlugin {
    void on_configure(fw::PluginContext& ctx) { load(ctx); }
    void on_changed(fw::PluginContext& ctx) { load(ctx); }
    void load(fw::PluginContext& ctx) {
        std::ifstream f(ctx.path());
        if (!f) throw std::runtime_error("cannot read " + ctx.path());
        WordList words;
        for (std::string w; f >> w;) words.push_back(w);
        ctx.emit("words", std::move(words));
    }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(WordsPlugin, PREFIX("vocab"),
    OUTPUTS(("words", WordList, GUARANTEED)),
    ON_CONFIGURE(&WordsPlugin::on_configure),
    ON_FILE_CHANGED(&WordsPlugin::on_changed));
```

```yaml
edges:
  - vocab://words.txt -> cnt.words      # <project>/vocab/words.txt
```

| Clause | Meaning |
|---|---|
| `PREFIX("x")` | The URI prefix, which is also the folder name; lowercase letters, digits and underscores only |
| `OUTPUTS((port, T, GUARANTEED))` | `GUARANTEED` means the output always has a value after `ON_CONFIGURE`. A `latest` port connected to it needs no `INIT` and can be used in lifecycle callbacks |
| `ON_FILE_CHANGED(&C::fn)` | Called when the file changes; without it the file is not watched |
| `PARAMS(T)` | The plugin's own parameters; written in the graph as `config://ws.yaml -> maps://site/:params` |
| `ONE_INSTANCE` | The same file is loaded only once in the whole graph |

All plugin callbacks take a `fw::PluginContext&`, which provides `path()` (the actual file path), `uri()`, `fragment()`, `root()`, `emit()`, `report()`, `exceptions()`, `warn()` and `params<T>()`. When a plugin has several outputs, connections name the port: `map://site.bin:snapshot -> loc.map`.

When a file a plugin reads belongs to the package itself (such as `orb_slam3_fw`'s vocabulary `orb_vocabulary://ORBvoc.bin`), the project installs it to `share/<package>/<prefix>/` with an ordinary `install()` in its `CMakeLists.txt`:

```cmake
install(FILES orb_vocabulary/ORBvoc.bin DESTINATION share/${PROJECT_NAME}/orb_vocabulary)
```

`fw pack` packs what is installed, so these files go into the `.deb` too. When another project places this package's sub-graph, that is the file the sub-graph reads ([Graph file: URIs in a sub-graph](../reference/graph-file.md)); the values in its `config/` are changed by the placing project with an overrides file on the instance's `config` pin. `fw` installs only `config/`, sub-graphs, behavior trees and root graphs by itself.

For data larger than memory, where parts must be loaded by location, the framework provides `fw::WorkingSet`; see [Larger than memory: fw::WorkingSet](tiled-map.md#larger-than-memory-fwworkingset).

## File-writing plugins

To store an in-process type in a custom format, declare write ports on a plugin and write to `ctx.output()`, an ordinary `std::ostream`. The write handlers run on the plugin's dedicated thread:

```cpp
struct TrajWriter {
    void on_n(fw::PluginContext& ctx, const int& n) { ctx.output() << n << "\n"; }
};

FW_REGISTER_FS_PLUGIN(TrajWriter, PREFIX("traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &TrajWriter::on_n));
```

```yaml
edges:
  - src.n -> traj://run.txt
```

A write port must declare a `QUEUE`, because dropped data means an incomplete file; the plugin becomes degraded when any data is dropped.

### Writing without damaging a file

What is written to `ctx.output()` goes to `<file>.partial`, and fw gives it the file's name once it is complete. Until then the file of the last run is there, for whoever reads it and after a crash:

| When | What happens |
|---|---|
| The first `ctx.output()` | The folder and the `.partial` are made. A run that writes nothing leaves the old file |
| The data ends | After `ON_EOS` returned (or at once, without one), the `.partial` is put on disk (`fsync`) and replaces the file in one step |
| The graph is stopped before that | The same, after `ON_CLEANUP` returned: the file has what there was until then |
| A write fails (a full disk), or `ON_EOS` or `ON_CLEANUP` throws | The plugin is in error and says so. The old file stays, and the `.partial` too, to look at |
| The process crashes, or the power is cut | The old file stays; the next run writes its `.partial` over the one left behind |

A format with an end of its own, such as a closing bracket, writes it in both callbacks, because `ON_EOS` runs only when the data ends, and `ON_CLEANUP` always. After the end of the data the file is complete, and `ctx.output()` throws:

```cpp
struct JsonWriter {
    bool open = false;
    void on_n(fw::PluginContext& ctx, const int& n) {
        ctx.output() << (std::exchange(open, true) ? "," : "[") << n;
    }
    void end(fw::PluginContext& ctx) {  // ON_EOS(&JsonWriter::end), ON_CLEANUP(&JsonWriter::end)
        if (std::exchange(open, false)) ctx.output() << "]";
    }
};
```

For a file that is replaced as a whole, such as the latest map or the answer to a request to save, `ctx.write_file(bytes)` does all of the above in one call: when it returns, the new file is on disk. It throws when it cannot, and the old file stays.

```cpp
void on_map(fw::PluginContext& ctx, const Map& map) { ctx.write_file(to_bytes(map)); }
```

Both count the bytes for the statistics, and both are for the plugin's callbacks only, not for threads of its own.

Who else writes a file, and what fw does for it:

| Who writes | What fw does |
|---|---|
| `out://`, `state://`, a resource's `store:` | The same as above |
| `fw::File` (`data://`) | Backs up what a crash left before anything opens it; with `backup_on_open`, also at every start ([Resources](resources.md)) |
| A library that opens `ctx.path()` by itself | Nothing: it writes the real file. Give it `ctx.path() + ".partial"`, check its errors, `report` them, and rename the file in `ON_CLEANUP`; `ctx.wrote(bytes)` counts what it wrote |

When the caller needs to confirm that data has reached the disk, use a call connection with `fw::WriteFile<T>` instead of a plain output; see `fw/include/fw/write_file.hpp`.
