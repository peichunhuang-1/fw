[fw 教學](../README.md) › 參考

# 埠的宣告與參數形式

```cpp
("name", T, trigger [, QUEUE(n, drop_oldest|drop_newest)] [, MAX_WAIT(t|fw::unbounded)])
("name", T, latest  [, INIT(value)])
("name", T, sync    [, QUEUE(...)])
("name", T, inout)                               // BT algorithms
("name", T [, STREAM(n)])                        // output
("name", T [, GUARANTEED])                       // a plugin's output
("name", T, read [, NONBLOCKING])                // resource
("name", T, write)
("name", fw::File, read | read_write)
("name", Srv [, MAX_INFLIGHT(n)] [, TIMEOUT(t)]) // CALLS
("name", Srv)                                    // SERVES
```

| 埠 | 處理函式的參數 |
|---|---|
| `trigger`、`sync` | `const T&`、`Msg<T>`、`T` |
| `latest` | `const T&`、`Msg<T>`、`fw::Optional<const T&>`、`fw::Optional<Msg<T>>` |
| 輸出 | `T&`、`fw::Optional<T>&`、`Msg<T>&`、`fw::Optional<Msg<T>>&` |
| 資源，`read` | `fw::Read<T>` |
| 資源，`write` | `fw::Write<T>` |
| 資源，`read, NONBLOCKING` | `fw::Optional<fw::Read<T>>` |
| `fw::File` | `const fw::File&`（`read`）、`fw::File&`（`read_write`） |
| `inout` | `fw::InOut<T>&` |
