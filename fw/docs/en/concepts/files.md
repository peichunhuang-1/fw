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

All plugin callbacks take a `fw::PluginContext&`, which provides `path()` (the actual file path), `uri()`, `fragment()`, `root()`, `emit()`, `report()`, `warn()` and `params<T>()`. When a plugin has several outputs, connections name the port: `map://site.bin:snapshot -> loc.map`.

When a file a plugin reads belongs to the package itself (such as `orb_slam3_fw`'s vocabulary `orb_vocabulary://ORBvoc.bin`), the project installs it to `share/<package>/<prefix>/` with an ordinary `install()` in its `CMakeLists.txt`:

```cmake
install(FILES orb_vocabulary/ORBvoc.bin DESTINATION share/${PROJECT_NAME}/orb_vocabulary)
```

`fw pack` packs what is installed, so these files go into the `.deb` too. When another project places this package's sub-graph, that is the file the sub-graph reads ([Graph file: URIs in a sub-graph](../reference/graph-file.md)); the values in its `config/` are changed by the placing project with an overrides file on the instance's `config` pin. `fw` installs only `config/`, sub-graphs, behavior trees and root graphs by itself.

For data larger than memory, where parts must be loaded by location, the framework provides `fw::WorkingSet`; see [Larger than memory: fw::WorkingSet](tiled-map.md#larger-than-memory-fwworkingset).

## File-writing plugins

To store an in-process type in a custom format, declare write ports on a plugin. The write handlers run on the plugin's dedicated thread:

```cpp
struct TrajWriter {
    std::ofstream f;
    void on_configure(fw::PluginContext& ctx) { f.open(ctx.path()); }
    void on_n(fw::PluginContext& ctx, const int& n) {
        f << n << "\n";
        ctx.wrote(sizeof(n));  // write statistics
    }
    void on_eos(fw::PluginContext&) { f.close(); }
};

FW_REGISTER_FS_PLUGIN(TrajWriter, PREFIX("traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &TrajWriter::on_n),
    ON_CONFIGURE(&TrajWriter::on_configure),
    ON_EOS(&TrajWriter::on_eos));
```

```yaml
edges:
  - src.n -> traj://run.txt
```

A write port must declare a `QUEUE`, because dropped data means an incomplete file; the plugin becomes degraded when any data is dropped. The target folder (`traj/` here) must exist beforehand.

### Writing without damaging a file

`ctx.path()` is the real file, and fw does not stand between it and the plugin: what the plugin does to it is done. `TrajWriter` above empties the file of the last run as soon as it opens it, and a crash halfway leaves a file cut short. Only some writes are protected by fw:

| Who writes | What fw does |
|---|---|
| `out://`, `state://` | Writes `<file>.partial` and renames it when it is complete |
| A resource's `store:` | The same: after a crash, the file saved last is still there |
| `fw::File` (`data://`) | Backs up what a crash left before anything opens it; with `backup_on_open`, also at every start ([Resources](resources.md)) |
| A plugin of your own | Nothing: the plugin has to do it |

Do in a plugin what fw does: write another file, and give it the real name once it is complete. The old file is then there until the new one is:

```cpp
struct SafeTrajWriter {
    std::ofstream f;
    std::string partial;
    void on_n(fw::PluginContext& ctx, const int& n) {
        if (!f.is_open()) {  // at the first value: a run that writes nothing leaves the old file
            partial = ctx.path() + ".partial";
            std::filesystem::create_directories(std::filesystem::path(partial).parent_path());
            f.open(partial);
        }
        f << n << "\n";
        if (!f) return ctx.report(fw::Health::error, "cannot write " + partial);  // a full disk, for example
        ctx.wrote(sizeof(n));
    }
    void on_cleanup(fw::PluginContext& ctx) {
        if (!f.is_open()) return;
        f.close();
        if (!f) return ctx.report(fw::Health::error, partial + " is incomplete");  // the old file stays
        std::filesystem::rename(partial, ctx.path());
    }
};

FW_REGISTER_FS_PLUGIN(SafeTrajWriter, PREFIX("safe_traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &SafeTrajWriter::on_n),
    ON_CLEANUP(&SafeTrajWriter::on_cleanup));
```

- Rename in `ON_CLEANUP`, which also runs when the graph is stopped; `ON_EOS` runs only when the data ends.
- Check the stream after writing and after closing, and `report` the failure: a stream that fails says nothing by itself, and the run would look healthy.
- The `.partial` must be in the same folder as the file: a rename within one file system replaces the file in one step.
- This is enough for a crash of the process. To be safe from a power cut too, `fsync` the `.partial` before the rename.

When the caller needs to confirm that data has reached the disk, use a call connection with `fw::WriteFile<T>` instead of a plain output; see `fw/include/fw/write_file.hpp`.
