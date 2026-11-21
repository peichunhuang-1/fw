[fw 教學](../README.md) › 概念

# 環與回饋

回饋在機器人系統中十分普遍：掃描匹配依賴目前的位姿，算出的修正量又回頭修正位姿。fw 允許圖上有環，但要求環符合幾條規則，以保證它不會無限觸發，也不會在啟動時互相等待。

`ekf_nav` 的 `est` 框中有這樣一個環：

```text
ekf ─ state ─► deskew.pose (latest)        deskew ─ scan ─► match ─ corr ─► ekf.corr (trigger)
```

```yaml
edges:
  - ekf.state   -> [deskew.pose, kfr.state, tfm.state]
  - lidar.cloud -> deskew.cloud
  - deskew.scan -> [match.scan, paint.scan]
  - match.corr  -> ekf.corr
```

這個環之所以成立，是因為 `deskew.pose` 是 `latest` 埠：位姿更新時不會觸發 `deskew`，環在這裡被切開。又因為它宣告了 `INIT(ekf_nav::EkfState{})`，第一筆點雲到達時即使 EKF 還沒有輸出也能執行，不會形成「`deskew` 等待位姿、位姿的修正等待 `deskew`」的相互等待。

載入時檢查的規則如下，違反時 `fw check` 與 `fw launch` 都會報錯並指出環上的連線：

| 規則 | 目的 |
|---|---|
| R1 環上至少要有一條接到 `latest` 埠的連線 | 防止無限觸發 |
| R2 環上的 `latest` 埠必須有 `INIT`，或讀取它的處理函式把它宣告為 `fw::Optional` | 防止啟動時互相等待 |
| R3 `sync` 埠不可位於環上 | 環上的資料永遠對不齊 |
| R5 環上的 `trigger` 連線佇列深度為 1 時提出警告 | 回饋事件可能被新的事件取代 |

這些檢查以處理函式為單位。EKF 的 `on_corr` 只更新狀態、不送出任何輸出（它沒有 `EMITS`），因此 `match.corr -> ekf.corr` 這條連線止於 `on_corr`，不會經由 EKF 延續成另一個環。這也是多個處理函式的 block 必須宣告 `USES` 與 `EMITS` 的原因之一。

回饋的資料必然是過時的：修正量是依據稍早的位姿算出的。輸出繼承觸發輸入的時間戳記，接收端可以據此判斷修正量對應的時刻，如何處理則由演算法決定。
