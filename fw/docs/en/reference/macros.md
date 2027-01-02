[fw documentation](../README.md) › Reference

# Registration macros

```cpp
FW_REGISTER_ALGORITHM(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), PERIOD(t), OPTIONS(...));
FW_REGISTER_ALGORITHM_CLASS(Cls, INPUTS(...), RESOURCES(...), OUTPUTS(...), ON(...), ...);
FW_REGISTER_DRIVER(fn, PARAMS(T), OUTPUTS(...));
FW_REGISTER_ALGORITHM_CLASS(Cls, ..., ON(...), ON_EMERGENCY(...), SAFE_STOP(&Cls::fn, EMITS(...)), WATCHDOG("port", t));  // an actuator
FW_REGISTER_DEVICE(Cls, INPUTS(...), OUTPUTS(...), ON_READ(&Cls::fn, USES(...)), ON(...), ON_CONFIGURE(...), PERIOD(t));
FW_REGISTER_MCAP_DRIVER(name, OUTPUTS(...));
FW_REGISTER_FS_PLUGIN(Cls, PREFIX("x"), OUTPUTS(...), ON_CONFIGURE(&Cls::fn), ...);
FW_REGISTER_ROS_INPUT(name, OUTPUTS(...));
FW_REGISTER_ROS_OUTPUT(name, INPUTS((..., trigger)));
FW_REGISTER_TF_OUTPUT(name, INPUTS((..., trigger)));
FW_REGISTER_ROS_SERVICE_IN(name, Srv, &on_error);
FW_REGISTER_ROS_SERVICE_OUT(name, Srv);
FW_REGISTER_BT_ACTION(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), OPTIONS(THREADS(n)));
FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_TICK(&Cls::fn, USES(...), EMITS(...)));
FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START(...), ON_RUNNING(...), ON_HALTED(...));
FW_REGISTER_BT_CONDITION(fn, INPUTS(...), RESOURCES((..., read)));
FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(...));
FW_REGISTER_TYPE(T, "pkg/Name" [, RosMsg | VIEW(RosMsg, &fn)])
FW_REGISTER_FILE_VALIDATOR("name", &fn)
FW_PARAMS(T, GROUP("g", PERSIST(ask|never) [, APPLY(immediate)], FIELD(...)), FIELD(m, DEFAULT(v), RANGE(a, b), DESC("..."), KEY("k")))
FW_COW_TYPE(T, member, member, ...);
FW_TILE_TYPE(T, member, member, ...);   // in T's namespace
FW_TILE_UNCHECKED(T);                   // in T's namespace
FW_ENUM(T, "pkg/Name", NAME, NAME, ...)
```

The clauses each macro accepts:

| Clause | `ALGORITHM` | `ALGORITHM_CLASS` | `DRIVER` | `FS_PLUGIN` | `DEVICE` |
|---|---|---|---|---|---|
| `INPUTS` | Every policy | A single handler: every policy; several: `latest` only | | | `latest` only (its parameters) |
| `OUTPUTS` | ✓ | ✓ | Required | ✓ | What it reads (with `ON_READ`) |
| `RESOURCES` | ✓ | ✓ | | | |
| `OPTIONS` | ✓ | ✓ | | | |
| `PERIOD` | ✓ | ✓ (a single handler) | | | ✓ (how often it reads outside a group) |
| `PARAMS` | | | ✓ | ✓ | |
| `ON`, `ON_EOS`, lifecycle callbacks | | ✓ | | ✓ (without `USES` and `EMITS`) | `ON` (the channels it writes, without `EMITS`), lifecycle callbacks |
| `ON_SYNC`, `SYNC_TIMEOUT` | | ✓ ([several groups](../concepts/algorithm-class.md#several-sync-groups) too) | | | |
| `ON_PERIOD` | | ✓ | | | |
| `CALLS` | | ✓ | | | |
| `SERVES` | | ✓ | | ✓ | |
| `PREFIX`, `ONE_INSTANCE`, `ON_FILE_CHANGED` | | | | ✓ | |
| `SAFE_STOP`, `ON_EMERGENCY`, `WATCHDOG` | | ✓ (an actuator; the last two need `SAFE_STOP`, and with `SAFE_STOP` there is no `ON_EOS`) | | | |
| `ON_READ` | | | | | Required with `OUTPUTS` |
