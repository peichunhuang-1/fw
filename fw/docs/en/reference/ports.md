[fw documentation](../README.md) › Reference

# Port declarations and parameter forms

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

| Port | Handler parameter |
|---|---|
| `trigger`, `sync` | `const T&`, `Msg<T>`, `T` |
| `latest` | `const T&`, `Msg<T>`, `fw::Optional<const T&>`, `fw::Optional<Msg<T>>` |
| Output | `T&`, `fw::Optional<T>&`, `Msg<T>&`, `fw::Optional<Msg<T>>&` |
| Resource, `read` | `fw::Read<T>` |
| Resource, `write` | `fw::Write<T>` |
| Resource, `read, NONBLOCKING` | `fw::Optional<fw::Read<T>>` |
| `fw::File` | `const fw::File&` (`read`), `fw::File&` (`read_write`) |
| `inout` | `fw::InOut<T>&` |
