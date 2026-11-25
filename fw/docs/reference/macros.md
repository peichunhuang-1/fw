[fw 教學](../README.md) › 參考

# 註冊巨集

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

各巨集接受的子句：

| 子句 | `ALGORITHM` | `ALGORITHM_CLASS` | `DRIVER` | `FS_PLUGIN` | `EFFECTOR_CLASS` | `SAMPLER(_CLASS)` |
|---|---|---|---|---|---|---|
| `INPUTS` | 所有策略 | 單一處理函式：所有策略；多個：僅 `latest` | | | `trigger`（`operator()`）、`latest` | 僅 `latest` |
| `OUTPUTS` | ✓ | ✓ | 必填 | ✓ | | 必填 |
| `RESOURCES` | ✓ | ✓ | | | ✓ | ✓ |
| `OPTIONS` | ✓ | ✓ | | | 僅 `THREADS` | 僅 `THREADS` |
| `PERIOD` | ✓ | ✓（單一處理函式） | | | | ✓（group 外的預設週期） |
| `PARAMS` | | | ✓ | ✓ | | |
| `ON`、`ON_EOS`、生命週期回呼 | | ✓ | | ✓（不接受 `USES`、`EMITS`） | `ON`、生命週期回呼 | 生命週期回呼（class） |
| `ON_SYNC`、`SYNC_TIMEOUT`、`ON_PERIOD` | | ✓ | | | | |
| `CALLS` | | ✓ | | | | |
| `SERVES` | | ✓ | | ✓ | | |
| `PREFIX`、`ONE_INSTANCE`、`ON_FILE_CHANGED` | | | | ✓ | | |
| `SAFE_STOP`（必填）、`ON_EMERGENCY`、`WATCHDOG` | | | | | ✓ | |
| `ON_SAMPLE` | | | | | | class 必填 |
