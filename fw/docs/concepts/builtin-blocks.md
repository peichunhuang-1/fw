[fw 教學](../README.md) › 概念

# 內建 block

框架提供一組不需撰寫程式的 block。它們的埠是泛型的，型別由接線決定；資料不被複製，時間戳記原樣保留。

| 名稱 | 輸入 | 輸出 | 行為 |
|---|---|---|---|
| `fw/Gate` | `in`（trigger）、`when`（bool，latest） | `out` | `when` 為真時轉送 |
| `fw/Switch` | `in`（trigger）、`when`（bool，latest） | `on_true`、`on_false` | 依 `when` 擇一送出 |
| `fw/Select` | `when`（bool，trigger）、`a`、`b`（latest） | `out` | `when` 到達時送出被選中的值 |
| `fw/Merge` | `a`、`b`（trigger） | `out` | 依到達順序合併兩路；更多路時串接 |
| `fw/Add`、`Sub`、`Mul`、`Div` | `a`（trigger）、`b`（latest） | `out` | 四則運算 |
| `fw/Eq`、`Ne`、`Lt`、`Le`、`Gt`、`Ge` | `a`（trigger）、`b`（latest） | `out`（bool） | 比較 |
| `fw/And`、`Or` | `a`（trigger）、`b`（latest） | `out`（bool） | 邏輯運算 |
| `fw/Not` | `a`（trigger） | `out`（bool） | 邏輯反相 |
| `fw/Compare` | `a`（trigger）、`k`（參數埠，欄位 `value`） | `out`（bool） | 與參數比較；圖上以 `op` 指定 `lt`、`le`、`gt`、`ge`、`eq`、`ne` |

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

數值運算只接受 `fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`，兩個輸入的型別必須相同，不做隱含的轉換。整數除以零時不輸出，並回報 degraded。`init:` 為內建 block 的 `when` 埠提供初值。

`when` 是 `latest` 埠，讀到的是當下最新的值。若 `in` 與 `when` 源自同一筆資料，而 `when` 多經過了一個 block，`in` 被處理時讀到的通常是上一筆的結果。需要嚴格對齊時應使用 `sync`。
