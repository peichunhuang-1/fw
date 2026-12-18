# lockstep 的第一個 done 遺失（世界停在 step 0）與 `fw_sim` 的命令遺失

> 狀態：**已修正（2026-12-18）**。兩者都是 volatile 的訊息在 DDS 配對前送出而遺失，與 [2026-12-05-sim-lockstep-flaky.md](2026-12-05-sim-lockstep-flaky.md) 的第三個原因（第一則跨框訊息）同類：
>
> 1. **框架**：lockstep 在第一次 done 之前，會等世界的發布者（step、這個框讀的 sim topic）與送往其他框的連線，但不等世界的訂閱。DDS 分開宣告一個行程的發布者與訂閱，框看到世界的發布者時，世界對 `/fw_sim/done` 的訂閱可能還沒與框的發布者配對。step 0 是 transient_local，框一收到就送出 done，這則 done 就遺失了；世界不會再要，於是永遠停在 step 0。改為第一次 done 之前也等世界對 `/fw_sim/done` 與這個框的命令 topic 的訂閱（與原本的等待合計最多 `step_timeout`，逾時印 `lockstep: the world does not subscribe to …`）。`sim-protocol.md`（中英）的規則 2 同步改寫。
> 2. **測試**：`check_fw_sim.py`（realtime）只送一次命令，看到框送出就不再送；世界的訂閱那時可能還沒配對，命令遺失，關節一直是 0。改為一直送到世界的關節跟上，如同控制器；失敗時附上世界的 log 末段。

## 現象

**diffbot_fw `v0.1.0-rc.2` 的發行**（2026-12-16，job 153764321088，`.deb (arm64)`）：`wheel_loop` 失敗，這個版本沒有發佈。世界收到兩個框的 hello，之後一直在等：

```text
FAIL: drive.graph.yaml runs in the world (torques sent: 0, truth: 0)
[fw_sim_mock t=0.000s k=0 epoch=0] world 'mock' up: lockstep, dt 2 ms, instances r1 (diffbot)
[fw_sim_mock t=0.000s k=0 epoch=0] hello from 20261216-201624_drive/io (1/2 of its launch)
[fw_sim_mock t=0.000s k=0 epoch=0] hello from 20261216-201624_drive/drive (2/2 of its launch)
[fw_sim_mock t=0.000s k=0 epoch=0] waiting: no done for step 0 from 20261216-201624_drive/io
（同一行重複到測試結束）
```

框這邊沒有錯誤，只有 `use_sim_time is on but /clock has not been received for 5 s`（世界停在 step 0，不發 `/clock`）。`drive` 的 done 到了，`io` 的沒到。重新發行的 `v0.1.0` 通過。

**fw 的 CI**（2026-12-15，job 152901995542，arm64）：`fw_sim` 失敗：

```text
FAIL: the world's joints follow it: [[0.0, 0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 0.0]]
```

前一項「a command reaches the world」通過了：測試自己的訂閱收到框送出的 1.5，世界卻沒收到。

## 原因

- done 與命令 topic 都是 reliable + volatile：送出時還沒配對的訂閱收不到，之後配對也不補送。
- 第一次 done 之前，框只檢查世界的**發布者**（`count_publishers`），因為它要收世界的資料。世界要收到框的 done 與命令，需要世界的**訂閱**與框的發布者配對，這是另一件事：DDS 分開宣告發布者與訂閱，各自配對，看到其中一個不代表另一個已配對。
- step 0 是 transient_local，框一啟動就收得到，所以第一則 done 常在探索剛開始時送出。2 核心的 arm64 runner 上探索較慢，偶爾就落在配對之前。
- 世界對沒到的 done 只會一直等（`waiting: no done for step …`），不會判為遺失，也不會要求重送，於是停住。命令遺失則讓這一步等到 `step_timeout`、判為遺失後繼續（`fw_sim_lockstep` 的 run `c` 走的就是這條路）。
- `fw_sim` 是 realtime：框照常轉送命令，但測試只送一次，第一則遺失就沒有下一則。

## 修正

- `fw/src/ros/sim_world.cpp` `SimWorld::Impl::lockstep`：第一次 done 之前，在等世界的發布者之後，再等 done 的發布者已配對到訂閱（`get_subscription_count()`），以及每個命令 topic 在 ROS graph 裡有訂閱（`count_subscribers()`）；接著才等送往其他框的連線（原本就有）。合計最多 `step_timeout`；逾時後照樣送出，並印出哪個沒配對。
- `fw/docs/reference/sim-protocol.md`、`fw/docs/en/reference/sim-protocol.md`：規則 2 的「第一次 done 之前」改寫，寫出 volatile 與 DDS 分開宣告的理由。
- `fw/tests/check_fw_sim.py`：命令一直送到世界的關節跟上。
- 已知的限制：任何訂閱都算是世界的，與 `fw sim world` 判斷「the world subscribes」的方式相同，因為協定沒有規定世界用哪些 node（Isaac 的世界由 OmniGraph 的多個 node 組成）。另一個訂閱者（例如 `wheel_loop` 自己訂閱 `/r1/motors/cmd`）會讓對命令 topic 的等待失去作用；第一次 done 仍等到世界對 `/fw_sim/done` 的訂閱，平常只有世界訂閱它。要完全區分，世界得在協定中宣告自己的 endpoint。

## 驗證

- `fw_sim_lockstep` 新增 run `d`：mock 世界的 `--subscribe-late 1`（測試用）在兩個框都 hello 之後 1 s 才訂閱 `/fw_sim/done`、再過 1 s 才訂閱命令，圖的 `step_timeout` 設為 10 s。檢查沒有遺失、框沒有等到逾時、讀值與 run `a` 逐筆相同。
  - 拿掉整個修正：run `d` 沒有任何讀值（世界停在 step 0），失敗。
  - 只拿掉對命令 topic 的等待：run `d` 的命令遺失、框印出 `the world does not subscribe`，失敗。
  - 修正後通過。
- 完整 193 項通過（本機 amd64）；`fw_sim`、`fw_sim_lockstep`、`sim_protocol`、`sim_mock_motor` 另跑一次通過。
