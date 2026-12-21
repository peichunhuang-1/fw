# 測試 `fw_isaac_mock.s7` 偶發失敗：最後一個 epoch 有一步的命令還沒讀到；停止值的時間戳早一步

> 狀態：**已修正（2026-12-21）**。這是測試本身的 race，不是框架的。`check_fw_isaac.py` 在世界時間到 12 s 時立刻停止讀取訊息，再檢查「每一步的 truth 都有一個命令」。lockstep 下，第 k 步的命令在第 k+1 步的 truth 之前就送出了，但測試一次只處理一則訊息、兩個 topic 輪流取，命令可能還排在佇列裡。修正：s7 停止讀取前，先讀到最後一個 epoch 除了最後一步以外，每一步的命令都到了為止。
>
> 修正後壓測 40 次又失敗一次，是第二個原因（下面「第二個原因」）：reset 的停止值以框的時鐘蓋時間戳，lockstep 下可能比它前一個命令早一步，測試把這一步的倒退當成新的 epoch。修正：只在時間戳倒退超過 1 s 時才算新的 epoch，停止值可以是最後一步或前一步的時間戳。框架這一側（停止值的時間戳讓輸出時間倒退一步）也已修正，見最後一節。

## 現象

s1–s7 對 mock 世界加進 ctest（`fw_isaac_mock.<stage>`，分支 `test/isaac-stages-in-ctest`）之後，本機壓力測試 `docker/stress.sh 20 -R '^fw_isaac_mock'`（2 核，Cyclone DDS）：`fw_isaac_mock.s7` 前 11 次通過，第 12 次失敗，其他 5 個階段 20 次都通過：

```text
FAIL: s7: epoch 1: one command per truth step (6001 steps; 1 without one, [12.0]; 0 with several)
ok:   s7: fw's commands are the same in both epochs (5999 compared)
```

其他檢查都通過：rover 的位置、兩個 epoch 的 truth 逐步相同、每個命令都是 GoAhead 對那一步 truth 的答案。

## 原因

- lockstep 時，世界等框回報第 k 步 done，才發布第 k+1 步的 truth。框在 done 之前就送出第 k 步的命令，所以看得到第 k+1 步的 truth 時，第 k 步的命令一定已經送出。
- 測試的主迴圈用 `rclpy.spin_once`，一次處理一則訊息，truth 與命令兩個 subscription 輪流取。第 k+1 步的 truth 可能先被處理，第 k 步的命令還在佇列裡。
- 主迴圈一看到最後一個 epoch 到了 12 s 就停止讀取。`lockstep_pairs` 只排除最後一步（框在那之後被停掉），所以倒數第二步的命令還在佇列裡時，這一步就被算成沒有命令。
- 壓力下，測試行程被延後，佇列裡積了較多訊息，比較容易撞到。對真的 Isaac 世界也一樣會發生，只是 Isaac 步進較慢，佇列比較不會積。

`check_fw_sim.py` 的 reset 檢查遇過同一種情況（「this node takes one message of each topic in turn」，fw CI arm64，2026-12-19），那裡的修法也是繼續讀到等的那一則到了為止。

## 重現與修正

- **確定性的重現：** 暫時讓測試的命令 callback 把每一則命令多扣留 3 次 `spin_once` 才放進清單，模擬它排在 truth 後面。`fw_isaac_mock.s7` 以同樣的訊息失敗。
- **修正：** 主迴圈結束後，s7 繼續 `spin_once`，直到最後一個 epoch 除了最後一步以外每一步都有命令，最多 5 s。lockstep 保證這些命令已經送出，只是還沒讀到。
- **驗證：**
  - 保留同樣的扣留時，修正後通過。驗證完已移除扣留。
  - 壓測又找到第二個原因，見下一節；兩個都修正後的壓測結果記在那一節。

## 第二個原因：停止值的時間戳早一步

### 現象

上面的修正之後，`docker/stress.sh 40 -R '^fw_isaac_mock\.s7$'` 第 40 次之前又失敗一次，原因不同；為了看清楚，失敗時測試多印出命令被切成幾段、每個切點前後的命令。`stress.sh 80` 第 14 次抓到：

