[fw documentation](../README.md) › Reference

# spec: blocks and types as JSON

A spec is what `fw scaffold` makes, written as JSON (`fw_spec` 1.4): one spec describes one registration or one struct, such as a block's kind, ports, handlers and options, or the fields of a parameter structure. It says everything the flags say, and what they cannot (handlers, port and block options, a type's options). fw editor and Claude Code both use it.

These commands read and write specs:

| Command | What it does |
|---|---|
| `fw scaffold --spec <file \| -> [--json]` | Writes new files from a spec |
| `fw spec check [--json] [--stdin-files]` | Reads a spec from stdin and says how fw would write it, and whether it can; writes nothing |
| `fw spec show <file>[#<name>] [--json] [--stdin-files]` | Reads a file's registrations as specs; read only |
| `fw spec list [--json] [--stdin-files]` | Lists every registration and struct of the project |
| `fw spec apply <file>[#<name>] [--rename <old>=<new>]... [--json] [--edits] [--stdin-files]` | Reads a changed spec from stdin and rewrites an existing registration or struct |
| `fw spec schema [--json]` | The keys each kind can have; `--json` gives the JSON Schema |

It has three uses: to **create new files**, to **read existing ones**, and to **change existing ones** (only what differs is rewritten; see [fw spec apply](#fw-spec-apply)).

## An example

```bash
fw scaffold FilterParams --kind params --field gain:double=0.5
cat > smooth.json <<'EOF'
{ "fw_spec": "1.2", "kind": "algorithm", "name": "Smooth",
  "inputs": [{ "name": "imu", "type": { "id": "sensor_msgs/msg/Imu" }, "role": "trigger" },
             { "name": "params", "type": { "id": "demo::FilterParams" }, "role": "latest" }],
  "outputs": [{ "name": "out", "type": { "id": "sensor_msgs/msg/Imu" } }] }
EOF
fw spec check < smooth.json        # fw spec check: it writes algorithms/Smooth/Smooth.cpp
fw scaffold --spec smooth.json
```

`fw scaffold --spec` writes `algorithms/Smooth/Smooth.cpp` and, as with flags, adds the packages it needs to `CMakeLists.txt` and `package.xml`:

```cpp
namespace {
void Smooth(const sensor_msgs::msg::Imu& imu, const demo::FilterParams& params, sensor_msgs::msg::Imu& out) {
    // TODO: the block's work
}
}  // namespace

FW_REGISTER_ALGORITHM(Smooth,
    INPUTS(("imu", sensor_msgs::msg::Imu, trigger), ("params", demo::FilterParams, latest)),
    OUTPUTS(("out", sensor_msgs::msg::Imu)));
```

`fw spec show algorithms/Smooth/Smooth.cpp --json` reads back the same spec (with `file` and `form` added).

## The envelope (`spec`)

A spec is one JSON object, read as strict JSON (RFC 8259): a comment, a trailing comma or a string in single quotes is an error. Each kind can have the keys below; a key on another kind is an error. `fw spec schema` lists this table too.

A number is written into the C++ as the shortest text that reads back as the same number: `1.50` is written `1.5`, and `1e3` is written `1000.0`. A whole number is written as it is given.

| Key | For | Meaning |
|---|---|---|
| `fw_spec` | all | The version, major.minor, such as `"1.4"`. fw reads any 1.x |
| `kind` | all | What it is; see [Kinds](#kinds-kind) |
| `name` | all | A block: its function's or class's name, which is also its registered name. A struct: its C++ name, without the namespace |
| `file` | all | Where it is. May be left out for a new one; when given, it must be where fw puts it (table below). Always there when read |
| `namespace` | params, hardware, type, enum, service | The struct's namespace; a new one is always the package's |
| `form` | algorithm, bt_action, bt_condition | `function` or `class`. Left out, fw decides; see [Form](#form) |
| `inputs` | algorithm, BT leaves, device, fs_plugin, ros_output, tf_output | Inputs; see [Inputs](#inputs-input) |
| `outputs` | algorithm, bt_action, bt_stateful, device, driver, mcap_driver, fs_plugin, ros_input | Outputs; see [Outputs](#outputs-output) |
| `resources` | algorithm, BT leaves | Shared resources; see [Resources](#resources-resource) |
| `calls` | algorithm | The services it calls; see [Calls](#calls-call) |
| `serves` | algorithm, fs_plugin | The services it provides; see [Serves](#serves-serve) |
| `handlers` | algorithm, BT leaves, device, fs_plugin | A class's handlers; see [Handlers](#handlers-handler) |
| `period` | algorithm, device | A timer: what starts a function with no trigger input; how often a device reads outside a group. See [Period](#period-period) |
| `options` | algorithm, bt_action, bt_stateful | The block's options; see [Options](#options-options) |
| `params` | driver, fs_plugin | Its parameter structure (`PARAMS(T)`), a type |
| `prefix` | fs_plugin | Its URIs' prefix, also its folder (`PREFIX("x")`) |
| `one_instance` | fs_plugin | One instance of a file in the whole graph (`ONE_INSTANCE`) |
| `srv` | ros_service_in, ros_service_out | The service's `.srv`, a type given by `id` only |
| `on_error` | ros_service_in | The function that answers the outside caller when the call inside the graph fails |
| `hints` | driver | Hints for a new file's body only: not in the registration, not read back; see [Hints](#hints-hints) |
| `id` | type, enum | The type ID, `<package>/<Name>`; may be left out for a new one |
| `fields` | params, hardware, type, msg | Fields; see [Fields](#fields-field) |
| `groups` | params | The parameter groups' options; see [Groups](#groups-group) |
| `wire` | type | The `.msg` it crosses boxes as (`FW_REGISTER_TYPE`'s third argument), a type given by `id` only |
| `adapter` | type | `true`: the TypeAdapter between it and `wire`, written in the new type's header |
| `view` | type | What a tap records of it (`VIEW(msg, &fn)`); see [View](#view-view) |
| `cow` | type | `true`: copy on write (`FW_COW_TYPE`), every member in declaration order |
| `tile` | type | `"checked"` is `FW_TILE_TYPE`, `"unchecked"` is `FW_TILE_UNCHECKED` |
| `store` | type | `true`: it can be stored in `data://`; fw writes stubs of `fw_save` and `fw_load` |
| `values` | enum | The enum's names, in order |
| `constants` | msg | The `.msg`'s constants; see [Constants](#constants-constant) |
| `request` | service | The service's `struct Request` fields; see [Fields](#fields-field) |
| `response` | service | The service's `struct Response` fields; see [Fields](#fields-field) |
| `function` | file_validator | The function that checks a file; left out, `<snake>_ok`: `run_db_ok` for `RunDb` |
| `derived` | all | What `fw spec check` derives; ignored when given back to fw |

A new file goes where fw puts its kind:

| Kind | Where |
|---|---|
| algorithm, BT leaves, ROS boundary | `algorithms/<name>/<name>.cpp` |
| driver, mcap_driver | `drivers/<name>/<name>.cpp` |
| device | `devices/<name>/<name>.cpp` |
| fs_plugin | `filesystem/plugins/<name>/<name>.cpp` |
| params, hardware | `params/<snake>.hpp` |
| type, enum, service | `types/<snake>.hpp`; with `view` or `store`, also `types/<snake>.cpp` |
| file_validator | `types/<snake>_validator.cpp` |
| msg | `msg/<Name>.msg` |

## Kinds (`kind`)

| kind | Registration | Form | What it may have |
|---|---|---|---|
| `algorithm` | `FW_REGISTER_ALGORITHM`, `_CLASS` | function or class | inputs, outputs, resources, calls, serves, handlers, period, options |
| `bt_action` | `FW_REGISTER_BT_ACTION`, `_CLASS` | function or class | inputs (latest, inout), outputs, resources, options (threads only); handlers (tick) when a class |
| `bt_stateful` | `FW_REGISTER_BT_ACTION_CLASS` with `ON_START`, `ON_RUNNING`, `ON_HALTED` | always a class | as bt_action; its handlers are start, running, halted |
| `bt_condition` | `FW_REGISTER_BT_CONDITION`, `_CLASS` | function or class | inputs (latest), resources (read); handlers (tick) when a class |
| `device` | `FW_REGISTER_DEVICE` | always a class | inputs (latest: parameters; trigger: what it writes), outputs (what it reads), handlers (read, data, lifecycle), period |
| `driver` | `FW_REGISTER_DRIVER` | always a function | params, outputs, hints |
| `mcap_driver` | `FW_REGISTER_MCAP_DRIVER` | no code | outputs |
| `fs_plugin` | `FW_REGISTER_FS_PLUGIN` | always a class | prefix, one_instance, params, inputs (its write ports), outputs, serves, handlers |
| `ros_input` | `FW_REGISTER_ROS_INPUT` | no code | outputs |
| `ros_output`, `tf_output` | `FW_REGISTER_ROS_OUTPUT`, `FW_REGISTER_TF_OUTPUT` | no code | inputs (trigger) |
| `ros_service_in` | `FW_REGISTER_ROS_SERVICE_IN` | its error function only | srv, on_error |
| `ros_service_out` | `FW_REGISTER_ROS_SERVICE_OUT` | no code | srv |
| `params` | `FW_PARAMS` | struct | namespace, fields, groups |
| `hardware` | `FW_HARDWARE` | struct | namespace, fields |
| `type` | `FW_REGISTER_TYPE` | struct | namespace, id, fields, wire, adapter, view, cow, tile, store |
| `enum` | `FW_ENUM` | `enum class` | namespace, id, values |
| `msg` | `rosidl_generate_interfaces` | a `.msg` file | fields, constants |
| `service` | paired `FW_REGISTER_TYPE` (`Request`, `Response`) | nested structs | namespace, request, response |
| `file_validator` | `FW_REGISTER_FILE_VALIDATOR` | a function | function |

- **An actuator** is not a kind: an algorithm with an output `device: true`, or with a `safe_stop` handler, is one ([Devices and actuators](../concepts/device.md)). It is always a class, and fw writes its `SAFE_STOP`.
- **The ROS boundary and mcap drivers** are registrations only; topics, service names and files are in the graph. A ROS output's and a TF output's inputs are trigger; a port's type must cross ROS (a `.msg`, or a type registered with a `.msg` form).
- **A filesystem plugin**'s callbacks take `fw::PluginContext&` first and have no `uses` or `emits`; it sends with `ctx.emit`. Each write port has a `queue`.
- **A msg** writes `msg/<Name>.msg` and adds rosidl's lines to `CMakeLists.txt` and `package.xml` ([Data types](../concepts/types.md)).

### Form

- With no `form`: it is a class when it has handlers, calls or serves, is an actuator, or two or more things start it (trigger inputs, groups of sync inputs, `period`); otherwise a function. `fw spec check`'s `derived.form.forced_by` says why it cannot be a function, with `"form": "class"` written out too.
- **A function**: one function whose parameters are its inputs, resources and outputs, in order. One thing starts it.
- **A class with one handler**: with `"form": "class"` and no handler for its data, its handler is `operator()`, and its members keep state; `handlers` lists only its lifecycle callbacks and the like.
- **A class with several handlers**: one handler per thing that starts it. fw writes its own for what the spec leaves out.

## Types (`type`) and values

The type of a port, a resource, a service and `params` is an object:

| Key | Meaning |
|---|---|
| `id` | The type ID as `fw types` lists it: `fw/float64`, `sensor_msgs/msg/Imu`, `demo/Goal`. A FW_PARAMS or FW_HARDWARE structure's ID is its C++ name, such as `demo::FilterParams`; one in no namespace has its name alone |
| `cpp` | Its C++ spelling, written into the file as it is |

- `id` alone is enough: `fw types` gives the C++ name and the `#include`.
- `cpp` alone is written as it is; `fw types` finds its header by that name, and when it cannot, there is no `#include` and `check` warns. A service struct of the project's own (with `Request` and `Response`) is given this way, such as `{"cpp": "demo::AddSrv"}`.
- Read by `fw spec show`, `cpp` is the file's spelling and `id` the ID fw finds for it (a built-in type, a full name, the file's `using`, the file's namespace). `cpp` stays only when the file spells it otherwise than fw would.
- A ROS service's `srv` and a type's `wire` take `id` only: fw writes their C++.

### Values (`cpp`)

| Form | Meaning |
|---|---|
| A literal | A JSON number, `true`/`false`, a string |
| `{"cpp": "..."}` | C++, written into the file as it is; only the build checks it. Read from a file, a constant or an expression is given this way, such as `INIT(ekf_nav::EkfState{})` |
| A duration | An integer of ns, or `{"cpp": ...}`; `MAX_WAIT` also takes `"unbounded"`. Written as `std::chrono::<unit>(n)`, with the largest unit that divides it |

The `{"cpp": ...}` object has one key:

| Key | Meaning |
|---|---|
| `cpp` | The C++ text, one line |

### Field types

A field's type in params, hardware and type is a string (or `{"id": ..., "cpp": ...}`, keeping the file's spelling):

| Written | C++ |
|---|---|
| `bool`, `string` | `bool`, `std::string` |
| `float32`, `float64` | `float`, `double` |
| `int8`…`int64`, `uint8`…`uint64` | `int32` is `int`; the others are `std::int64_t` and the like |
| `T[]` | `std::vector<T>` |
| `T[N]` | `std::array<T, N>` |
| a type ID | another struct, a `.msg` or an enum |
| `{"cpp": "..."}` | as written, such as `fw::TiledMap<std::int64_t, Tile>` |

Suffixes apply left to right: `float64[3][]` is `std::vector<std::array<double, 3>>`. The C array `double cov[9]` reads as `{"id": "float64[9]", "cpp": "double[9]"}` and is written back as a C array. A list's value is a JSON array, such as `[1, 0, 0]`.

A msg's fields are written as a `.msg` has them: `float64`, `string<=16`, `T[]`, `T[N]`, `T[<=N]`; another package's message as `geometry_msgs/Pose`, one of this package by its name only.

## Ports

Within a block, the names of inputs, outputs, resources, calls and serves are all different; a BT leaf's ports cannot be called `name`, `child` or `children`. An array's order is the registration's and the parameters' order.

### Inputs (`input`)

```json
{ "name": "gps", "type": { "id": "sensor_msgs/msg/NavSatFix" }, "role": "trigger", "queue": { "depth": 16, "policy": "drop_oldest" } }
```

| Key | Registration | Rules |
|---|---|---|
| `name` | the port's name | required |
| `type` | the port's type | |
| `role` | `trigger`, `latest`, `sync`, `inout` | `inout` is a BT leaf's only. Left out: trigger for the only input, a class's or a device's, latest for a BT leaf's; otherwise written as `TODO_trigger_or_latest` |
| `queue` | `QUEUE(n, policy)`; see [Queues](#queues-queue) | trigger and sync only; a plugin's write port must have one |
| `max_wait` | `MAX_WAIT(t)` on the port | an algorithm's trigger inputs only |
| `init` | `INIT(v)` | latest only |
| `coalesce` | `COALESCE` | a plugin's write ports only |
| `optional` | the parameter is `fw::Optional<const T&>` | latest only, and only in a block with one handler; a class with handlers says it in the handler's `uses` |
| `watchdog` | `WATCHDOG("port", t)` | an actuator's command ports only |

Trigger ports are in `inputs` too, and a handler names them. fw decides which clause a port goes in: a function and `operator()` put every input in `INPUTS`; a class with several handlers puts latest in `INPUTS`, trigger in `ON`, sync in `ON_SYNC`, an emergency input in `ON_EMERGENCY`.

### Outputs (`output`)

| Key | Registration | Rules |
|---|---|---|
| `name` | the port's name | required |
| `type` | the port's type | |
| `stream` | `STREAM(n)` | |
| `guaranteed` | `GUARANTEED` | filesystem plugins only |
| `device` | an output that writes a device; `SAFE_STOP` sends its stop value | algorithms only |

### Resources (`resource`)

| Key | Registration | Rules |
|---|---|---|
| `name` | the port's name | required |
| `type` | the resource's type | |
| `access` | `read`, `write`, `read_write` | `read_write` is `fw::File`'s only; a `fw::File` is `read` or `read_write`. Left out, written as `TODO_read_or_write` |
| `nonblocking` | `NONBLOCKING` | `read` only, not `fw::File` |

### Calls (`call`)

| Key | Registration | Rules |
|---|---|---|
| `name` | the call port's name | required |
| `srv` | the service type: a `.srv`'s `id` (`<package>/srv/<Name>`), or the `cpp` of a service struct of the project's own | required |
| `max_inflight` | `MAX_INFLIGHT(n)` | 1 when left out |
| `timeout` | `TIMEOUT(t)` | 1 s when left out |

Each call port is used by a handler (in its `uses`; the handlers fw writes itself use every call port), and has a `reply` handler for its replies; fw writes `on_<port>_reply` when the spec has none. Only a class calls ([Call connections](../concepts/calls.md)).

### Serves (`serve`)

| Key | Registration | Rules |
|---|---|---|
| `name` | the serve port's name | required |
| `srv` | the service type, as for a call | required |

Each serve port has a `serve` handler; fw writes `on_<port>` when the spec has none.

## Handlers (`handler`)

```json
{ "kind": "data", "method": "on_imu", "triggers": ["imu"], "uses": [{ "port": "params" }], "emits": ["state"], "max_wait": "unbounded" }
```

| Key | Meaning |
|---|---|
| `kind` | The handler's kind; see the table below. Required |
| `method` | The member function's name; left out, fw's: `on_<trigger port>`, `on_synced`, `on_period`, `on_eos`, `on_configure`; with several sync groups, `on_<port>_<port>` and `on_<port>_<port>_timeout`; a device's `write_<port>`, `read`, `open`, `close`; an actuator's `safe_stop`; a BT leaf's `tick`, `start`, `running`, `halted` |
| `triggers` | data and emergency: the one port that runs it. sync and sync_timeout: the sync ports of its group, in the order of the inputs; with one group they may be left out. See [Several sync groups](#several-sync-groups) |
| `period` | a period handler's period (`ON_PERIOD(t, ...)`) |
| `catchup` | a period handler: a missed period is run, not skipped |
| `timeout` | how long a sync_timeout handler waits for its sync group (`SYNC_TIMEOUT(t, ...)`) |
| `sync_exact` | a sync handler: its group's own `SYNC_EXACT`. Not with `sync_slop`; with neither, as `options` says |
| `sync_slop` | a sync handler: its group's own `SYNC_SLOP(t)` |
| `uses` | the latest inputs, resources and call ports it uses (`USES(...)`); see [Uses](#uses-use) |
| `emits` | the outputs it may send (`EMITS(...)`) |
| `max_wait` | a data or sync handler: its trigger port's `MAX_WAIT`; a reply or serve handler: its call or serve port's |
| `call` | a reply handler's call port |
| `serve` | a serve handler's serve port |

A handler with no `uses` or `emits` uses nothing and sends nothing. The member function's parameters are in this order:

| kind | Clause | For | Parameters |
|---|---|---|---|
| `data` | `ON` | algorithm, device (a write), fs_plugin (a write) | trigger → uses → emits |
| `sync` | `ON_SYNC` | algorithm | each sync port → uses → emits |
| `sync_timeout` | `SYNC_TIMEOUT` | algorithm | each sync port as `fw::Optional` → uses → emits |
| `period` | `ON_PERIOD` | algorithm | uses → emits |
| `eos` | `ON_EOS` | algorithm (not an actuator), fs_plugin | uses → emits |
| `configure`, `activate`, `deactivate`, `cleanup` | `ON_CONFIGURE` and so on | every kind with handlers | uses |
| `reply` | `CALLS` | algorithm | `const fw::Reply<Srv>&` → uses → emits |
| `serve` | `SERVES` | algorithm, fs_plugin | Request → `fw::Responder<Srv>` → uses → emits |
| `emergency` | `ON_EMERGENCY` | actuator | trigger → uses; returns `bool` |
| `safe_stop` | `SAFE_STOP` | actuator | `fw::StopReason` → uses → the outputs that write devices |
| `read` | `ON_READ` | device | `fw::ReadContext&` → uses |
| `tick` | `ON_TICK` | bt_action, bt_condition | uses → emits; returns `fw::bt::Status` |
| `start`, `running`, `halted` | `ON_START` and so on | bt_stateful | uses → emits |
| `file_changed` | `ON_FILE_CHANGED` | fs_plugin | `fw::PluginContext&` |

- A handler that uses a call port calls it: its first parameter is `fw::Context&`.
- The latest inputs `SAFE_STOP` and `ON_HALTED` use are always `fw::Optional`: fw makes them so when `optional` is not given.
- What starts the block and has no handler gets fw's own: it uses every latest input, resource and call port, and sends every output. A device's `open` and `close` and a filesystem plugin's `configure` are added only when `handlers` is not given at all; `"handlers": []` leaves them out.
- fw orders the handlers itself, whatever the spec's order.

### Several sync groups

A sync handler matches one group of inputs. With several groups, each sync handler lists its own in `triggers`, and each group can have its own way of matching and its own timeout ([Several sync groups](../concepts/algorithm-class.md#several-sync-groups)):

```json
"handlers": [
  { "kind": "sync", "triggers": ["left", "right"], "emits": ["pose"], "sync_exact": true },
  { "kind": "sync", "triggers": ["wheel", "gyro"], "emits": ["pose"], "sync_slop": 5000000 },
  { "kind": "sync_timeout", "triggers": ["wheel", "gyro"], "timeout": 200000000 }
]
```

- A group has two or more sync inputs, and an input is in one group.
- A sync handler without `triggers` matches the inputs that no other sync handler lists, so at most one can leave them out. Inputs that no sync handler lists get a handler of fw's own.
- A sync_timeout handler's `triggers` are those of the group it waits for; with one group they may be left out.

### Uses (`use`)

| Key | Meaning |
|---|---|
| `port` | a latest input, a BT leaf's inout port, a resource or a call port. Required |
| `optional` | latest only: the parameter is `fw::Optional`, and the handler runs without a value |

## The rest of a block

### Period (`period`)

| Key | Meaning |
|---|---|
| `period` | The period in ns. Required |
| `catchup` | A missed period is run. Not for a device's period |

### Options (`options`)

`OPTIONS(...)` goes last in the registration ([Threads and reentrancy](../concepts/basics.md#threads-and-reentrancy)):

| Key | Registration | Rules |
|---|---|---|
| `threads` | `THREADS(n)` | at least 1; 1 when left out. A BT leaf's only option |
| `reentrant` | `FW_REENTRANT` | a block with one handler only (a function, `operator()`) |
| `restart_process` | `RESTART_PROCESS` | |
| `sync_exact` | `SYNC_EXACT` | not with `sync_slop`; the block has sync inputs. A sync handler's own comes first |
| `sync_slop` | `SYNC_SLOP(t)` | the block has sync inputs. A sync handler's own comes first |
| `max_wait` | the block's `MAX_WAIT(t)` | |

### Queues (`queue`)

| Key | Meaning |
|---|---|
| `depth` | How many it holds, at least 1. Required |
| `policy` | Which goes when it is full: `drop_oldest` or `drop_newest`. Required |

### Hints (`hints`)

| Key | Meaning |
|---|---|
| `loop_period` | A driver's loop period: written as `ctx.sleep_period(...)` in the new file's body. Not read back |

## Fields (`field`)

```json
{ "name": "max_speed", "type": "float64", "default": 1.5, "min": 0, "max": 5, "unit": "m/s", "group": "motion" }
```

| Key | Registration | For |
|---|---|---|
| `name` | the member's name | all, required |
| `type` | the member's type; see [Field types](#field-types) | all, required |
| `default` | the member's first value and `DEFAULT(v)` | params |
| `init` | the member's first value | type |
| `min`, `max` | `RANGE(min, max)`, given together | params' numbers and lists of numbers |
| `desc` | `DESC("...")` | params, hardware |
| `key` | `KEY("k")`: the YAML key, when it is not the member's name | params, hardware |
| `unit` | `UNIT("m")` | params (any text); hardware: required for a number, one of `fw/units.hpp` |
| `group` | its `GROUP` | params |

- **params** fields are numbers, bools, strings and lists of them, or another FW_PARAMS structure. A group's fields are put together.
- **hardware** fields are numbers (with a `unit`), a list of numbers, a bool or a string; no `default`, `min`, `max` or `group` ([Hardware from the robot](../concepts/params.md#hardware-from-the-robot)).
- **type** fields can be of any type. A number given no value is written `= 0`, a bool `= false`.
- **msg** fields have a `name` and a `type` only.

### Groups (`group`)

| Key | Registration | Meaning |
|---|---|---|
| `name` | `GROUP("g", ...)` | the group's name, required |
| `persist` | `PERSIST(ask \| never)` | whether a change is offered to be saved to its file; `ask` by default |
| `apply_immediate` | `APPLY(immediate)` | a proposed value applies at once |

A group a field names but `groups` does not list has the default options; a group `groups` lists and no field names is an error.

### View (`view`)

| Key | Meaning |
|---|---|
| `msg` | The `.msg` a tap records, a type given by `id` only. Required |
| `fn` | The function that makes that `.msg` from the type, `ns::fn`; fw declares it in the header and writes its stub in `types/<snake>.cpp`. Required |

`view` and `wire` cannot both be given.

### Constants (`constant`)

| Key | Meaning |
|---|---|
| `name` | The constant's name, in capitals. Required |
| `type` | One of `bool`, `byte`, `char`, `float32`, `float64`, `int8`…`int64`, `uint8`…`uint64`, `string` and `wstring`. Required |
| `value` | Its value, a JSON literal. Required |

## The commands

### fw spec check

Reads a spec from stdin. With `--json`, it prints:

```json
{
  "fw_spec_check": 1,
  "problems": [],
  "spec": { "fw_spec": "1.4", "kind": "algorithm", "name": "Smooth", "file": "algorithms/Smooth/Smooth.cpp", "form": "function", "...": "..." },
  "derived": {
    "actuator": false,
    "form": { "value": "function", "forced_by": null },
    "signatures": { "Smooth": "void Smooth(const sensor_msgs::msg::Imu& imu, const demo::FilterParams& params, sensor_msgs::msg::Imu& out)" },
    "handlers": [{ "kind": "data", "method": "Smooth", "triggers": ["imu"], "uses": [{ "port": "params" }], "emits": ["out"], "always": true }],
    "can_add": ["eos", "configure", "activate", "deactivate", "cleanup", "safe_stop"],
    "matrix": { "Smooth": { "imu": ["trigger"], "params": ["optional"], "out": [] } },
    "manifest": { "name": "Smooth", "kind": "algorithm", "inputs": ["..."], "handlers": ["..."], "...": "..." },
    "writes": ["algorithms/Smooth/Smooth.cpp"],
    "build": ["sensor_msgs"]
  }
}
```

| Field | Content |
|---|---|
| `problems` | The first error, if any, then each warning: `severity` (`error` or `warning`), `path` (a JSON pointer into the spec), `message` |
| `spec` | The spec as fw reads it, with what it decides (`file`, `form`, fw's own handlers). Given back to `fw spec check`, it gives the same result. `null` when there is an error |
| `derived.actuator` | Whether it is an actuator |
| `derived.form` | function or class, and why it cannot be a function |
| `derived.signatures` | Each function and member function fw writes, as the file has it |
| `derived.handlers` | Each handler registered, a function itself and `operator()` included, with the keys of a [handler](#handlers-handler). One with `always` true comes from a port, the period or the kind, and appears and goes with it |
| `derived.can_add` | The kinds of handlers that can still be added (a function becomes a class with one) |
| `derived.matrix` | For each handler and each port, the cells that may be ticked: a list of `trigger`, `uses`, `optional`, `emits`; an empty list where none may |
| `derived.manifest` | The block's entry in its package's manifest once built (shaped as `fw manifest`'s `blocks[]`), for what the spec decides: a type given as `cpp` only, a resource's `cow` and `store`, `source` and a ROS port's defaults are left out; a `{cpp}` value is given as it is. Blocks only |
| `derived.writes` | The files it writes |
| `derived.files` | Full text preview of each file it writes (`{ "<relative path>": "<content>" }`) |
| `derived.build` | The ROS packages and other fw packages its types need, which `fw scaffold` adds to `CMakeLists.txt` and `package.xml` |

The exit code is 1 with an error, 0 with warnings only. With `--stdin-files`, stdin reads `{"spec": {...}, "files": {"<path>": "<text>"}}` so unsaved headers and `.msg` files in the editor are included. Without `--json`, the warnings go to stderr, and the last line says which file it writes, or where the first error is. `fw spec check` writes no file.

### fw spec show and fw spec list

`fw spec show <file>` reads each registration of the file as a spec; `#<name>` reads that one. With `--json`:

```json
{ "fw_spec_show": 1, "file": "algorithms/Smooth/Smooth.cpp", "items": [
  { "kind": "algorithm", "name": "Smooth", "file": "algorithms/Smooth/Smooth.cpp", "line": 12, "col": 1,
    "readable": true, "why": null, "spec": { "...": "..." },
    "where": { "": { "line": 12, "col": 1 }, "/inputs/0": { "line": 13, "col": 12 } } } ] }
```

- `where` gives the line and column of each path of the spec in the file. It is not inside the spec, so the spec can go back to fw unchanged.
- A registration it cannot read has `readable` false and `spec` null, and `why` says why: a macro of the project's own, a clause inside `#if`, or something a spec has no place for (an enum with values written out, for example).
- `fw spec list` lists each registration and struct of the project: `kind`, `name`, `file`, `line`, `readable`, `why`, and for a block `built` (whether it is built).
- With `--stdin-files`, both read `{"files": {"<path>": "<text>"}}` from stdin and use that text instead of the files (what an editor has not saved).

### fw scaffold --spec

`fw scaffold --spec <file>`, or `--spec -` for stdin, writes the files of a spec and prints what the flags' `fw scaffold` prints (`wrote ...`, `added ...`), with the warnings on stderr; with `--json`, it prints `{"wrote": [...], "added": [...], "left": [...]}` instead. A spec with an error writes nothing, with exit code 1. It takes `--root <project>`; with any other flag it is a usage error.

### fw spec apply

`fw spec apply <file>[#<name>]` reads a changed spec from stdin, compares it with the registration in the file, and rewrites only what differs; the handlers' bodies are always kept, and with no difference the file is left as it is. `fw spec show` gives the spec as it is now.

- The kind, the name, a type's ID and the form (function, class) cannot be changed.
- A new name is said with `--rename <old>=<new>`; without it, the old one is removed and a new one added. A port's new name is also written in the graphs and tree files that use the block.
- In a class whose `ON(...)` and `ON_SYNC(...)` clauses declare its inputs, a spec that leaves one trigger input (or one sync group) and no handler for it is refused, because the input would be lost. `problems` gives what to put in `handlers`, as the file has it: add it and apply again.
- A spec without `handlers`, or without the handler of something that always has one (an input that triggers it, a device's read, `SAFE_STOP`), is refused when the file has one of its own there: fw would write an empty one in its place. `problems` gives the file's. To take out a handler that is there by choice, such as `ON_CONFIGURE`, give the others, or `"handlers": []` when there are none.
- `fw spec check --edit <file>[#<name>]` checks whether the changed spec can be used, and writes nothing.
- `--edits` prints the changes it would make (JSON) and writes nothing; `--json` writes the files and prints the same. With `--stdin-files`, stdin reads `{"spec": {...}, "files": {...}, "renames": [{"from": "...", "to": "..."}]}`.

| Field | Content |
|---|---|
| `level` | `auto`: all of it is done. `listed`: the registration and the signatures are rewritten, and `todo` lists the places in the bodies to change by hand. `refused`: it cannot be changed so; `problems` says why, and the exit code is 1 |
| `edits`, `creates` | Each change: the file, the lines and columns it goes from and to, the new text; and the files created |
| `renames` | The ports and fields renamed |
| `todo`, `unmodified_notes` | What is left to do by hand, and the files not updated along |
| `added` | What was added to `CMakeLists.txt` and `package.xml` |

### fw spec schema

Lists the keys each kind can have; `--json` prints the JSON Schema (draft 2020-12). The editor's pages are drawn from it, so besides its `description` each key has these notes:

| Note | Meaning |
|---|---|
| `x-fw-clause` | Its clause |
| `x-fw-kinds` | The kinds the key applies to |
| `x-fw-when` | It applies only when these hold: the values of other keys of the same object, or of a path of the spec (starting with `/`). `queue`, for example, is only for an input whose `role` is trigger or sync |
| `x-fw-why` | Why it cannot be used when one of the conditions of `x-fw-when` does not hold: the editor shows it greyed with this text, and does not show one without the note. `sync_slop` while `sync_exact` is true, for example |
| `x-fw-values` | Each value of an enum: what it is, and the kinds, conditions and reasons (as above) it is for. Of a type key, the types `fw types` does not list, such as a resource's `fw/File` |
| `x-fw-types` | By kind, the types it takes: a type ID (and the types whose `.msg` form it is: `geometry_msgs/msg/TransformStamped` also takes `fw/TransformStamped`), or `params` (a FW_PARAMS structure), `message` (a `.msg`), `wire` (a type that can cross boxes), `srv` (a `.srv`), `service` (a `.srv` or a service struct of the project's own) |
| `default` | The value when the key is not given, for an enum that has it among its values: the editor marks it as the default, and choosing it gives none. `ask` of `persist`, for example |

## Strict and incomplete

- **Strict**: a key fw does not know, a key on another kind, and a value of the wrong type are errors, at their JSON pointer, with the reason; only the first error is given.
- **Incomplete**: a spec may leave parts out. fw writes the file anyway, with a name starting with `TODO_` where the part is missing, so it does not build until that is replaced. `fw spec check` gives a warning for each `TODO_`, at the part of the spec not given:

| Where the warning is | What fw writes |
|---|---|
| `/period` | a function nothing starts: `PERIOD(TODO_period)` |
| `/inputs/N/role` | an input given no role among several: `TODO_trigger_or_latest` |
| `/resources/N/access` | a resource given no access: `TODO_read_or_write` |
| `.../type` | a port given no type: `TODO_type`; a type ID fw cannot name: `TODO_` and the ID |

  Two more warnings write no `TODO_`: a type given as `cpp` whose header fw cannot find, written as it is with no `#include`; and a `.msg` ID `fw types` does not list (a misspelled name, for example), written as its C++ name with its `#include`, which fails to build when the package has no such message. A message of the project's own in `msg/` is not one: rosidl builds it. Warnings do not stop the file from being written, and the exit code is 0; the file fails to build only at those places.
- Rules only a graph can decide (such as a latest input a lifecycle callback uses being connected to a source with a first value) are not the spec's; `fw check` has them.

## Versions

| Version | Change |
|---|---|
| 1.0 | The first |
| 1.1 | An input's `optional` |
| 1.2 | A field's type as `{id, cpp}`; a field's value as a JSON array |
| 1.3 | `service` kind (`request`, `response`); `check --stdin-files` and `derived.files` preview; `scaffold --spec --json` |
| 1.4 | Several sync groups: a sync handler's `triggers` may be some of the sync inputs, and it has `sync_exact` and `sync_slop`; a sync_timeout handler's `triggers` say which group |

A new optional key raises the minor version; renaming, changing the meaning of or removing a key raises the major version. fw reads any 1.x and refuses another major version.

## Example: WheelMotors from ekf_nav

The actuator `fw spec show algorithms/WheelMotors/WheelMotors.cpp` reads (its `spec`):

```json
{ "fw_spec": "1.2", "kind": "algorithm", "name": "WheelMotors", "file": "algorithms/WheelMotors/WheelMotors.cpp", "form": "class",
  "inputs": [
    { "name": "hw", "type": { "id": "ekf_nav::DriveGeometry" }, "role": "latest" },
    { "name": "cmd", "type": { "id": "ekf_nav/WheelSpeeds" }, "role": "trigger", "watchdog": 50000000 },
    { "name": "estop", "type": { "id": "std_msgs/msg/Bool" }, "role": "trigger" } ],
  "outputs": [{ "name": "out", "type": { "id": "ekf_nav/MotorCommand" }, "device": true }],
  "handlers": [
    { "kind": "data", "method": "on_cmd", "triggers": ["cmd"], "uses": [{ "port": "hw" }], "emits": ["out"] },
    { "kind": "emergency", "method": "on_estop", "triggers": ["estop"] },
    { "kind": "safe_stop", "method": "safe_stop" } ] }
```

`hw` is a FW_HARDWARE structure, so its ID is its C++ name; `WATCHDOG("cmd", std::chrono::milliseconds(50))` reads as 50000000 ns; `out` writes a device, so `SAFE_STOP` sends its stop value.
