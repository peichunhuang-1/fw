# 測試 `fw_sim` 偶發失敗：mock 世界在宣告 start 之後才寫 log

> 狀態：**已修正（2026-12-21）**。這是測試用世界的 race，不是框架的。`tools/fw_sim_mock.py` 的 `start_epoch()` 先送出 `op start`，之後才寫 `start` 到 log。框收到 `op start` 會立刻重新開始，並寫下「started again (epoch 1)」；測試看到這行就讀世界的 log，沒有等待。世界在 send 和 print 之間被延後時，測試就讀不到 `start`。修正：先寫 log，再宣告。

## 現象

把預設 RMW 改為 Cyclone DDS 之後（分支 `feat/default-cyclonedds`），本機的壓力測試 `docker/stress.sh 10` 在 2 核下跑：`fw_sim` 前 7 次通過，第 8 次失敗，整輪 497 次通過、只有這一次失敗：

```text
Test #170: fw_sim ...........................***Failed   32.27 sec
FAIL: the world started
1 failure(s)
```

這項檢查是 `check_fw_sim.py` 的 `check("start" in open(world_log).read(), "the world started")`，在「box 重新開始」那項檢查之後立刻執行。

## 原因

`start_epoch()` 的順序原本是：

1. `self.send(self.control_pub, op="start", epoch=self.epoch)`；
2. `self.log("start")`。

第 1 步之後，框可能比世界自己的 print 更早動作，因為框在另一個行程裡，只要 DDS 送達就會反應。兩核的壓力下，世界在兩步之間被排程延後，測試就先看到框的「started again」，再讀到還沒有 `start` 的世界 log。

這個 race 與 RMW 無關，在 Fast DDS 下同樣存在；Cyclone DDS 的傳遞比較快，讓這個空檔更容易被撞到。

## 重現與修正

- **確定性的重現：** 在第 1、2 步之間插入 `time.sleep(0.3)`，模擬世界在負載下被延後。`fw_sim` 以 `FAIL: the world started` 失敗。
- **修正：** 先 `self.log("start")`，再送出 `op start`。log 記的是世界已經開始了，所以寫在宣告之前才符合因果順序。
- **驗證：**
  - 修正後保留同樣的 0.3 s 延遲（這次放在送出之後），`fw_sim` 通過。驗證完已移除延遲。
  - `fw_sim` 與 `fw_sim_lockstep` 一起重跑：都通過。
  - `docker/stress.sh 30 -R '^fw_sim$'`（2 核，Cyclone DDS）：30 次全部通過。

只有 `check_fw_sim.py` 讀世界 log 裡的 `start`，所以這個順序調整沒有影響到別的測試。
