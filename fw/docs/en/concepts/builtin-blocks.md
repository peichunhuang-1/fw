[fw documentation](../README.md) › Concepts

# Built-in blocks

The framework provides a set of blocks that require no code. Their ports are generic, with types determined by their connections; data is not copied, and timestamps are kept unchanged.

| Name | Inputs | Outputs | Behavior |
|---|---|---|---|
| `fw/Gate` | `in` (trigger), `when` (bool, latest) | `out` | Forwards while `when` is true |
| `fw/Switch` | `in` (trigger), `when` (bool, latest) | `on_true`, `on_false` | Sends to one of the two according to `when` |
| `fw/Select` | `when` (bool, trigger), `a`, `b` (latest) | `out` | Sends the selected value when `when` arrives |
| `fw/Merge` | `a`, `b` (trigger) | `out` | Merges two streams in order of arrival; chain them for more |
| `fw/Add`, `Sub`, `Mul`, `Div` | `a` (trigger), `b` (latest) | `out` | Arithmetic |
| `fw/Eq`, `Ne`, `Lt`, `Le`, `Gt`, `Ge` | `a` (trigger), `b` (latest) | `out` (bool) | Comparison |
| `fw/And`, `Or` | `a` (trigger), `b` (latest) | `out` (bool) | Logical operations |
| `fw/Not` | `a` (trigger) | `out` (bool) | Logical negation |
| `fw/Compare` | `a` (trigger), `k` (parameter port, field `value`) | `out` (bool) | Compares with a parameter; the graph sets `op` to `lt`, `le`, `gt`, `ge`, `eq` or `ne` |

```yaml
blocks:
  gate: { algorithm: fw/Gate, init: { when: false } }
  over: { algorithm: fw/Compare, op: gt }
edges:
  - src.n -> gate.in
  - even.b -> gate.when
  - num.d -> over.a
  - config://threshold.yaml -> over.k
```

Arithmetic accepts only `fw/int32`, `fw/int64`, `fw/float32` and `fw/float64`; both inputs must have the same type, and no implicit conversion takes place. Integer division by zero produces no output and reports degraded. `init:` gives the `when` port of a built-in block its initial value.

`when` is a `latest` port and reads the newest value at that moment. If `in` and `when` derive from the same data and `when` passes through one more block, `in` is usually processed with the result of the previous data. Use `sync` when strict alignment is required.
