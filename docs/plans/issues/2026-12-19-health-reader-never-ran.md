# 測試 `container` 偶發失敗：讀健康狀態的執行緒還沒開始跑，測試就結束了

> 狀態：**已修正（2026-12-19）**。測試的 race，不是框架的。`health_written_while_read` 開一條執行緒不停讀 `stats()`，同時寫健康狀態，最後檢查讀到的等級和訊息都一致、而且至少讀過一次。機器忙時，新的執行緒可能很久都沒被排到 CPU 上：寫入都做完、`stop` 也設好了，它才第一次執行，一次都沒讀（`reads == 0`），檢查就失敗。讀到的資料沒有不一致。改為等讀取執行緒讀到第一次，才開始寫入。

## 現象

**本機的壓測**（2026-12-19，`--cpuset-cpus` 兩顆，`ctest -j2 --repeat until-fail:30`，見 CONTRIBUTING.md「Before a pull request」）：`container` 第 22 次執行失敗：

```text
  /cache/w/tests/test_container.cpp:942: CHECK(consistent && reads > 0) failed
[FAIL] health_written_while_read
```

同一批壓測的另外兩輪（一次跑一項、同時跑兩項，各 10 次）都通過。CI 上還沒看過。

## 原因

- 這個檢查把兩件事合在一起：讀到的等級和訊息一致（`consistent`），以及讀取執行緒至少讀過一次（`reads > 0`）。失敗訊息分不出是哪一個，所以先做了印出兩者的診斷版（見下），結果是 `consistent=1 reads=0`。
- 讀取執行緒的迴圈是 `while (!stop) { stats(); ...; ++reads; }`。測試建立它之後，立刻送 2000 則訊息、等處理完、再送一則、等處理完，然後設 `stop`。這段時間只有幾毫秒。機器忙時（4 個 worker、送訊息的主執行緒、旁邊另一項測試，都在兩顆 CPU 上），新建立的執行緒可能整段時間都沒被排到；它第一次檢查 `stop` 時已經是 true，一次都沒讀。
- 框架不用改：健康狀態的寫入者在 `health_write_mu` 下發布新的快照，讀者先把 `health_readers` 加一再讀指標；寫入者發布後看到沒有讀者，才釋放舊快照。讀者拿到的快照不會被釋放，也不會被改。診斷的 240 次中，沒有一次讀到不一致。

## 重現

- 環境：Linux amd64，替代 image（同 [2026-12-19-group-read-lost-to-a-write.md](2026-12-19-group-read-lost-to-a-write.md)），`--cpuset-cpus` 兩顆，同時這兩顆上還有另一個 `ctest -j2` 的壓測在跑。
- 單跑這個案例（`FW_TEST_ONLY=health_written_while_read`）300 次，都通過：這個案例單獨跑時很短，行程裡的執行緒也少。
- 整支 `test_container`，兩個迴圈同時跑，各 120 次，在測試的副本加上診斷（沒有進版本庫）：失敗時印出 `consistent` 和 `reads`。240 次中失敗 45 次，每一次都是 `consistent=1 reads=0`。

## 修正

- `fw/tests/test_container.cpp`：讀取執行緒讀到第一次之後，才開始寫入；檢查只留 `consistent`（`reads > 0` 已經由等待保證）。

## 驗證

- 修正後，同樣的條件（整支 `test_container`，兩個迴圈各 120 次）：240 次全部通過（修正前 45 次失敗）。
