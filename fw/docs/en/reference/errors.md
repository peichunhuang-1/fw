[fw documentation](../README.md) › Reference

# Error messages

**At compile time.** The compiler's output is usually long; the cause is on the line beginning with `fw:`.

| Message (after `fw:`) | Cause and remedy |
|---|---|
| `this parameter is bound to an input port but is an output form` | Wrong parameter order. The order is inputs, resources, outputs |
| `parameter type differs from the type of the input port` | The parameter's type differs from the port's |
| `the handler's parameter count does not match its ports` | Wrong number of parameters; with several handlers, check for names missing from `USES` or `EMITS` |
| `this parameter is bound to an output port; it must be T&, ...` | An output parameter lacks `&` |
| `a block with two or more independent trigger sources ...` | The function form has two trigger sources; use a class |
| `block has no trigger source ...` | No `trigger`, `sync` or `PERIOD` |
| `invalid trigger policy; ...` | A misspelled policy, or a comma in a type name (alias it with `using` first) |
| `unknown clause` / `unknown port option` / `unknown handler option` / `unknown block option` | A misspelled name |
| `a latest port in INPUTS is not used by any handler` | Add `USES`, or remove the port |
| `an output is not emitted by any handler` | Add `EMITS`, or remove the output |
| `USES names a port that does not exist in this block` | A misspelled name in `USES` |
| `with two or more data handlers, INPUTS holds only latest ports` | Move the `trigger` ports into `ON` |
| `with two or more ON_SYNC, a SYNC_TIMEOUT comes right after the ON_SYNC whose ports it is for` | With [several sync groups](../concepts/algorithm-class.md#several-sync-groups), move the `SYNC_TIMEOUT` after the `ON_SYNC` it waits for |
| `INIT applies to latest ports` | `INIT` on a port that is not `latest` |
| `FW_REENTRANT is only allowed on blocks with a single data handler` | A block with several handlers cannot be reentrant |
| `type has no stable type ID` | `FW_REGISTER_TYPE` is missing |
| `a resource parameter is fw::Read<T> (read), fw::Write<T> (write) ...` | A resource parameter's form does not match its declaration, or it is written as a reference |
| `NONBLOCKING applies to read resources` | A writer cannot use `NONBLOCKING` |
| `a fw::File resource is read or read_write` / `read_write is for fw::File` | The access does not match the kind of resource |
| `a resource type is default constructible` | The resource type lacks a default constructor |
| `a FW_PARAMS field is a number, bool, std::string, ...` | The type of a parameter field is not supported |
| `a driver is a function void run(fw::DriverContext& ctx)` | Wrong driver signature |
| `PARAMS is the drivers' parameter port; ...` | An algorithm's parameters are a `latest` input port |
| `FW_COW_TYPE members may only be ...` / `must list every member ...` | A member of a COW type does not qualify, or members are missing or out of order |
| `a tile must have value semantics` / ``FW_TILE_TYPE: member `x` is not a tile type`` / `FW_TILE_TYPE must list every member ...` | A tile type contains a pointer to mutable data, is not declared, or misses members ([Tile types](../concepts/tiled-map.md#tile-types)) |
| `a plugin's write port declares its QUEUE` | A plugin's write port lacks `QUEUE` |
| `the inputs of a BT algorithm are latest or inout` | A BT algorithm's input is declared `trigger` or `sync` |
| `ON, ON_SYNC, ... are not for tree leaves` | A BT algorithm uses clauses of ordinary blocks |
| `a BT algorithm's function returns fw::bt::Status` | Wrong return type |
| `ON_HALTED returns void` / `ON_HALTED is called whether its inputs have values or not` | Wrong return type or input form of `ON_HALTED` |
| `declares ON_START, ON_RUNNING and ON_HALTED, all three` | One of the three is missing, or `ON_TICK` is declared as well |
| `a BT condition has no outputs` | Register it as an Action when it needs outputs |
| `FW_ENUM takes an enum class` | A plain `enum` is not accepted |

Messages without `fw:`:

| Message | Cause |
|---|---|
| `explicit specialization of non-template '...::fw::TypeName'` | `FW_PARAMS` or `FW_REGISTER_TYPE` is written inside a namespace |
| `no match for 'operator='`, mentioning `std::function` and `add_field` | The `x` of `FIELD(x)` is not a member of the struct |
| `fw manifest: cannot load ...: undefined symbol: ...` | Declared but not defined, or a library missing from `fw_add_blocks(LIBRARIES ...)` |
| `fw manifest: ...: duplicate block name: 'x'` | Two blocks use the same registered name |

**From `fw check` and at startup**

| Message | Cause |
|---|---|
| `block type 'x' is in no package's manifest (searched: ...)` | A wrong name, not built yet, or `source install/setup.bash` not run |
| `block 'a': 'x' is a driver; write 'driver: x'` | The kind key does not match the registration |
| `block 'a' has no output 'm'` | A wrong port name |
| `type fw/int32 does not match input type ...` | The two ends of a connection have different types |
| `input 'c.in' has more than one upstream connection` | An input port has two connections |
| `link applies to connections between boxes` | `link` is written on a connection within a box, a call connection or a URI |
| `... through one subscription, so they travel alike; write the same link on both` | Several inputs of one box connected to the same output share one subscription, so their `link` must be the same (or absent on all) |
| `the boxes run with different profiles (fw_container --profile)` | The boxes of one run use different profiles; the receiving block is in error |
| `no room for ... bytes of shared memory` | `/dev/shm` is too small. At configure the box does not start; while it runs, the message is lost, or a receiver that lags loses its oldest ones. Give the container `--ipc=host` (the development container of `fw new` has it) or `--shm-size`, or write that connection as `link: ros` |
| `unknown key 'x' in block 'y' (did you mean 'z'?)` | A misspelled key |
| `no filesystem plugin for x://` | A wrong prefix, a plugin not compiled in, or a quoted URI |
| `carries the in-process type ... which cannot cross boxes` | An in-process type crosses boxes |
| `R1: cycle without a latest connection` | Every connection on a cycle is `trigger` |
| `R2: latest input ... is on a cycle` | A `latest` port on a cycle has no initial value |
| `parameter port 'x.params' is not connected, and T has fields without DEFAULT` | Connect a `config://`, or give the fields a `DEFAULT` |
| `config/x.yaml:2:1: unknown key ...` / `missing 'k'` / `is outside RANGE(a, b)` / `expected int32, got the string ...` | The parameter file does not match the struct |
| `resource port 'w.log' (...) is not connected to a resource of box '...'` | A resource port is not connected, or the resource is declared in another box |
| `resource 'x' is policy: versioned, but its type ... is not a COW type` | The type lacks `FW_COW_TYPE` |
| `'a' and 'b' both use resource 'db' read_write; a file has one writer` | A file can have only one writer |
| `'x' is a BT algorithm; it goes in a tree file ...` | A BT algorithm is placed in a graph |
| `input 'p' is trigger, so it needs a queue` | A `trigger` or `wake` input of a tree file has no `queue` |
| `the tree has no tick source` | All of the tree's inputs are `latest` |
| `... is a const T& input with no INIT, and the tree neither connects it nor gives a value` | A required input of a leaf has neither a connection nor a constant |
| `key 'k' is A (...), but ... is B; a key has one type` | Ports of different types are connected to the same key |
| `tap: ... carries the in-process type ... (no .msg form)` | The type cannot be tapped; declare a `VIEW`, or output a message type instead |

Warnings that do not prevent startup but usually indicate a mistake:

| Message | Meaning |
|---|---|
| `input 'a.in' is not connected; its handler is never triggered by it` | An input port is not connected |
| `ROS output 'r.x' is not connected; nothing is published` | A port of a ROS output is not connected |
| `resource 'x' (box 'y') is used by no block` | A resource has no users |
| `R5: trigger input 'b.a' is on a cycle with queue depth 1; feedback events may be dropped` | A queue on a cycle is too shallow |
| `input 'o.n' has queue depth 1 but its upstream declares STREAM(100)` | The downstream queue is smaller than the depth the upstream declares |
| `'x' (...): ON_EOS is never called: ...` | The wait chain in the message leads to a source that never ends ([Lifecycle callbacks and end of data](../concepts/algorithm-class.md#lifecycle-callbacks-and-end-of-data)) |