```text
s7: 3 parts of the commands for 2 epochs: ['6001 (0.002..12.002)', '1 (12.000..12.000)', '6000 (0.002..12.000)'];
  about each cut: [['11.998: [0.0, 0.0]', '12.000: [0.0, 0.0]', '12.002: [0.0, 0.0]', '12.000: [0.0, 0.0]', '0.002: [5.0, 5.0]', ...
FAIL: s7: the stop value at the reset arrives in the first epoch, at its last step (rule 9)
FAIL: s7: epoch 1: one command per truth step (6001 steps; 5999 without one, [0.002, 0.004, 0.006]; 0 with several)
```

收到的順序是第 12.002 步的命令、時間戳 12.000 的停止值，然後才是 epoch 1。不是亂序：停止值與命令出自同一個 publisher（reset 只 deactivate 再 activate，`open_remote` 在 configure），reliable 時 DDS 依寫入順序送達。

### 原因

- 一般命令的時間戳是它回答的 truth 的時間（資料驅動）。
- 停止值由 `SAFE_STOP(deactivate)` 送出，`safe_stop_now` 以 `clock->now()` 蓋時間戳，也就是框的 ROS 時鐘。
- mock 世界每一步先發 truth、再發 `/clock`（Isaac 世界同樣是兩個 topic）。lockstep 下框處理第 12.002 步的 truth 時，`/clock` 可能還是 12.000。
- 測試以「時間戳一倒退就是新的 epoch」切開命令，並要求停止值的時間戳等於第一個 epoch 的最後一步。協定沒有這樣規定（[sim-protocol.md](../../../fw/docs/reference/sim-protocol.md) 的 reset 第 2、3 步：世界以 ready 的 `cmds` 計數等停止值，不看時間戳），世界端照常在對的 epoch 套用停止值。

### 重現與修正

- **確定性的重現：** 暫時讓測試把收到的停止值時間戳減一步（2 ms），如同框的時鐘落後。修正前的測試以同樣的三項失敗。
- **修正（測試）：** `epoch_parts` 只在時間戳倒退超過 1 s 時開始新的 epoch（s7 的 epoch 各 12 s）；停止值可以帶第一個 epoch 最後一步或前一步的時間戳。主迴圈之後的「讀到命令都到了」也用同一個切法。
- **驗證：** 同樣的注入下修正後通過。修正兩個原因後，`docker/stress.sh 40 -R '^fw_isaac_mock'`（6 個階段，2 核，Cyclone DDS）40 次全部通過，29 分鐘。

### 框架這一側（已修正，2026-12-21）

停止值比同一個埠的前一個命令早一步，這個輸出的時間就倒退了一步。世界不受影響（它以計數等），但錄下來的 `.mcap` 與 viewer 會看到一個倒退的時間戳。

- **修正：** 停止值的時間戳是當下的 ROS 時間，但不早於這個致動者自 activate 以來處理過的最後一筆命令（`ActuatorRt::last_ns`，三個 `SAFE_STOP` 的路徑：排程的、`safe_stop_now`、EOS）。activate 時歸零：世界 reset 後時間從頭開始，上個 epoch 的命令不算。
- **為什麼不用「最新的輸入」：** block 的 `latest` 輸入跨 reset 保留，又可能來自別的時鐘；拿它取最大值，新 epoch 的停止值會被蓋上上個 epoch 的時間。
- **代價：** 命令的時間戳若被上游錯誤地蓋在未來，停止值跟著它。它之前的命令已經帶著同樣的時間，所以這不會讓錯誤更糟。
- **測試：** `test_device` 的 `the_stop_value_is_not_stamped_before_the_last_command`（命令比時鐘早 2 ms，deactivate 的停止值帶命令的時間；再 activate、deactivate，停止值回到時鐘的時間）。修正前失敗在停止值的時間戳那一行，修正後通過。
- 文件：[device.md](../../../fw/docs/concepts/device.md) 的 SAFE_STOP（中英），設計 [04-03](../framework/04-03-execution.md) 的時間戳表。
