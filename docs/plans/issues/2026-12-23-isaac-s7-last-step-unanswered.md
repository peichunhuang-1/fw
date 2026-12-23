# 測試 `fw_isaac_mock.s7` 偶發失敗：reset 前的最後一步沒有命令

> 狀態：**已修正（2026-12-23）**。測試的假設太嚴格，不是框架漏送。

## 現象

`main` 23eff1c（0.3.0-rc.7 之前）的壓力測試，amd64、Cyclone DDS、`FW_STRESS_CPUS=8 FW_STRESS_JOBS=8 docker/stress.sh 10`：64 個測試中只有這一個失敗，10 次內失敗一次。

```text
FAIL: s7: epoch 0: one command per truth step (6001 steps; 1 without one, [12.002]; 0 with several)
ok:   s7: the stop value at the reset arrives in the first epoch, at its end (rule 9)
ok:   s7: fw's commands are the same in both epochs (6000 compared)
```

和 [2026-12-21](2026-12-21-isaac-s7-last-command-unread.md) 的訊息很像，但原因不同：這次是第一個 epoch 的最後一步，而且不是還沒讀到。

## 原因

- 停止值與命令出自同一個 publisher，reliable 依寫入順序送達。停止值已經收到，12.002 的命令卻沒有，所以框沒有送出它。
- 測試在世界時間到 12 s 時要求 reset，世界隨時接受。世界剛送出 12.002 這一步的 truth 就送出 reset 時，兩者是不同的 topic，框可能先看到 reset。
- 協定（[sim-protocol.md](../../../fw/docs/reference/sim-protocol.md) 的 reset 第 2 步）要求框處理完**已收到**的資料就停下，之後才等 `sent` 的其餘資料到齊；停下後才到的 truth 沒有人回答，新的 epoch 也不會用到它。所以 reset 前的最後一步可以沒有命令。
- 測試只對最後一個 epoch 排除最後一步。

## 重現與修正

- **確定性的重現：** 新測試 `fw_isaac_mock.s7_unseen`（`check_fw_isaac.py --reset-unseen`）：mock 世界把最後一步的 truth 延遲 0.3 s，並在框看到那一步之前送出 reset。為此 mock 的 `late` 指令現在也適用於 truth（原本 truth 直接發布，繞過延遲）。用原本的規則，它以同樣的訊息失敗：`epoch 0: one command per truth step (6002 steps; 1 without one, [12.004]; ...)`。
- **修正（測試）：** 每個 epoch 的最後一步都可以沒有命令，其他每一步仍須剛好一個。
- **停止值的檢查變嚴：** 原本靠「同一個時間戳有兩個命令」猜哪個是停止值，最後一步沒有命令時就分不出來。`GoAhead`（測試用的 block）的停止值現在帶 `frame_id: stop`，測試要求第一個 epoch 剛好有一個停止值、值為 0、排在所有命令之後。
