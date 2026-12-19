# 測試 `fw_sim_lockstep` 偶發失敗：group 的讀取在寫入剛結束時被放棄

> 狀態：**已修正（2026-12-19）**。框架的 race：device 由 group（含 implicit group）的執行緒讀取時，若 group 外的寫入正占用 device，`run_cycle` 的 claim 失敗；「要不要等」卻是放開鎖之後另外再鎖一次才判斷。寫入若剛好在這兩次上鎖之間結束，就判為不必等：這個週期沒讀 device 就結束，tick 留到下一個週期被合併（coalesced）。lockstep 下這一步照樣送出 done，世界前進，少了一筆讀值。改為在 claim 的同一把鎖下判斷。新測試：`device` 的 `a_read_waits_for_a_write_that_ends`。

## 現象

**fw 的 CI**（2026-12-18，PR #15 合併後 `main` 的 push，`c448605`）：run 50279971517 的 `C++ build and tests (arm64)`，job 155083612217（<https://github.com/peichunhuang-1/fw/actions/runs/50279971517/job/155083612217>）。193 項中只有 `fw_sim_lockstep` 失敗：

```text
171/193 Test #171: fw_sim_lockstep .....................................***Failed   44.33 sec
FAIL: the same readings after the reset in both runs: [((632000000, (-0.011, -0.011, -0.011, -0.011)), (622000000, (-0.01, -0.01, -0.01, -0.01))), ((642000000, (-0.012, -0.012, -0.012, -0.012)), (632000000, (-0.011, -0.011, -0.011, -0.011))), ((652000000, (-0.012, -0.012, -0.012, -0.012)), (642000000, (-0.012, -0.012, -0.012, -0.012))), ((662000000, (-0.012, -0.012, -0.012, -0.012)), (652000000, (-0.012, -0.012, -0.012, -0.012))), ((672000000, (-0.011, -0.011, -0.011, -0.011)), (662000000, (-0.012, -0.012, -0.012, -0.012)))]
1 failure(s)
```

印出的是 reset 之後兩次執行（run `a`、run `b`）讀值不同的前五對。run `a` 從 612 ms 直接跳到 632 ms，少了 622 ms 那一筆，之後整串錯開一筆，同一時間的值相同。其他檢查都通過。最近 41 個 ci／release run 的 64 個 C++ job（amd64 41、arm64 23）中，`fw_sim_lockstep` 只失敗過這一次。

## 原因

- 測試圖：`ctl` 框裡的 `wheels`（`WheelJs`，sim 下的 device）PERIOD 10 ms，不在任何 group 裡，由自己的 implicit group 執行緒讀取。`plan` 框的 `wave` 每 20 ms 送出命令，經 `act`（`JsCmd`）寫入 `wheels.cmd`。寫入在 `act` 的執行緒上當場執行（`Container::Core::device_write`），期間 device 的 `running > 0`。
- 22 + 20k ms 的 step，命令的到達與 `wheels` 的讀取落在同一步，兩條執行緒同時要這個 device。
- `Container::Core::run_cycle`（`fw/src/container_groups.cpp`）：`claim(b)` 在 `b.mu` 下呼叫 `claim_inner`，因為 device 正在寫而失敗，放開鎖；接著**另外再鎖一次**，看 `b.running > 0 && tick_pending` 決定要不要等。寫入若在兩次上鎖之間結束，`waits` 為 false，迴圈 `break`：這個週期沒讀 device 就結束，tick 還留著。
- `group_loop` 接著把 `seen_ns` 設為現在（「到期的週期都跑過了」），也沒有進行中的工作，`Container::settled(t)` 成立：框送出這一步的 done，世界前進。
- 下一個週期（+10 ms）設 tick 時看到上一個還在，計為 coalesced，只讀一次。sim 的 device bridge 只留世界最新的一則（`SimDeviceInstance::invoke` 取走後清空），622 ms 那筆因此永遠不會讀出：讀值 612 → 632。622 = 22 + 20 × 30。
- 不是在輸出端遺失：`js_out` 是 ROS 輸出，`deliver()` 在讀取的工作中直接 publish，不經佇列，發生在 group 標記這個週期之前，done 會等它。
- realtime 下同一個 race 讓那次讀取併入下一個週期（`coalesced_ticks` 加一），不會停住；lockstep 下則破壞了「同樣的輸入、同樣的讀值」。
- 附帶：`device_write` 結束時的 `read_due = !t.group && …` 只在沒有 group 時成立，而那時 `wake_group_of` 直接返回，所以這行從來沒有作用。group 等 device 時只能每 1 ms 自己重試。

## 重現與縮小範圍

- 環境：Linux amd64；以 `fw/docker/Dockerfile` 同一個 base（`ros:humble-ros-base`）建的替代 image（mcap_vendor 從原始碼建置，沒有 BT.CPP），`fw/docker/test.sh` 的建置。
- 未修改的 `c448605`，`--cpuset-cpus 0,1` 單獨跑 `fw_sim_lockstep` 30 次：全部通過（每次 47–50 s）。空隙只有兩次上鎖之間那一段，不加工具打不到。
- 加診斷的副本（以環境變數開關，沒有進版本庫）：讓週期與寫入對上（週期前 sleep 2 ms、寫入中 sleep 5 ms），並在 claim 失敗與判斷之間 sleep 6 ms，每個放棄的讀取印一行。
  - 2 次都失敗，訊息與 CI 相同。放棄的讀取全在 22 + 20k ms（run `a` 每次 236、238 個，含 622 ms）。
  - 同樣的 sleep 加上本修正：2 次都通過，沒有讀取被放棄。
  - 只拿掉 claim 與判斷之間的 sleep：2 次都通過。

## 修正

- `fw/src/container_groups.cpp` `Container::Core::run_cycle`：在同一次 `b.mu` 下呼叫 `claim_inner` 並判斷要不要等，之後如 `claim()` 一樣 `drain_wakes()`。
- `fw/src/container_schedule.cpp` `Container::Core::device_write`：`read_due` 改為 `t.group && …`：寫入結束時叫醒正在等這個 device 的 group，不必等滿 1 ms 的重試。多出的喚醒落在 simulated clock 的 `group_loop` 等待時，只是多看一次時鐘。
- 範圍：`run_cycle` 只由 `group_loop` 呼叫，`device_write` 只由 `deliver()` 呼叫；每個 group 的每個週期、每次寫入 device 都經過這兩處。

## 驗證

- 新測試 `device` 的 `a_read_waits_for_a_write_that_ends`：`Motor`（PERIOD 改為 1 ms，由自己的執行緒讀取）讀取的同時，測試執行緒連續寫入（每次之間約 2 µs），持續 2 s；檢查讀取有跑、沒有 coalesced 的 tick。`--cpus 2`，ctest 的 `device` 一次加上單跑這一項 20 次：
  - 沒有修正：21 次全部失敗（每次 37–91 個 coalesced，1793–1891 次讀取）。
  - 修正後：21 次全部通過（0 個 coalesced，1985–1999 次讀取）。
- 完整 ctest（本機 amd64，替代 image）：192/192 通過（替代 image 沒有 BT.CPP，少了 CI 上的 1 項）。
- `fw_sim_lockstep` 修正後再單獨跑 5 次：全部通過（每次 44–46 s）。
