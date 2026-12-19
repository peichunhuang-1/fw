# 測試 `fw_sim` 偶發失敗：reset 時 SAFE_STOP 的 0 比 ready 晚被測試取出

> 狀態：**已修正（2026-12-19）**。測試的 race，不是框架的。框在世界 reset 時先送出 SAFE_STOP 的 0（`/r1/wheels/cmd`），接著送 ready（`/fw_sim/status`），兩者在不同 topic。測試一看到 ready 就檢查有沒有收到 0，沒有等待；但測試的 node 每次 wait 對每個 topic 只取一則，`/r1/wheels/cmd` 還排著前一項送出的 1.5，0 排在它們後面，ready 先被取出時就判為失敗。改為等 0 到達（最多 5 s），與結尾的 `SAFE_STOP reaches the world` 相同。

## 現象

**fw 的 CI**（2026-12-19，PR #16 合併後 `main` 的 push，`ef70334`）：run 50453780228 的 `C++ build and tests (arm64)`，job 155677863709（<https://github.com/peichunhuang-1/fw/actions/runs/50453780228/job/155677863709>）。193 項中只有 `fw_sim` 失敗：

```text
170/193 Test #170: fw_sim ..............................................***Failed   39.02 sec
FAIL: SAFE_STOP at the reset: [[1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5], [1.5, 1.5, 1.5, 1.5]]
1 failure(s)
```

送出 reset 之後、看到框的 ready 之前，測試取出 8 則命令，都是 reset 前的 1.5，沒有 0。同一次 run 的其他工作（amd64 的 C++、`.deb`、範例專案、editor 與 viewer）都通過。這是 PR #17（[2026-12-19-group-read-lost-to-a-write.md](2026-12-19-group-read-lost-to-a-write.md)）合併後的第一個 `main` run；在這之前看過的 C++ job 中，這一項沒有失敗過。

## 原因

- `fw_container` 收到世界的 reset：`node->deactivate()`（SAFE_STOP：`act` 送出 0，經 `wheels` 的 bridge 發布到 `/r1/wheels/cmd`），返回後 `world->ready(epoch)` 把 ready 發布到 `/fw_sim/status`。同一條執行緒先後發布，但在兩個 topic 上，接收端不保證先後。
- 前一項（`the world's joints follow it`）一直送 1.5，直到世界的關節跟上；框每收到一則就轉送到 `/r1/wheels/cmd`，所以測試對 `/r1/wheels/cmd` 的訂閱（depth 50）會積著幾則還沒取出的 1.5。
- `spin_until` 每次 `rclpy.spin_once` 只執行一個 callback，executor 每次 wait 對每個有資料的訂閱各取一則。ready 到達時，0 還排在 1.5 後面；ready 先被取出，條件成立，迴圈結束，接著的檢查沒有等待，看不到 0。
- 框都有送出 0，只是測試還沒取出（見下）。realtime 的協定也不要求世界先收到停止值：只有 lockstep 的 ready 帶著 `cmds` 的數量，讓世界等到收齊。

## 重現

- 環境：Linux amd64，替代 image（同 [2026-12-19-group-read-lost-to-a-write.md](2026-12-19-group-read-lost-to-a-write.md)），`--cpuset-cpus` 兩顆。在測試的副本加上診斷（沒有進版本庫）：看到 ready 時是否已有 0、之後再等最多 5 s 是否收到、0 是第幾則。
  - `main` 的程式（含 group 讀取的修正）：20 次中 5 次失敗。
  - `c448605` 的程式（沒有該修正）：20 次中 6 次失敗。兩者相近，與該修正無關。
  - 11 次失敗中，0 都已經在佇列裡：在 ready 之後 0.000–0.011 s 取出，排在 6–11 則 1.5 之後，是最後一則。40 次中沒有其他檢查失敗。
- CI 上少見、本機常見，差在時序（積著的 1.5 有幾則、0 與 ready 相隔多久）。

## 修正

- `fw/tests/check_fw_sim.py`：reset 之後等 0 到達（`spin_until`，最多 5 s），與結尾的 `SAFE_STOP reaches the world` 相同。

## 驗證

- 修正後的測試，同樣的環境：`main` 的程式 20 次、`c448605` 的程式 20 次，全部通過（修正前同樣的 40 次失敗 11 次）。
