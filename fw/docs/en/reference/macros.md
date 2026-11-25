[fw documentation](../README.md) › Reference

# Registration macros

```cpp
FW_REGISTER_ALGORITHM(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), PERIOD(t), OPTIONS(...));
FW_REGISTER_ALGORITHM_CLASS(Cls, INPUTS(...), RESOURCES(...), OUTPUTS(...), ON(...), ...);
FW_REGISTER_DRIVER(fn, PARAMS(T), OUTPUTS(...));
FW_REGISTER_EFFECTOR_CLASS(Cls, INPUTS(...), RESOURCES(...), ON(...), ON_EMERGENCY(...), SAFE_STOP(&Cls::fn), WATCHDOG("port", t));
FW_REGISTER_SAMPLER(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), PERIOD(t));
FW_REGISTER_SAMPLER_CLASS(Cls, INPUTS(...), RESOURCES(...), OUTPUTS(...), ON_SAMPLE(&Cls::fn, USES(...)), PERIOD(t));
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

| Clause | `ALGORITHM` | `ALGORITHM_CLASS` | `DRIVER` | `FS_PLUGIN` | `EFFECTOR_CLASS` | `SAMPLER(_CLASS)` |
|---|---|---|---|---|---|---|
| `INPUTS` | Every policy | A single handler: every policy; several: `latest` only | | | `trigger` (`operator()`), `latest` | `latest` only |
| `OUTPUTS` | ✓ | ✓ | Required | ✓ | | Required |
| `RESOURCES` | ✓ | ✓ | | | ✓ | ✓ |
| `OPTIONS` | ✓ | ✓ | | | `THREADS` only | `THREADS` only |
| `PERIOD` | ✓ | ✓ (a single handler) | | | | ✓ (its period outside a group) |
| `PARAMS` | | | ✓ | ✓ | | |
| `ON`, `ON_EOS`, lifecycle callbacks | | ✓ | | ✓ (without `USES` and `EMITS`) | `ON`, lifecycle callbacks | Lifecycle callbacks (class) |
| `ON_SYNC`, `SYNC_TIMEOUT`, `ON_PERIOD` | | ✓ | | | | |
| `CALLS` | | ✓ | | | | |
| `SERVES` | | ✓ | | ✓ | | |
| `PREFIX`, `ONE_INSTANCE`, `ON_FILE_CHANGED` | | | | ✓ | | |
| `SAFE_STOP` (required), `ON_EMERGENCY`, `WATCHDOG` | | | | | ✓ | |
| `ON_SAMPLE` | | | | | | Required (class) |
