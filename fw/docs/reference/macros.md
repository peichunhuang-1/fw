[fw 教學](../README.md) › 參考

# 註冊巨集

```cpp
FW_REGISTER_ALGORITHM(fn, INPUTS(...), RESOURCES(...), OUTPUTS(...), PERIOD(t), OPTIONS(...));
FW_REGISTER_ALGORITHM_CLASS(Cls, INPUTS(...), RESOURCES(...), OUTPUTS(...), ON(...), ...);
FW_REGISTER_DRIVER(fn, PARAMS(T), OUTPUTS(...));
FW_REGISTER_ALGORITHM_CLASS(Cls, ..., ON(...), ON_EMERGENCY(...), SAFE_STOP(&Cls::fn, EMITS(...)), WATCHDOG("port", t));  // 致動者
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

各巨集接受的子句：

| 子句 | `ALGORITHM` | `ALGORITHM_CLASS` | `DRIVER` | `FS_PLUGIN` | `DEVICE` |
|---|---|---|---|---|---|
| `INPUTS` | 所有策略 | 單一處理函式：所有策略；多個：僅 `latest` | | | 僅 `latest`（參數） |
| `OUTPUTS` | ✓ | ✓ | 必填 | ✓ | 它讀的東西（與 `ON_READ` 一起） |
| `RESOURCES` | ✓ | ✓ | | | |
| `OPTIONS` | ✓ | ✓ | | | |
| `PERIOD` | ✓ | ✓（單一處理函式） | | | ✓（group 外讀取的預設週期） |
| `PARAMS` | | | ✓ | ✓ | |
| `ON`、`ON_EOS`、生命週期回呼 | | ✓ | | ✓（不接受 `USES`、`EMITS`） | `ON`（它寫的通道，不接受 `EMITS`）、生命週期回呼 |
| `ON_SYNC`、`SYNC_TIMEOUT` | | ✓（可以有[幾組](../concepts/algorithm-class.md#幾組-sync)） | | | |
| `ON_PERIOD` | | ✓ | | | |
| `CALLS` | | ✓ | | | |
| `SERVES` | | ✓ | | ✓ | |
| `PREFIX`、`ONE_INSTANCE`、`ON_FILE_CHANGED` | | | | ✓ | |
| `SAFE_STOP`、`ON_EMERGENCY`、`WATCHDOG` | | ✓（致動者；後兩者需要 `SAFE_STOP`，有 `SAFE_STOP` 時不能有 `ON_EOS`） | | | |
| `ON_READ` | | | | | 有 `OUTPUTS` 時必填 |
